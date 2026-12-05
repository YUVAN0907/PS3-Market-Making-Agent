#include "strategy/adversarial_market_maker.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace yubi {
namespace {

MoneyFp safe_net_pnl_fp(const Ledger& ledger, const TopOfBook& tob) noexcept {
    if (tob.is_two_sided()) {
        const auto net = ledger.try_net_pnl_fp(tob.midprice_fp());
        if (net.has_value()) {
            return *net;
        }
    }
    if (ledger.last_mark_midprice_fp().has_value()) {
        const auto net = ledger.try_net_pnl_fp(*ledger.last_mark_midprice_fp());
        if (net.has_value()) {
            return *net;
        }
    }
    return ledger.net_realized_pnl_fp();
}

}  // namespace

EnhancedAdversarialMarketMaker::EnhancedAdversarialMarketMaker(
    AdversarialStrategyConfig config)
    : config_(config),
      signal_engine_(config.feature_config, config.toxicity_config) {
    if (config_.trader_id == kInvalidTraderId) {
        throw std::invalid_argument("AdversarialStrategyConfig::trader_id must be valid");
    }
    if (config_.base_quote_size <= 0) {
        throw std::invalid_argument("base_quote_size must be > 0");
    }
    if (!std::isfinite(config_.gamma) || config_.gamma <= 0.0 ||
        !std::isfinite(config_.kappa) || config_.kappa <= 0.0 ||
        !std::isfinite(config_.horizon_tau) || config_.horizon_tau <= 0.0) {
        throw std::invalid_argument("gamma, kappa, and horizon_tau must be finite and > 0");
    }
    if (!std::isfinite(config_.toxicity_spread_multiplier) ||
        config_.toxicity_spread_multiplier < 0.0 ||
        !std::isfinite(config_.stress_spread_multiplier) ||
        config_.stress_spread_multiplier < 0.0 ||
        !std::isfinite(config_.directional_asymmetry_ticks) ||
        config_.directional_asymmetry_ticks < 0.0 ||
        !std::isfinite(config_.max_skew_ticks) || config_.max_skew_ticks < 0.0) {
        throw std::invalid_argument("Spread/skew multipliers must be finite and >= 0");
    }
    if (config_.soft_long_limit <= 0 || config_.soft_short_limit <= 0) {
        throw std::invalid_argument("soft_long_limit and soft_short_limit must be > 0");
    }
    for (double weight : {config_.convex_inventory_penalty_weight,
                          config_.convex_long_penalty_weight,
                          config_.convex_short_penalty_weight,
                          config_.inventory_target_reversion_weight,
                          config_.dynamic_vol_inventory_skew_weight,
                          config_.toxicity_inventory_skew_weight}) {
        if (!std::isfinite(weight) || weight < 0.0) {
            throw std::invalid_argument("experimental inventory weights must be finite and >= 0");
        }
    }
    if (!std::isfinite(config_.inventory_size_exponent) ||
        config_.inventory_size_exponent <= 0.0) {
        throw std::invalid_argument("inventory_size_exponent must be finite and > 0");
    }
    if (!std::isfinite(config_.min_size_fraction) ||
        config_.min_size_fraction <= 0.0 || config_.min_size_fraction > 1.0) {
        throw std::invalid_argument("min_size_fraction must be in (0, 1]");
    }
    if (!std::isfinite(config_.toxicity_withdraw_threshold) ||
        config_.toxicity_withdraw_threshold <= 0.0 ||
        config_.toxicity_withdraw_threshold > 1.0) {
        throw std::invalid_argument("toxicity_withdraw_threshold must be in (0, 1]");
    }
    if (!std::isfinite(config_.one_sided_toxicity_threshold) ||
        config_.one_sided_toxicity_threshold < 0.0 ||
        config_.one_sided_toxicity_threshold > 1.0) {
        throw std::invalid_argument("one_sided_toxicity_threshold must be in [0, 1]");
    }
    if (config_.min_half_spread_ticks < 1 ||
        config_.max_half_spread_ticks < config_.min_half_spread_ticks) {
        throw std::invalid_argument("Invalid min/max half-spread tick bounds");
    }
    if (config_.price_deadband_ticks < 0 || config_.size_deadband < 0) {
        throw std::invalid_argument("Deadband parameters must be >= 0");
    }
}

