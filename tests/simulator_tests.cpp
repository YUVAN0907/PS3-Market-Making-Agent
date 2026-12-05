#include "simulator/market_simulator.hpp"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL [line " << line << "]: " << expr << '\n';
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool events_equal(const yubi::Event& a, const yubi::Event& b) {
    if (a.timestamp != b.timestamp || a.sequence != b.sequence || a.type != b.type) {
        return false;
    }
    switch (a.type) {
        case yubi::EventType::OrderSubmitted: {
            const auto& x = std::get<yubi::OrderSubmittedEvent>(a.payload).request;
            const auto& y = std::get<yubi::OrderSubmittedEvent>(b.payload).request;
            return x.order_id == y.order_id && x.trader_id == y.trader_id &&
                   x.side == y.side && x.type == y.type && x.tif == y.tif &&
                   x.price == y.price && x.quantity == y.quantity &&
                   x.timestamp == y.timestamp;
        }
        case yubi::EventType::OrderAccepted: {
            const auto& x = std::get<yubi::OrderAcceptedEvent>(a.payload);
            const auto& y = std::get<yubi::OrderAcceptedEvent>(b.payload);
            return x.order_id == y.order_id && x.trader_id == y.trader_id &&
                   x.side == y.side && x.price == y.price &&
                   x.remaining_qty == y.remaining_qty;
        }
        case yubi::EventType::OrderRejected: {
            const auto& x = std::get<yubi::OrderRejectedEvent>(a.payload);
            const auto& y = std::get<yubi::OrderRejectedEvent>(b.payload);
            return x.order_id == y.order_id && x.reason == y.reason;
        }
        case yubi::EventType::CancelRequested: {
            const auto& x = std::get<yubi::CancelRequestedEvent>(a.payload);
            const auto& y = std::get<yubi::CancelRequestedEvent>(b.payload);
            return x.order_id == y.order_id && x.trader_id == y.trader_id;
        }
        case yubi::EventType::CancelAcknowledged: {
            const auto& x = std::get<yubi::CancelAcknowledgedEvent>(a.payload);
            const auto& y = std::get<yubi::CancelAcknowledgedEvent>(b.payload);
            return x.order_id == y.order_id && x.cancelled_qty == y.cancelled_qty;
        }
        case yubi::EventType::CancelRejected: {
            const auto& x = std::get<yubi::CancelRejectedEvent>(a.payload);
            const auto& y = std::get<yubi::CancelRejectedEvent>(b.payload);
            return x.order_id == y.order_id && x.reason == y.reason;
        }
        case yubi::EventType::Trade: {
            const auto& x = std::get<yubi::TradeEvent>(a.payload);
            const auto& y = std::get<yubi::TradeEvent>(b.payload);
            return x.trade_id == y.trade_id && x.buy_order_id == y.buy_order_id &&
                   x.sell_order_id == y.sell_order_id && x.price == y.price &&
                   x.quantity == y.quantity && x.timestamp == y.timestamp;
        }
        case yubi::EventType::BookUpdate: {
            const auto& x = std::get<yubi::BookUpdateEvent>(a.payload).top_of_book;
            const auto& y = std::get<yubi::BookUpdateEvent>(b.payload).top_of_book;
            return x.has_bid == y.has_bid && x.has_ask == y.has_ask &&
                   x.best_bid == y.best_bid && x.best_ask == y.best_ask &&
                   x.best_bid_qty == y.best_bid_qty && x.best_ask_qty == y.best_ask_qty;
        }
        case yubi::EventType::TimerTick:
            return std::get<yubi::TimerTickEvent>(a.payload).step_index ==
                   std::get<yubi::TimerTickEvent>(b.payload).step_index;
    }
    return false;
}

