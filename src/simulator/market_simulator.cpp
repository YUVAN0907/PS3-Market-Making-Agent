#include "simulator/market_simulator.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace yubi {

MarketSimulator::MarketSimulator(SystemConfig config, bool record_event_history)
    : config_(std::move(config)),
      record_event_history_(record_event_history),
      public_flow_impact_model_(0.98, config_.simulation.flow_impact_coefficient, 10.0) {
    const ValidationResult validation = validate_config(config_);
    if (!validation.ok) {
        throw std::invalid_argument("Invalid SystemConfig: " + validation.errors.front());
    }
    reset();
}

void MarketSimulator::reset() {
    book_.clear();
    engine_.emplace(book_, config_.risk.self_trade_policy);
    rng_.seed(config_.simulation.seed);

    noise_agent_.reset();
    momentum_agent_.reset();
    spoofing_agent_.reset();

    current_timestamp_ = 0;
    step_index_ = 0;
    next_order_id_ = 1;
    next_sequence_ = 1;

    latent_fair_ticks_ = static_cast<double>(config_.simulation.initial_mid_tick);
    current_vol_ = config_.simulation.base_volatility;
    current_var_ = current_vol_ * current_vol_;
    last_shock_ = 0.0;
    public_flow_impact_ticks_ = 0.0;
    public_flow_impact_model_ = PublicFlowImpactModel(
        0.98, config_.simulation.flow_impact_coefficient, 10.0);

    stats_ = SimulatorStats{};
    last_step_trades_.clear();
    last_step_cancellations_.clear();
    event_history_.clear();

    seed_initial_book();
}

void MarketSimulator::seed_initial_book() {
    const PriceTick mid = config_.simulation.initial_mid_tick;
    for (PriceTick offset = 1; offset <= 3; ++offset) {
        const PriceTick bid_px = std::max<PriceTick>(1, mid - offset);
        const PriceTick ask_px = mid + offset;

        const OrderId bid_id = next_order_id_++;
        const OrderRequest bid_req{
            bid_id,
            kNoiseTraderIdMin,
            Side::Buy,
            OrderType::Limit,
            TimeInForce::GTC,
            bid_px,
            10,
            0,
        };
        if (engine_->submit_order(bid_req).rested) {
            noise_agent_.on_resting_order_submitted(bid_id, 0);
        }

        const OrderId ask_id = next_order_id_++;
        const OrderRequest ask_req{
            ask_id,
            kNoiseTraderIdMin + 1,
            Side::Sell,
            OrderType::Limit,
            TimeInForce::GTC,
            ask_px,
            10,
            0,
        };
        if (engine_->submit_order(ask_req).rested) {
            noise_agent_.on_resting_order_submitted(ask_id, 0);
        }
    }
}

void MarketSimulator::evolve_latent_price() {
    const double base_vol = config_.simulation.base_volatility;
    const double alpha = config_.simulation.vol_clustering_alpha;
    const double beta = config_.simulation.vol_clustering_beta;
    const double base_var = base_vol * base_vol;
    const double omega = base_var * (1.0 - alpha - beta);

    current_var_ = std::max(0.0, omega + alpha * last_shock_ * last_shock_ + beta * current_var_);
    current_vol_ = std::sqrt(current_var_);

    const double shock = current_vol_ * sim_rng::sample_normal(rng_);
    double jump = 0.0;
    if (config_.simulation.jump_probability > 0.0 &&
        sim_rng::sample_uniform01(rng_) < config_.simulation.jump_probability) {
        jump = config_.simulation.jump_std_ticks * sim_rng::sample_normal(rng_);
        ++stats_.latent_jumps;
    }

    latent_fair_ticks_ =
        std::max(10.0, latent_fair_ticks_ + config_.simulation.drift_ticks + shock + jump);
    last_shock_ = shock;
}

void MarketSimulator::push_event(StepResult& step_res,
                                 EventType type,
                                 EventPayload payload) {
    Event ev;
    ev.timestamp = current_timestamp_;
    ev.sequence = next_sequence_++;
    ev.type = type;
    ev.payload = std::move(payload);

    if (record_event_history_) {
        event_history_.push_back(ev);
    }
    step_res.events.push_back(std::move(ev));
}