void EnhancedAdversarialMarketMaker::reset() {
    signal_engine_.reset();
    active_bid_.reset();
    active_ask_.reset();
}

AdaptiveQuoteDecision EnhancedAdversarialMarketMaker::compute_target_quotes(
    const TopOfBook& tob,
    Quantity inventory,
    const MarketSignalSnapshot& signals) const noexcept {
    AdaptiveQuoteDecision out;

    const bool use_signal_mid =
        signals.features.has_valid_book &&
        std::isfinite(signals.features.midprice_ticks) &&
        signals.features.midprice_ticks > 0.0;
    const bool use_tob_mid = tob.is_two_sided() && !tob.is_crossed();
    if ((!use_signal_mid && !use_tob_mid) || tob.is_crossed()) {
        return out;
    }

    const double mid = use_signal_mid ? signals.features.midprice_ticks : tob.midprice_ticks();
    if (!std::isfinite(mid) || mid <= 0.0) {
        return out;
    }

    double sigma = signals.features.ewma_volatility_ticks;
    if (!std::isfinite(sigma) || sigma <= 0.0) {
        sigma = config_.feature_config.initial_volatility_ticks;
    }
    const double tox = std::isfinite(signals.toxicity.toxicity_score)
                           ? std::clamp(signals.toxicity.toxicity_score, 0.0, 1.0)
                           : 0.0;
    out.midprice_ticks = mid;
    out.toxicity_score = tox;

    if (tox >= config_.toxicity_withdraw_threshold ||
        sigma >= config_.max_volatility_withdraw) {
        out.withdrawn_due_to_toxicity = true;
        return out;
    }

    // 1. Reservation price from Avellaneda-Stoikov + toxicity-attenuated microprice anchor
    const double sigma_sq = sigma * sigma;
    double flow_dir = std::isfinite(signals.features.trade_flow_imbalance)
                          ? std::clamp(signals.features.trade_flow_imbalance, -1.0, 1.0)
                          : 0.0;
    double observable_micro_diff = 0.0;
    if (use_signal_mid && std::isfinite(signals.features.microprice_ticks)) {
        observable_micro_diff = std::clamp(
            (signals.features.microprice_ticks - mid) / 2.0, -1.0, 1.0);
    }
    const double target_signal = std::clamp(flow_dir + observable_micro_diff, -1.0, 1.0);
    const double target_inventory = config_.inventory_target_reversion_weight *
        static_cast<double>(target_signal >= 0.0 ? config_.soft_long_limit : config_.soft_short_limit) *
        target_signal;
    const double inventory_error = static_cast<double>(inventory) - target_inventory;
    const Quantity soft_limit = inventory_error >= 0.0 ? config_.soft_long_limit : config_.soft_short_limit;
    const double normalized_inventory = inventory_error /
                                        static_cast<double>(std::max<Quantity>(1, soft_limit));
    const double sigma_reference = std::max(1.0, config_.feature_config.initial_volatility_ticks);
    const double volatility_scale = 1.0 + config_.dynamic_vol_inventory_skew_weight *
        std::clamp(sigma / sigma_reference, 0.0, 4.0);
    const double toxicity_scale = 1.0 + config_.toxicity_inventory_skew_weight * tox;
    const double raw_inv_shift = -inventory_error * config_.gamma * sigma_sq *
                                 config_.horizon_tau * volatility_scale * toxicity_scale;
    const double convex_weight = inventory_error >= 0.0
        ? config_.convex_inventory_penalty_weight + config_.convex_long_penalty_weight
        : config_.convex_inventory_penalty_weight + config_.convex_short_penalty_weight;
    const double convex_inventory_shift =
        -convex_weight * config_.max_skew_ticks *
        std::copysign(normalized_inventory * normalized_inventory, normalized_inventory);
    double micro_adj = 0.0;
    if (use_signal_mid && std::isfinite(signals.features.microprice_ticks)) {
        const double micro_diff =
            std::clamp(signals.features.microprice_ticks - mid, -2.0, 2.0);
        micro_adj = config_.microprice_alpha_weight * (1.0 - tox) * micro_diff;
    }
    const double bounded_shift = std::clamp(
        raw_inv_shift + convex_inventory_shift + micro_adj,
        -config_.max_skew_ticks, config_.max_skew_ticks);
    const double r = mid + (std::isfinite(bounded_shift) ? bounded_shift : 0.0);
    out.reservation_price_ticks = r;

    // 2. Adaptive spread = A-S base + toxicity widening + book stress + directional defense
    const double base_delta =
        (1.0 / config_.gamma) * std::log1p(config_.gamma / config_.kappa) +
        0.5 * config_.gamma * sigma_sq * config_.horizon_tau;
    const double tox_adj = config_.toxicity_spread_multiplier * tox * std::max(1.0, sigma);
    const double stress_val =
        std::isfinite(signals.toxicity.book_stress_toxicity)
            ? std::clamp(signals.toxicity.book_stress_toxicity, 0.0, 1.0)
            : 0.0;
    const double stress_adj = config_.stress_spread_multiplier * stress_val;

    const double flow_pressure = tox * config_.directional_asymmetry_ticks;
    const double bid_asym = (flow_dir < 0.0) ? ((-flow_dir) * flow_pressure) : 0.0;
    const double ask_asym = (flow_dir > 0.0) ? (flow_dir * flow_pressure) : 0.0;

    const double min_hs = static_cast<double>(config_.min_half_spread_ticks);
    const double max_hs = static_cast<double>(config_.max_half_spread_ticks);
    const double bid_delta = std::clamp(base_delta + tox_adj + stress_adj + bid_asym, min_hs, max_hs);
    const double ask_delta = std::clamp(base_delta + tox_adj + stress_adj + ask_asym, min_hs, max_hs);
    out.bid_half_spread_ticks = bid_delta;
    out.ask_half_spread_ticks = ask_delta;

    // Passive non-crossing integer tick conversion (never aggressively crosses spread)
    PriceTick bid = floor_to_tick(r - bid_delta);
    PriceTick ask = ceil_to_tick(r + ask_delta);

    const PriceTick mid_floor = floor_to_tick(mid);
    const PriceTick mid_ceil = ceil_to_tick(mid);
    bid = std::min(bid, mid_floor);
    ask = std::max(ask, mid_ceil);

    if (tob.has_ask && tob.best_ask > 1) {
        bid = std::min(bid, tob.best_ask - 1);
    }
    if (tob.has_bid && tob.best_bid > 0) {
        ask = std::max(ask, tob.best_bid + 1);
    }
    if (bid < 1) {
        bid = 1;
    }
    if (ask <= bid) {
        ask = bid + 1;
    }

    // 3. Adaptive sizing, inventory limits, and one-sided quoting
    const double tox_size_factor =
        std::max(config_.min_size_fraction, 1.0 - config_.toxicity_size_decay * tox);

    bool allow_bid = (inventory < config_.soft_long_limit);
    bool allow_ask = (inventory > -config_.soft_short_limit);

    const double norm_mom = std::isfinite(signals.features.normalized_momentum)
                                ? signals.features.normalized_momentum
                                : 0.0;
    if (tox >= config_.one_sided_toxicity_threshold) {
        if (flow_dir > 0.45 && norm_mom > 0.75 &&
            inventory <= config_.soft_long_limit / 2) {
            allow_ask = false;
        }
        if (flow_dir < -0.45 && norm_mom < -0.75 &&
            inventory >= -config_.soft_short_limit / 2) {
            allow_bid = false;
        }
    }

    const double bid_inv_factor =
        (inventory > 0)
            ? std::pow(std::max(0.0, 1.0 - static_cast<double>(inventory) /
                                      static_cast<double>(config_.soft_long_limit)),
                       config_.inventory_size_exponent)
            : 1.0;
    const double ask_inv_factor =
        (inventory < 0)
            ? std::pow(std::max(0.0, 1.0 - static_cast<double>(-inventory) /
                                      static_cast<double>(config_.soft_short_limit)),
                       config_.inventory_size_exponent)
            : 1.0;

    if (allow_bid) {
        const Quantity raw_sz = static_cast<Quantity>(std::llround(
            static_cast<double>(config_.base_quote_size) * tox_size_factor * bid_inv_factor));
        out.quote_bid = true;
        out.bid_price = bid;
        out.bid_size = std::clamp<Quantity>(raw_sz, 1, config_.base_quote_size);
    }
    if (allow_ask) {
        const Quantity raw_sz = static_cast<Quantity>(std::llround(
            static_cast<double>(config_.base_quote_size) * tox_size_factor * ask_inv_factor));
        out.quote_ask = true;
        out.ask_price = ask;
        out.ask_size = std::clamp<Quantity>(raw_sz, 1, config_.base_quote_size);
    }

    return out;
}