void verify_step_invariants(const yubi::StepResult& step_res,
                            const yubi::LimitOrderBook& book,
                            yubi::Timestamp expected_ts,
                            yubi::SequenceNumber& last_seq) {
    CHECK(step_res.timestamp == expected_ts);
    CHECK(book.check_invariants());
    CHECK(!step_res.top_of_book.is_crossed());
    if (step_res.top_of_book.has_bid) {
        CHECK(step_res.top_of_book.best_bid > 0);
        CHECK(step_res.top_of_book.best_bid_qty > 0);
    }
    if (step_res.top_of_book.has_ask) {
        CHECK(step_res.top_of_book.best_ask > 0);
        CHECK(step_res.top_of_book.best_ask_qty > 0);
    }
    for (const auto& ev : step_res.events) {
        CHECK(ev.timestamp == expected_ts);
        CHECK(ev.sequence > last_seq);
        last_seq = ev.sequence;
        if (ev.type == yubi::EventType::Trade) {
            const auto& t = std::get<yubi::TradeEvent>(ev.payload);
            CHECK(t.trade_id > 0);
            CHECK(t.price > 0);
            CHECK(t.quantity > 0);
            CHECK(t.buyer_id != t.seller_id);
        } else if (ev.type == yubi::EventType::OrderSubmitted) {
            const auto& r = std::get<yubi::OrderSubmittedEvent>(ev.payload).request;
            CHECK(r.quantity > 0);
            if (r.type == yubi::OrderType::Limit) {
                CHECK(r.price > 0);
            }
        }
    }
}

void test_seed_reproducibility_and_divergence() {
    yubi::SystemConfig cfg;
    cfg.simulation.seed = 2026;
    cfg.simulation.num_steps = 400;
    yubi::apply_regime_preset(cfg.simulation, yubi::MarketRegime::CombinedAdversarial);

    yubi::MarketSimulator sim1(cfg, true);
    yubi::MarketSimulator sim2(cfg, true);

    sim1.run_all();
    sim2.run_all();

    CHECK(sim1.event_history().size() == sim2.event_history().size());
    CHECK(!sim1.event_history().empty());
    CHECK(sim1.latent_fair_ticks() == sim2.latent_fair_ticks());
    CHECK(sim1.stats().trades_executed == sim2.stats().trades_executed);
    CHECK(sim1.stats().total_traded_volume == sim2.stats().total_traded_volume);

    bool all_equal = (sim1.event_history().size() == sim2.event_history().size());
    for (std::size_t i = 0; i < sim1.event_history().size() && all_equal; ++i) {
        if (!events_equal(sim1.event_history()[i], sim2.event_history()[i])) {
            all_equal = false;
        }
    }
    CHECK(all_equal);

    // Resetting sim1 and re-running produces the exact same history
    sim1.reset();
    sim1.run_all();
    CHECK(sim1.event_history().size() == sim2.event_history().size());
    CHECK(sim1.latent_fair_ticks() == sim2.latent_fair_ticks());

    // Different seed diverges
    yubi::SystemConfig cfg_diff = cfg;
    cfg_diff.simulation.seed = 9999;
    yubi::MarketSimulator sim_diff(cfg_diff, true);
    sim_diff.run_all();
    CHECK(sim_diff.latent_fair_ticks() != sim1.latent_fair_ticks());
}

void test_all_scenarios_from_config() {
    yubi::SystemConfig base_cfg;
    std::string err;
#ifdef YUBI_SOURCE_DIR
    const std::string base_dir = YUBI_SOURCE_DIR;
#else
    const std::string base_dir = ".";
#endif
    CHECK(yubi::load_config_file(base_dir + "/config/default.conf", base_cfg, err));

    std::vector<yubi::NamedScenarioConfig> scenarios;
    CHECK(yubi::load_scenarios_file(base_dir + "/config/scenarios.conf",
                                    base_cfg, scenarios, err));
    CHECK(scenarios.size() == 8);

    double uptrend_end_fair = 0.0;
    double downtrend_end_fair = 0.0;
    std::uint64_t jump_regime_jumps = 0;
    std::uint64_t spoof_regime_cancels = 0;

    for (auto& sc : scenarios) {
        sc.config.simulation.num_steps = 500;
        yubi::MarketSimulator sim(sc.config, false);
        yubi::SequenceNumber last_seq = 0;
        for (std::int64_t t = 1; t <= 500; ++t) {
            const auto step_res = sim.step();
            verify_step_invariants(step_res, sim.book(), t, last_seq);
        }
        CHECK(sim.stats().steps_executed == 500);
        CHECK(sim.stats().orders_submitted > 0);
        CHECK(sim.stats().trades_executed > 0);

        if (sc.name == "strong_uptrend") {
            uptrend_end_fair = sim.latent_fair_ticks();
        } else if (sc.name == "strong_downtrend") {
            downtrend_end_fair = sim.latent_fair_ticks();
        } else if (sc.name == "price_jump") {
            jump_regime_jumps = sim.stats().latent_jumps;
        } else if (sc.name == "spoofing_heavy") {
            spoof_regime_cancels = sim.stats().cancellations_acked;
        }
    }

    CHECK(uptrend_end_fair > downtrend_end_fair);
    CHECK(jump_regime_jumps > 0);
    CHECK(spoof_regime_cancels > 0);
}

