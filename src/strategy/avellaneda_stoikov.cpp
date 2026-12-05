#include "strategy/avellaneda_stoikov.hpp"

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

AvellanedaStoikovMarketMaker::AvellanedaStoikovMarketMaker(AvellanedaStoikovConfig config)
    : config_(config) {
    if (config_.trader_id == kInvalidTraderId) {
        throw std::invalid_argument("AvellanedaStoikovConfig::trader_id must be valid");
    }
    if (config_.quote_size <= 0) {
        throw std::invalid_argument("AvellanedaStoikovConfig::quote_size must be > 0");
    }
    if (!std::isfinite(config_.gamma) || config_.gamma <= 0.0) {
        throw std::invalid_argument("AvellanedaStoikovConfig::gamma must be finite and > 0");
    }
    if (!std::isfinite(config_.kappa) || config_.kappa <= 0.0) {
        throw std::invalid_argument("AvellanedaStoikovConfig::kappa must be finite and > 0");
    }
    if (!std::isfinite(config_.horizon_tau) || config_.horizon_tau <= 0.0) {
        throw std::invalid_argument("AvellanedaStoikovConfig::horizon_tau must be finite and > 0");
    }
    if (!std::isfinite(config_.ewma_lambda) ||
        config_.ewma_lambda <= 0.0 || config_.ewma_lambda >= 1.0) {
        throw std::invalid_argument("AvellanedaStoikovConfig::ewma_lambda must be in (0, 1)");
    }
    if (!std::isfinite(config_.initial_volatility) || config_.initial_volatility < 0.0) {
        throw std::invalid_argument("AvellanedaStoikovConfig::initial_volatility must be >= 0");
    }
    if (!std::isfinite(config_.min_volatility) || config_.min_volatility < 0.0 ||
        !std::isfinite(config_.max_volatility) ||
        config_.max_volatility < config_.min_volatility) {
        throw std::invalid_argument("Invalid min/max volatility bounds");
    }
    if (config_.max_half_spread_ticks < 1) {
        throw std::invalid_argument("AvellanedaStoikovConfig::max_half_spread_ticks must be >= 1");
    }
    if (config_.price_deadband_ticks < 0 || config_.size_deadband < 0) {
        throw std::invalid_argument("Deadband parameters must be >= 0");
    }

    reset();
}

void AvellanedaStoikovMarketMaker::reset() {
    remaining_horizon_ = config_.horizon_tau;
    const double clamped_init_vol = std::clamp(
        config_.initial_volatility, config_.min_volatility, config_.max_volatility);
    current_volatility_ = clamped_init_vol;
    ewma_variance_ = clamped_init_vol * clamped_init_vol;
    last_mid_ticks_.reset();
    vol_observations_ = 0;
    active_bid_.reset();
    active_ask_.reset();
}

void AvellanedaStoikovMarketMaker::set_remaining_horizon(double tau) {
    if (!std::isfinite(tau) || tau <= 0.0) {
        throw std::invalid_argument("remaining_horizon tau must be finite and > 0");
    }
    remaining_horizon_ = tau;
}

void AvellanedaStoikovMarketMaker::observe_market(const TopOfBook& tob) {
    if (!tob.is_two_sided() || tob.is_crossed()) {
        return;
    }
    const double mid = tob.midprice_ticks();
    if (!std::isfinite(mid) || mid <= 0.0) {
        return;
    }

    if (last_mid_ticks_.has_value()) {
        const double diff = mid - *last_mid_ticks_;
        const double sq_return = diff * diff;
        const double min_var = config_.min_volatility * config_.min_volatility;
        const double max_var = config_.max_volatility * config_.max_volatility;
        const double updated =
            config_.ewma_lambda * ewma_variance_ + (1.0 - config_.ewma_lambda) * sq_return;
        ewma_variance_ = std::clamp(updated, min_var, max_var);
        current_volatility_ = std::sqrt(ewma_variance_);
        ++vol_observations_;
    }
    last_mid_ticks_ = mid;
}

AvellanedaStoikovQuote AvellanedaStoikovMarketMaker::compute_target_quotes(
    const TopOfBook& tob, Quantity inventory) const noexcept {
    AvellanedaStoikovQuote out;
    if (!tob.is_two_sided() || tob.is_crossed()) {
        return out;
    }

    const double mid = tob.midprice_ticks();
    if (!std::isfinite(mid) || mid <= 0.0) {
        return out;
    }

    const double sigma_sq = ewma_variance_;
    const double inv_term =
        static_cast<double>(inventory) * config_.gamma * sigma_sq * remaining_horizon_;
    double r = mid - inv_term;
    double delta = (1.0 / config_.gamma) * std::log1p(config_.gamma / config_.kappa) +
                   0.5 * config_.gamma * sigma_sq * remaining_horizon_;

    if (!std::isfinite(r)) {
        r = (inv_term > 0.0) ? 1.0 : mid;
    }
    if (!std::isfinite(delta) || delta <= 0.0) {
        delta = 1.0;
    }
    delta = std::min(delta, static_cast<double>(config_.max_half_spread_ticks));

    PriceTick bid = floor_to_tick(r - delta);
    PriceTick ask = ceil_to_tick(r + delta);
    if (config_.passive_only) {
        if (tob.best_ask > 1) {
            bid = std::min(bid, tob.best_ask - 1);
        }
        ask = std::max(ask, tob.best_bid + 1);
    }
    if (bid < 1) {
        bid = 1;
    }
    if (ask <= bid) {
        ask = bid + 1;
    }

    out.target.valid = true;
    out.target.bid_price = bid;
    out.target.bid_size = config_.quote_size;
    out.target.ask_price = ask;
    out.target.ask_size = config_.quote_size;
    out.target.midprice_ticks = mid;
    out.reservation_price_ticks = r;
    out.half_spread_ticks = delta;
    out.volatility_ticks = current_volatility_;
    return out;
}