void MarketSimulator::process_cancel(OrderId order_id,
                                     TraderId trader_id,
                                     StepResult& step_res) {
    ++stats_.cancellations_requested;
    push_event(step_res, EventType::CancelRequested,
               CancelRequestedEvent{order_id, trader_id});

    const CancelOrderResult cancel_res = engine_->cancel_order(order_id);
    if (cancel_res.ok) {
        ++stats_.cancellations_acked;
        CancelAcknowledgedEvent ack{
            cancel_res.cancelled_order.order_id,
            cancel_res.cancelled_order.trader_id,
            cancel_res.cancelled_order.remaining_quantity,
        };
        step_res.cancellations.push_back(ack);
        push_event(step_res, EventType::CancelAcknowledged, ack);
    } else {
        push_event(step_res, EventType::CancelRejected,
                   CancelRejectedEvent{order_id, trader_id, cancel_res.reason});
    }
}

MatchResult MarketSimulator::process_order(const OrderRequest& req,
                                           StepResult& step_res) {
    ++stats_.orders_submitted;
    push_event(step_res, EventType::OrderSubmitted, OrderSubmittedEvent{req});

    const MatchResult match_res = engine_->submit_order(req);
    if (!match_res.accepted) {
        ++stats_.orders_rejected;
        push_event(step_res, EventType::OrderRejected,
                   OrderRejectedEvent{req.order_id, req.trader_id, match_res.reject_reason});
        return match_res;
    }

    if (match_res.rested) {
        push_event(step_res, EventType::OrderAccepted,
                   OrderAcceptedEvent{
                       req.order_id,
                       req.trader_id,
                       req.side,
                       req.price,
                       match_res.remaining_quantity,
                   });
    } else {
        push_event(step_res, EventType::OrderAccepted,
                   OrderAcceptedEvent{
                       req.order_id,
                       req.trader_id,
                       req.side,
                       req.price,
                       0,
                   });
    }

    for (const CancelAcknowledgedEvent& stp_cancel : match_res.stp_cancellations) {
        ++stats_.cancellations_acked;
        step_res.cancellations.push_back(stp_cancel);
        push_event(step_res, EventType::CancelAcknowledged, stp_cancel);
    }

    for (const TradeEvent& trade : match_res.trades) {
        ++stats_.trades_executed;
        stats_.total_traded_volume += trade.quantity;
        step_res.trades.push_back(trade);
        push_event(step_res, EventType::Trade, trade);
    }

    if (match_res.cancelled_quantity > 0) {
        CancelAcknowledgedEvent rem_cancel{
            req.order_id,
            req.trader_id,
            match_res.cancelled_quantity,
        };
        step_res.cancellations.push_back(rem_cancel);
        push_event(step_res, EventType::CancelAcknowledged, rem_cancel);
    }

    return match_res;
}