void test_individual_trader_categories_and_causality() {
    // 1. Informed trader reacts to latent fair value divergence
    {
        yubi::SystemConfig cfg;
        cfg.simulation.seed = 77;
        cfg.simulation.base_volatility = 0.0;
        cfg.simulation.jump_probability = 0.0;
        cfg.simulation.drift_ticks = 2.0;  // Latent climbs past best_ask=10001 on step 1
        cfg.simulation.noise_trader_rate = 0.0;
        cfg.simulation.informed_trader_rate = 3.0;
        cfg.simulation.momentum_trader_rate = 0.0;
        cfg.simulation.spoofing_trader_rate = 0.0;

        yubi::MarketSimulator sim(cfg, true);
        sim.run(10);
        std::size_t informed_trades = 0;
        for (const auto& ev : sim.event_history()) {
            if (ev.type == yubi::EventType::Trade) {
                const auto& tr = std::get<yubi::TradeEvent>(ev.payload);
                if (tr.buyer_id == yubi::kInformedTraderId ||
                    tr.seller_id == yubi::kInformedTraderId) {
                    ++informed_trades;
                }
            }
        }
        CHECK(informed_trades > 0);
    }

    // 2. Spoofing trader posts large orders (>= 25 qty) and cancels them rapidly
    {
        yubi::SystemConfig cfg;
        cfg.simulation.seed = 88;
        cfg.simulation.noise_trader_rate = 0.0;
        cfg.simulation.informed_trader_rate = 0.0;
        cfg.simulation.momentum_trader_rate = 0.0;
        cfg.simulation.spoofing_trader_rate = 2.0;

        yubi::MarketSimulator sim(cfg, true);
        sim.run(20);
        std::size_t spoof_orders = 0;
        std::size_t spoof_cancels = 0;
        for (const auto& ev : sim.event_history()) {
            if (ev.type == yubi::EventType::OrderSubmitted) {
                const auto& req = std::get<yubi::OrderSubmittedEvent>(ev.payload).request;
                if (req.trader_id == yubi::kSpoofingTraderId) {
                    CHECK(req.quantity >= 25);
                    ++spoof_orders;
                }
            } else if (ev.type == yubi::EventType::CancelAcknowledged) {
                const auto& ack = std::get<yubi::CancelAcknowledgedEvent>(ev.payload);
                if (ack.trader_id == yubi::kSpoofingTraderId) {
                    ++spoof_cancels;
                }
            }
        }
        CHECK(spoof_orders > 0);
        CHECK(spoof_cancels > 0);
    }

    // 3. Momentum trader is strictly causal and reacts after lookback window
    {
        yubi::SystemConfig cfg;
        cfg.simulation.seed = 55;
        cfg.simulation.noise_trader_rate = 1.5;
        cfg.simulation.informed_trader_rate = 0.8;
        cfg.simulation.momentum_trader_rate = 3.0;
        cfg.simulation.spoofing_trader_rate = 0.0;
        cfg.simulation.drift_ticks = 0.8;

        yubi::MarketSimulator sim(cfg, true);
        // First 5 steps: momentum lookback=12 has not filled yet -> zero momentum orders
        sim.run(5);
        std::size_t early_mom = 0;
        for (const auto& ev : sim.event_history()) {
            if (ev.type == yubi::EventType::OrderSubmitted &&
                std::get<yubi::OrderSubmittedEvent>(ev.payload).request.trader_id ==
                    yubi::kMomentumTraderId) {
                ++early_mom;
            }
        }
        CHECK(early_mom == 0);

        sim.run(60);
        std::size_t later_mom = 0;
        for (const auto& ev : sim.event_history()) {
            if (ev.type == yubi::EventType::OrderSubmitted &&
                std::get<yubi::OrderSubmittedEvent>(ev.payload).request.trader_id ==
                    yubi::kMomentumTraderId) {
                ++later_mom;
            }
        }
        CHECK(later_mom > 0);
    }
}