void EnhancedAdversarialMarketMaker::sync_slot(std::optional<Order>& slot,
                                               const LimitOrderBook& book) {
    if (!slot.has_value()) {
        return;
    }
    const std::optional<Order> book_order = book.find_order(slot->order_id);
    if (!book_order.has_value() || book_order->remaining_quantity <= 0) {
        slot.reset();
        return;
    }
    slot = *book_order;
}

void EnhancedAdversarialMarketMaker::sync_with_book(const LimitOrderBook& book) {
    sync_slot(active_bid_, book);
    sync_slot(active_ask_, book);
}

void EnhancedAdversarialMarketMaker::on_order_resting(const Order& order) {
    if (order.trader_id != config_.trader_id || order.remaining_quantity <= 0 ||
        is_terminal_status(order.status)) {
        return;
    }
    if (order.side == Side::Buy) {
        active_bid_ = order;
    } else {
        active_ask_ = order;
    }
}

void EnhancedAdversarialMarketMaker::on_cancel_acknowledged(OrderId order_id) {
    if (active_bid_.has_value() && active_bid_->order_id == order_id) {
        active_bid_.reset();
    }
    if (active_ask_.has_value() && active_ask_->order_id == order_id) {
        active_ask_.reset();
    }
}

void EnhancedAdversarialMarketMaker::on_trade(const TradeEvent& trade) {
    auto apply_to_slot = [&](std::optional<Order>& slot, OrderId trade_oid) {
        if (!slot.has_value() || slot->order_id != trade_oid) {
            return;
        }
        if (trade.quantity >= slot->remaining_quantity) {
            slot.reset();
        } else {
            slot->remaining_quantity -= trade.quantity;
            slot->status = OrderStatus::PartiallyFilled;
            slot->updated_at = trade.timestamp;
        }
    };

    if (trade.buyer_id == config_.trader_id) {
        apply_to_slot(active_bid_, trade.buy_order_id);
    }
    if (trade.seller_id == config_.trader_id) {
        apply_to_slot(active_ask_, trade.sell_order_id);
    }
}