StepResult MarketSimulator::step() {
    ++step_index_;
    current_timestamp_ = step_index_;

    StepResult step_res;
    step_res.timestamp = current_timestamp_;
    step_res.step_index = step_index_;

    // Feed strictly pre-step observable midprice to causal momentum agent.
    const TopOfBook pre_step_tob = observable_top_of_book();
    if (pre_step_tob.has_bid || pre_step_tob.has_ask) {
        momentum_agent_.observe_midprice(pre_step_tob.midprice_ticks());
    }

    push_event(step_res, EventType::TimerTick, TimerTickEvent{step_index_});

    // Advance hidden fundamental process.
    evolve_latent_price();

    // Generate deterministic actions across all four trader categories.
    const TraderActionBatch spoof_batch = spoofing_agent_.generate_actions(
        current_timestamp_, config_.simulation.spoofing_trader_rate,
        observable_top_of_book(), book_, rng_, next_order_id_);

    for (OrderId cid : spoof_batch.cancellations) {
        process_cancel(cid, kSpoofingTraderId, step_res);
    }
    for (const OrderRequest& req : spoof_batch.new_orders) {
        (void)process_order(req, step_res);
    }

    const TraderActionBatch noise_batch = noise_agent_.generate_actions(
        current_timestamp_, config_.simulation.noise_trader_rate,
        observable_top_of_book(), current_vol_, public_flow_impact_ticks_,
        book_, rng_, next_order_id_);

    for (OrderId cid : noise_batch.cancellations) {
        process_cancel(cid, kNoiseTraderIdMin, step_res);
    }
    for (const OrderRequest& req : noise_batch.new_orders) {
        (void)process_order(req, step_res);
    }

    const TraderActionBatch momentum_batch = momentum_agent_.generate_actions(
        current_timestamp_, config_.simulation.momentum_trader_rate,
        observable_top_of_book(), rng_, next_order_id_);

    for (const OrderRequest& req : momentum_batch.new_orders) {
        (void)process_order(req, step_res);
    }

    const TraderActionBatch informed_batch = informed_agent_.generate_actions(
        current_timestamp_, config_.simulation.informed_trader_rate,
        observable_top_of_book(), latent_fair_ticks_, rng_, next_order_id_);

    for (const OrderRequest& req : informed_batch.new_orders) {
        (void)process_order(req, step_res);
    }

    // Executed aggressive flow is public information. Feed its signed volume
    // into the next replenishment cycle as a small, decaying impact signal.
    Quantity signed_aggressive_volume = 0;
    for (const TradeEvent& trade : step_res.trades) {
        const Quantity signed_qty = (trade.aggressor_side == Side::Buy)
                                        ? trade.quantity : -trade.quantity;
        if ((signed_qty > 0 && signed_aggressive_volume <=
                                  std::numeric_limits<Quantity>::max() - signed_qty) ||
            (signed_qty < 0 && signed_aggressive_volume >=
                                  std::numeric_limits<Quantity>::min() - signed_qty)) {
            signed_aggressive_volume += signed_qty;
        }
    }
    public_flow_impact_ticks_ = public_flow_impact_model_.update(signed_aggressive_volume);

    step_res.top_of_book = observable_top_of_book();
    push_event(step_res, EventType::BookUpdate, BookUpdateEvent{step_res.top_of_book});

    last_step_trades_ = step_res.trades;
    last_step_cancellations_ = step_res.cancellations;
    ++stats_.steps_executed;

    return step_res;
}

void MarketSimulator::run(std::int64_t num_steps) {
    if (num_steps < 0) {
        throw std::invalid_argument("num_steps must be >= 0");
    }
    for (std::int64_t i = 0; i < num_steps; ++i) {
        (void)step();
    }
}

void MarketSimulator::run_all() {
    run(config_.simulation.num_steps);
}

RiskDecision MarketSimulator::submit_agent_orders(
    RiskGuard& guard,
    const std::vector<OrderRequest>& proposals,
    const RiskContext& risk_context,
    Ledger* ledger,
    std::vector<MatchResult>* out_match_results) {
    RiskDecision decision = guard.evaluate(proposals, risk_context);
    if (out_match_results != nullptr) {
        out_match_results->clear();
    }

    StepResult dummy_step;
    dummy_step.timestamp = current_timestamp_;
    dummy_step.step_index = step_index_;

    for (const OrderRequest& approved : decision.approved_orders) {
        const MatchResult mres = process_order(approved, dummy_step);
        if (ledger != nullptr) {
            for (const TradeEvent& trade : mres.trades) {
                if (trade.buyer_id == ledger->owner_id() ||
                    trade.seller_id == ledger->owner_id()) {
                    (void)ledger->apply_trade(trade);
                }
            }
        }
        if (out_match_results != nullptr) {
            out_match_results->push_back(mres);
        }
    }

    if (ledger != nullptr) {
        (void)ledger->mark_to_market(observable_top_of_book());
    }

    return decision;
}

CancelOrderResult MarketSimulator::cancel_agent_order(OrderId order_id) {
    ++stats_.cancellations_requested;
    const CancelOrderResult res = engine_->cancel_order(order_id);
    if (res.ok) {
        ++stats_.cancellations_acked;
    }
    return res;
}

TopOfBook MarketSimulator::observable_top_of_book() const noexcept {
    return book_.top_of_book(current_timestamp_, next_sequence_);
}

ObservableMarketView MarketSimulator::observable_market_view(std::size_t depth_levels) const {
    ObservableMarketView view;
    view.timestamp = current_timestamp_;
    view.top_of_book = observable_top_of_book();
    view.depth = book_.depth(depth_levels);
    view.recent_trades = last_step_trades_;
    view.recent_cancellations = last_step_cancellations_;
    return view;
}

}  // namespace yubi