void test_risk_guard_and_ledger_integration() {
    yubi::SystemConfig cfg;
    cfg.simulation.seed = 31415;
    cfg.risk.max_long_inventory = 30;
    cfg.risk.max_short_inventory = 30;
    cfg.risk.max_order_quantity = 10;
    cfg.accounting.initial_cash_fp = 100'000LL * yubi::kMoneyScale;
    cfg.accounting.maker_fee_bps = -1;
    cfg.accounting.taker_fee_bps = 2;

    yubi::MarketSimulator sim(cfg, false);
    yubi::RiskGuard guard(cfg.risk, yubi::kMarketMakerTraderId);
    yubi::Ledger ledger(yubi::kMarketMakerTraderId, cfg.accounting);

    // Run a few warmup steps
    sim.run(10);

    const auto tob = sim.observable_top_of_book();
    CHECK(tob.is_two_sided());

    yubi::RiskContext rctx;
    rctx.current_timestamp = sim.current_timestamp();
    rctx.market_data = tob;
    rctx.current_inventory = ledger.inventory();
    rctx.current_net_pnl_fp = ledger.net_pnl_fp(tob.midprice_fp());

    const yubi::OrderId valid_bid_id = sim.allocate_order_id();
    const yubi::OrderId valid_ask_id = sim.allocate_order_id();
    const yubi::OrderId bad_oversize_id = sim.allocate_order_id();

    // Propose two valid passive/near-touch quotes plus one oversized order
    std::vector<yubi::OrderRequest> proposals{
        yubi::OrderRequest{valid_bid_id, yubi::kMarketMakerTraderId, yubi::Side::Buy,
                           yubi::OrderType::Limit, yubi::TimeInForce::GTC,
                           tob.best_bid, 5, sim.current_timestamp()},
        yubi::OrderRequest{valid_ask_id, yubi::kMarketMakerTraderId, yubi::Side::Sell,
                           yubi::OrderType::Limit, yubi::TimeInForce::GTC,
                           tob.best_ask, 5, sim.current_timestamp()},
        yubi::OrderRequest{bad_oversize_id, yubi::kMarketMakerTraderId, yubi::Side::Buy,
                           yubi::OrderType::Limit, yubi::TimeInForce::GTC,
                           tob.best_bid - 1, 15, sim.current_timestamp()},  // > max_order_qty=10
    };

    const yubi::RiskDecision decision =
        sim.submit_agent_orders(guard, proposals, rctx, &ledger);
    CHECK(decision.approved_orders.size() == 2);
    CHECK(decision.rejected_orders.size() == 1);
    CHECK(decision.rejected_orders[0].reason == yubi::RejectReason::MaxOrderSizeExceeded);
    CHECK(!sim.book().contains_order(bad_oversize_id));

    // Step forward and forward any fills for kMarketMakerTraderId into Ledger
    for (int t = 0; t < 150; ++t) {
        const auto step_res = sim.step();
        for (const auto& trade : step_res.trades) {
            if (trade.buyer_id == yubi::kMarketMakerTraderId ||
                trade.seller_id == yubi::kMarketMakerTraderId) {
                CHECK(ledger.apply_trade(trade).ok);
            }
        }
        if (step_res.top_of_book.is_two_sided()) {
            CHECK(ledger.mark_to_market(step_res.top_of_book));
            CHECK(ledger.check_invariants(step_res.top_of_book.midprice_fp()));
        }
    }

    // Cancel any remaining resting MM quotes cleanly
    if (sim.book().contains_order(valid_bid_id)) {
        CHECK(sim.cancel_agent_order(valid_bid_id).ok);
    }
    if (sim.book().contains_order(valid_ask_id)) {
        CHECK(sim.cancel_agent_order(valid_ask_id).ok);
    }
    CHECK(sim.book().check_invariants());
}