std::vector<Order> EnhancedAdversarialMarketMaker::active_orders() const {
    std::vector<Order> out;
    if (active_bid_.has_value()) {
        out.push_back(*active_bid_);
    }
    if (active_ask_.has_value()) {
        out.push_back(*active_ask_);
    }
    return out;
}

QuoteOrderPlan EnhancedAdversarialMarketMaker::plan_quote_updates(
    const TopOfBook& tob,
    Quantity inventory,
    const MarketSignalSnapshot& signals,
    Timestamp timestamp,
    OrderId& next_order_id,
    bool kill_switch_active) const {
    QuoteOrderPlan plan;
    const AdaptiveQuoteDecision dec = compute_target_quotes(tob, inventory, signals);

    plan.target.valid = dec.quote_bid || dec.quote_ask;
    plan.target.bid_price = dec.bid_price;
    plan.target.bid_size = dec.bid_size;
    plan.target.ask_price = dec.ask_price;
    plan.target.ask_size = dec.ask_size;
    plan.target.midprice_ticks = dec.midprice_ticks;

    if (kill_switch_active) {
        if (active_bid_.has_value()) {
            plan.cancellations.push_back(active_bid_->order_id);
        }
        if (active_ask_.has_value()) {
            plan.cancellations.push_back(active_ask_->order_id);
        }
        return plan;
    }

    auto within_deadband = [&](const Order& existing,
                               PriceTick target_px,
                               Quantity target_qty) -> bool {
        const PriceTick px_diff = (existing.price >= target_px)
                                      ? (existing.price - target_px)
                                      : (target_px - existing.price);
        const Quantity qty_diff = (target_qty >= existing.remaining_quantity)
                                      ? (target_qty - existing.remaining_quantity)
                                      : (existing.remaining_quantity - target_qty);
        return px_diff <= config_.price_deadband_ticks &&
               qty_diff <= config_.size_deadband;
    };

    bool keep_bid = dec.quote_bid && active_bid_.has_value() &&
                    within_deadband(*active_bid_, dec.bid_price, dec.bid_size);
    bool keep_ask = dec.quote_ask && active_ask_.has_value() &&
                    within_deadband(*active_ask_, dec.ask_price, dec.ask_size);

    if (keep_bid && dec.quote_ask && !keep_ask &&
        active_bid_->price >= dec.ask_price) {
        keep_bid = false;
    }
    if (keep_ask && dec.quote_bid && !keep_bid &&
        active_ask_->price <= dec.bid_price) {
        keep_ask = false;
    }
    if (keep_bid && keep_ask && active_bid_->price >= active_ask_->price) {
        keep_bid = false;
        keep_ask = false;
    }

    if (active_bid_.has_value() && !keep_bid) {
        plan.cancellations.push_back(active_bid_->order_id);
    }
    if (active_ask_.has_value() && !keep_ask) {
        plan.cancellations.push_back(active_ask_->order_id);
    }

    plan.kept_existing_bid = keep_bid;
    plan.kept_existing_ask = keep_ask;

    if (dec.quote_bid && !keep_bid) {
        plan.new_orders.push_back(OrderRequest{
            next_order_id++,
            config_.trader_id,
            Side::Buy,
            OrderType::Limit,
            TimeInForce::GTC,
            dec.bid_price,
            dec.bid_size,
            timestamp,
        });
    }
    if (dec.quote_ask && !keep_ask) {
        plan.new_orders.push_back(OrderRequest{
            next_order_id++,
            config_.trader_id,
            Side::Sell,
            OrderType::Limit,
            TimeInForce::GTC,
            dec.ask_price,
            dec.ask_size,
            timestamp,
        });
    }

    return plan;
}