void AvellanedaStoikovMarketMaker::sync_slot(std::optional<Order>& slot,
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

void AvellanedaStoikovMarketMaker::sync_with_book(const LimitOrderBook& book) {
    sync_slot(active_bid_, book);
    sync_slot(active_ask_, book);
}

void AvellanedaStoikovMarketMaker::on_order_resting(const Order& order) {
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

void AvellanedaStoikovMarketMaker::on_cancel_acknowledged(OrderId order_id) {
    if (active_bid_.has_value() && active_bid_->order_id == order_id) {
        active_bid_.reset();
    }
    if (active_ask_.has_value() && active_ask_->order_id == order_id) {
        active_ask_.reset();
    }
}

void AvellanedaStoikovMarketMaker::on_trade(const TradeEvent& trade) {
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

std::vector<Order> AvellanedaStoikovMarketMaker::active_orders() const {
    std::vector<Order> out;
    if (active_bid_.has_value()) {
        out.push_back(*active_bid_);
    }
    if (active_ask_.has_value()) {
        out.push_back(*active_ask_);
    }
    return out;
}

QuoteOrderPlan AvellanedaStoikovMarketMaker::plan_quote_updates(
    const TopOfBook& tob,
    Quantity inventory,
    Timestamp timestamp,
    OrderId& next_order_id,
    bool kill_switch_active) const {
    QuoteOrderPlan plan;
    plan.target = compute_target_quotes(tob, inventory).target;

    if (kill_switch_active || !plan.target.valid) {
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

    bool keep_bid = active_bid_.has_value() &&
                    within_deadband(*active_bid_, plan.target.bid_price, plan.target.bid_size);
    bool keep_ask = active_ask_.has_value() &&
                    within_deadband(*active_ask_, plan.target.ask_price, plan.target.ask_size);

    if (keep_bid && !keep_ask && active_bid_->price >= plan.target.ask_price) {
        keep_bid = false;
    }
    if (keep_ask && !keep_bid && active_ask_->price <= plan.target.bid_price) {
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

    if (!keep_bid) {
        plan.new_orders.push_back(OrderRequest{
            next_order_id++,
            config_.trader_id,
            Side::Buy,
            OrderType::Limit,
            TimeInForce::GTC,
            plan.target.bid_price,
            plan.target.bid_size,
            timestamp,
        });
    }
    if (!keep_ask) {
        plan.new_orders.push_back(OrderRequest{
            next_order_id++,
            config_.trader_id,
            Side::Sell,
            OrderType::Limit,
            TimeInForce::GTC,
            plan.target.ask_price,
            plan.target.ask_size,
            timestamp,
        });
    }

    return plan;
}

RiskDecision AvellanedaStoikovMarketMaker::step_with_engine(const TopOfBook& tob,
                                                            Timestamp timestamp,
                                                            MatchingEngine& engine,
                                                            RiskGuard& guard,
                                                            Ledger& ledger,
                                                            OrderId& next_order_id,
                                                            MarketMakerRunStats* stats) {
    sync_with_book(engine.book());
    observe_market(tob);

    const QuoteOrderPlan plan = plan_quote_updates(
        tob, ledger.inventory(), timestamp, next_order_id, guard.is_kill_switch_active());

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

RiskDecision AvellanedaStoikovMarketMaker::step_with_simulator(MarketSimulator& simulator,
                                                               RiskGuard& guard,
                                                               Ledger& ledger,
                                                               MarketMakerRunStats* stats) {
    sync_with_book(simulator.book());
    const TopOfBook tob = simulator.observable_top_of_book();
    observe_market(tob);

    OrderId temp_next_id = 0;
    QuoteOrderPlan plan = plan_quote_updates(
        tob, ledger.inventory(), simulator.current_timestamp(), temp_next_id,
        guard.is_kill_switch_active());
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

MarketMakerRunStats AvellanedaStoikovMarketMaker::run_simulation(MarketSimulator& simulator,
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

        (void)step_with_simulator(simulator, guard, ledger, &stats);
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