void test_large_event_sequence_stress() {
    yubi::SystemConfig cfg;
    cfg.simulation.seed = 424242;
    cfg.simulation.num_steps = 20'000;
    yubi::apply_regime_preset(cfg.simulation, yubi::MarketRegime::CombinedAdversarial);

    yubi::MarketSimulator sim(cfg, false);
    yubi::SequenceNumber last_seq = 0;
    for (std::int64_t t = 1; t <= cfg.simulation.num_steps; ++t) {
        const auto res = sim.step();
        CHECK(res.timestamp == t);
        CHECK(!res.top_of_book.is_crossed());
        CHECK(sim.book().check_invariants());
        for (const auto& ev : res.events) {
            CHECK(ev.sequence > last_seq);
            last_seq = ev.sequence;
        }
    }
    CHECK(sim.stats().steps_executed == 20'000);
    CHECK(sim.stats().trades_executed > 1'000);
    CHECK(sim.latent_fair_ticks() >= 10.0);
}

void test_trend_price_discovery_regression() {
    yubi::SystemConfig cfg;
    cfg.simulation.seed = 11;
    cfg.simulation.num_steps = 4000;
    yubi::apply_regime_preset(cfg.simulation, yubi::MarketRegime::StrongUptrend);
    cfg.simulation.seed = 11;
    yubi::MarketSimulator sim(cfg, false);
    const double initial_fair = sim.latent_fair_ticks();
    const double initial_mid = sim.observable_top_of_book().midprice_ticks();
    double last_valid_mid = initial_mid;
    std::uint64_t two_sided = 0;
    for (int i = 0; i < cfg.simulation.num_steps; ++i) {
        const auto step = sim.step();
        if (step.top_of_book.is_two_sided()) {
            last_valid_mid = step.top_of_book.midprice_ticks();
            ++two_sided;
        }
    }
    const double fair_move = sim.latent_fair_ticks() - initial_fair;
    const double observed_move = last_valid_mid - initial_mid;
    // Directional informed flow must eventually propagate into public quotes;
    // avoid requiring equality to hidden fair value or a seed-specific endpoint.
    CHECK(fair_move > 500.0);
    CHECK(observed_move > 20.0);
    CHECK(two_sided > static_cast<std::uint64_t>(cfg.simulation.num_steps / 4));
}

void test_public_flow_impact_model_and_liquidity_replenishment() {
    using namespace yubi;
    PublicFlowImpactModel model(0.5, 0.25, 3.0);
    CHECK(model.value() == 0.0);
    CHECK(model.update(0) == 0.0);                 // zero flow
    CHECK(model.update(4) == 1.0);                 // positive sign
    CHECK(model.last_decayed_value() == 0.0);
    CHECK(model.update(0) == 0.5);                // decay
    CHECK(model.update(-4) == -0.75);             // alternating flow
    CHECK(model.update(1000) == 3.0);              // upper bound
    CHECK(model.update(-1000) == -3.0);            // lower bound
    CHECK(model.update(0) == -1.5);                // bounded-state decay

    LimitOrderBook book;
    MatchingEngine engine(book);
    OrderRequest ask{1, 900, Side::Sell, OrderType::Limit, TimeInForce::GTC, 101, 5, 0};
    CHECK(engine.submit_order(ask).accepted);
    const TopOfBook one_sided = book.top_of_book(0);
    CHECK(!one_sided.has_bid && one_sided.has_ask);
    NoiseTraderAgent noise;
    std::mt19937_64 rng(1234);
    OrderId next_id = 2;
    const auto actions = noise.generate_actions(1, 20.0, one_sided, 1.0, 0.0,
                                                book, rng, next_id);
    bool restored_bid = false;
    for (const auto& order : actions.new_orders) {
        if (order.side == Side::Buy && order.type == OrderType::Limit && order.quantity > 0) {
            restored_bid = true;
            break;
        }
    }
    CHECK(restored_bid);
}

}  // namespace

int main() {
    test_seed_reproducibility_and_divergence();
    test_all_scenarios_from_config();
    test_individual_trader_categories_and_causality();
    test_risk_guard_and_ledger_integration();
    test_large_event_sequence_stress();
    test_trend_price_discovery_regression();
    test_public_flow_impact_model_and_liquidity_replenishment();

    if (g_failures == 0) {
        std::cout << "All simulator_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