RiskDecision EnhancedAdversarialMarketMaker::step_with_engine(
    const TopOfBook& tob,
    Timestamp timestamp,
    MatchingEngine& engine,
    RiskGuard& guard,
    Ledger& ledger,
    OrderId& next_order_id,
    const std::vector<TradeEvent>& step_trades,
    const std::vector<CancelAcknowledgedEvent>& step_cancels,
    MarketMakerRunStats* stats) {
    sync_with_book(engine.book());
    const MarketSignalSnapshot signals = signal_engine_.update_from_book(
        timestamp, engine.book(), step_trades, step_cancels, config_.trader_id);

    const QuoteOrderPlan plan = plan_quote_updates(
        tob, ledger.inventory(), signals, timestamp, next_order_id,
        guard.is_kill_switch_active());

    for (OrderId cid : plan.cancellations) {
        if (engine.cancel_order(cid).ok) {
            on_cancel_acknowledged(cid);
            if (stats != nullptr) {
                ++stats->cancellations_sent;
            }
        }
    }

    if (stats != nullptr) {
        if (tob.is_two_sided()) {
            ++stats->eligible_steps;
        }
        if (plan.kept_existing_bid) {
            ++stats->quotes_retained_steps;
        }
        if (plan.kept_existing_ask) {
            ++stats->quotes_retained_steps;
        }
        stats->orders_proposed += plan.new_orders.size();
    }

    RiskContext rctx;
    rctx.current_timestamp = timestamp;
    rctx.market_data = tob;
    rctx.current_inventory = ledger.inventory();
    rctx.current_net_pnl_fp = safe_net_pnl_fp(ledger, tob);
    rctx.open_orders = active_orders();

    RiskDecision decision = guard.evaluate(plan.new_orders, rctx);

    if (decision.cancel_all) {
        if (active_bid_.has_value()) {
            const OrderId id = active_bid_->order_id;
            if (engine.cancel_order(id).ok) {
                on_cancel_acknowledged(id);
                if (stats != nullptr) {
                    ++stats->cancellations_sent;
                }
            }
        }
        if (active_ask_.has_value()) {
            const OrderId id = active_ask_->order_id;
            if (engine.cancel_order(id).ok) {
                on_cancel_acknowledged(id);
                if (stats != nullptr) {
                    ++stats->cancellations_sent;
                }
            }
        }
    }

    if (stats != nullptr) {
        stats->orders_approved += decision.approved_orders.size();
        stats->orders_rejected += decision.rejected_orders.size();
    }

    for (const OrderRequest& approved : decision.approved_orders) {
        const MatchResult mres = engine.submit_order(approved);
        for (const TradeEvent& trade : mres.trades) {
            if (trade.buyer_id == config_.trader_id ||
                trade.seller_id == config_.trader_id) {
                if (ledger.apply_trade(trade).ok) {
                    on_trade(trade);
                    if (stats != nullptr) {
                        ++stats->fill_count;
                        stats->total_filled_qty += trade.quantity;
                    }
                }
            }
        }
        if (mres.rested) {
            const auto resting = engine.book().find_order(approved.order_id);
            if (resting.has_value()) {
                on_order_resting(*resting);
            }
        }
    }

    sync_with_book(engine.book());
    if (tob.is_two_sided()) {
        (void)ledger.mark_to_market(tob);
    }

    if (stats != nullptr) {
        ++stats->total_steps;
        if (tob.is_two_sided() && has_two_sided_quotes()) {
            ++stats->two_sided_quoted_steps;
        }
    }

    return decision;
}

RiskDecision EnhancedAdversarialMarketMaker::step_with_simulator(
    MarketSimulator& simulator,
    RiskGuard& guard,
    Ledger& ledger,
    const std::vector<TradeEvent>& step_trades,
    const std::vector<CancelAcknowledgedEvent>& step_cancels,
    MarketMakerRunStats* stats) {
    sync_with_book(simulator.book());
    const TopOfBook tob = simulator.observable_top_of_book();
    const MarketSignalSnapshot signals = signal_engine_.update_from_book(
        simulator.current_timestamp(), simulator.book(), step_trades, step_cancels,
        config_.trader_id);

    OrderId temp_next_id = 0;
    QuoteOrderPlan plan = plan_quote_updates(
        tob, ledger.inventory(), signals, simulator.current_timestamp(),
        temp_next_id, guard.is_kill_switch_active());
    for (OrderRequest& req : plan.new_orders) {
        req.order_id = simulator.allocate_order_id();
    }

    for (OrderId cid : plan.cancellations) {
        if (simulator.cancel_agent_order(cid).ok) {
            on_cancel_acknowledged(cid);
            if (stats != nullptr) {
                ++stats->cancellations_sent;
            }
        }
    }

    if (stats != nullptr) {
        if (tob.is_two_sided()) {
            ++stats->eligible_steps;
        }
        if (plan.kept_existing_bid) {
            ++stats->quotes_retained_steps;
        }
        if (plan.kept_existing_ask) {
            ++stats->quotes_retained_steps;
        }
        stats->orders_proposed += plan.new_orders.size();
    }

    RiskContext rctx;
    rctx.current_timestamp = simulator.current_timestamp();
    rctx.market_data = tob;
    rctx.current_inventory = ledger.inventory();
    rctx.current_net_pnl_fp = safe_net_pnl_fp(ledger, tob);
    rctx.open_orders = active_orders();

    std::vector<MatchResult> match_results;
    RiskDecision decision = simulator.submit_agent_orders(
        guard, plan.new_orders, rctx, &ledger, &match_results);

    if (decision.cancel_all) {
        if (active_bid_.has_value()) {
            const OrderId id = active_bid_->order_id;
            if (simulator.cancel_agent_order(id).ok) {
                on_cancel_acknowledged(id);
                if (stats != nullptr) {
                    ++stats->cancellations_sent;
                }
            }
        }
        if (active_ask_.has_value()) {
            const OrderId id = active_ask_->order_id;
            if (simulator.cancel_agent_order(id).ok) {
                on_cancel_acknowledged(id);
                if (stats != nullptr) {
                    ++stats->cancellations_sent;
                }
            }
        }
    }

    if (stats != nullptr) {
        stats->orders_approved += decision.approved_orders.size();
        stats->orders_rejected += decision.rejected_orders.size();
    }

    for (std::size_t i = 0; i < match_results.size(); ++i) {
        const MatchResult& mres = match_results[i];
        for (const TradeEvent& trade : mres.trades) {
            if (trade.buyer_id == config_.trader_id ||
                trade.seller_id == config_.trader_id) {
                on_trade(trade);
                if (stats != nullptr) {
                    ++stats->fill_count;
                    stats->total_filled_qty += trade.quantity;
                }
            }
        }
        if (mres.rested && i < decision.approved_orders.size()) {
            const auto resting =
                simulator.book().find_order(decision.approved_orders[i].order_id);
            if (resting.has_value()) {
                on_order_resting(*resting);
            }
        }
    }

    sync_with_book(simulator.book());

    if (stats != nullptr) {
        ++stats->total_steps;
        if (tob.is_two_sided() && has_two_sided_quotes()) {
            ++stats->two_sided_quoted_steps;
        }
    }

    return decision;
}

MarketMakerRunStats EnhancedAdversarialMarketMaker::run_simulation(
    MarketSimulator& simulator,
    RiskGuard& guard,
    Ledger& ledger,
    std::int64_t num_steps) {
    if (num_steps < 0) {
        throw std::invalid_argument("num_steps must be >= 0");
    }

    MarketMakerRunStats stats;
    for (std::int64_t t = 0; t < num_steps; ++t) {
        const StepResult step_res = simulator.step();

        for (const TradeEvent& trade : step_res.trades) {
            if (trade.buyer_id == config_.trader_id ||
                trade.seller_id == config_.trader_id) {
                if (ledger.apply_trade(trade).ok) {
                    on_trade(trade);
                    ++stats.fill_count;
                    stats.total_filled_qty += trade.quantity;
                }
            }
        }
        for (const CancelAcknowledgedEvent& ack : step_res.cancellations) {
            if (ack.trader_id == config_.trader_id) {
                on_cancel_acknowledged(ack.order_id);
            }
        }
        if (step_res.top_of_book.is_two_sided()) {
            (void)ledger.mark_to_market(step_res.top_of_book);
        }

        (void)step_with_simulator(
            simulator, guard, ledger, step_res.trades, step_res.cancellations, &stats);
    }

    const TopOfBook final_tob = simulator.observable_top_of_book();
    MoneyFp mark_fp = 0;
    if (final_tob.is_two_sided()) {
        mark_fp = final_tob.midprice_fp();
    } else if (ledger.last_mark_midprice_fp().has_value()) {
        mark_fp = *ledger.last_mark_midprice_fp();
    }

    stats.final_inventory = ledger.inventory();
    stats.realized_pnl_fp = ledger.realized_pnl_fp();
    stats.total_fees_fp = ledger.total_fees_fp();
    if (mark_fp > 0) {
        stats.unrealized_pnl_fp = ledger.try_unrealized_pnl_fp(mark_fp).value_or(0);
        stats.net_pnl_fp =
            ledger.try_net_pnl_fp(mark_fp).value_or(ledger.net_realized_pnl_fp());
    } else {
        stats.unrealized_pnl_fp = 0;
        stats.net_pnl_fp = ledger.net_realized_pnl_fp();
    }
    stats.max_drawdown_fp = ledger.max_drawdown_fp();

    return stats;
}

}  // namespace yubi
