#include "strategy/market_maker.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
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

yubi::TopOfBook make_tob(yubi::PriceTick bid,
                         yubi::PriceTick ask,
                         yubi::Timestamp ts = 10) {
    yubi::TopOfBook tob;
    tob.timestamp = ts;
    tob.sequence = 1;
    tob.has_bid = true;
    tob.has_ask = true;
    tob.best_bid = bid;
    tob.best_ask = ask;
    tob.best_bid_qty = 10;
    tob.best_ask_qty = 10;
    return tob;
}

void test_quote_generation_and_tick_rounding() {
    yubi::FixedSpreadConfig cfg;
    cfg.half_spread_ticks = 2;
    cfg.quote_size = 5;
    yubi::FixedSpreadMarketMaker mm(cfg);

    // Symmetric integer midprice: (9998 + 10002)/2 = 10000 -> [9998, 10002]
    const auto q_even = mm.compute_target_quotes(make_tob(9998, 10002));
    CHECK(q_even.valid);
    CHECK(q_even.bid_price == 9998);
    CHECK(q_even.ask_price == 10002);
    CHECK(q_even.bid_size == 5);
    CHECK(q_even.ask_size == 5);
    CHECK(q_even.bid_price < q_even.ask_price);

    // Half-tick midprice: (9999 + 10000)/2 = 9999.5 -> floor(9997.5)=9997, ceil(10001.5)=10002
    const auto q_half = mm.compute_target_quotes(make_tob(9999, 10000));
    CHECK(q_half.valid);
    CHECK(q_half.bid_price == 9997);
    CHECK(q_half.ask_price == 10002);
    CHECK(q_half.bid_price < q_half.ask_price);

    // Lower boundary clamping near tick 1: mid = 1.5 -> bid clamps to 1, ask = 4
    const auto q_low = mm.compute_target_quotes(make_tob(1, 2));
    CHECK(q_low.valid);
    CHECK(q_low.bid_price == 1);
    CHECK(q_low.ask_price == 4);
    CHECK(q_low.bid_price < q_low.ask_price);

    // Empty, one-sided, and crossed books produce invalid quote targets
    yubi::TopOfBook empty_tob;
    CHECK(!mm.compute_target_quotes(empty_tob).valid);

    yubi::TopOfBook one_sided = empty_tob;
    one_sided.has_bid = true;
    one_sided.best_bid = 1000;
    CHECK(!mm.compute_target_quotes(one_sided).valid);

    CHECK(!mm.compute_target_quotes(make_tob(1000, 1000)).valid);
    CHECK(!mm.compute_target_quotes(make_tob(1001, 1000)).valid);

    // Invalid config rejected
    bool threw = false;
    try {
        yubi::FixedSpreadConfig bad;
        bad.half_spread_ticks = 0;
        yubi::FixedSpreadMarketMaker bad_mm(bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_order_management_deadband_and_partial_fills() {
    yubi::LimitOrderBook book;
    yubi::MatchingEngine engine(book);
    yubi::RiskConfig rcfg;
    rcfg.max_long_inventory = 50;
    rcfg.max_short_inventory = 50;
    rcfg.max_order_quantity = 10;
    yubi::RiskGuard guard(rcfg);
    yubi::Ledger ledger(yubi::kMarketMakerTraderId);

    // Seed counterparty background liquidity so external book is two-sided at [999, 1001]
    CHECK(engine.submit_order(yubi::OrderRequest{
        1, 100, yubi::Side::Buy, yubi::OrderType::Limit, yubi::TimeInForce::GTC, 999, 20, 1}).rested);
    CHECK(engine.submit_order(yubi::OrderRequest{
        2, 101, yubi::Side::Sell, yubi::OrderType::Limit, yubi::TimeInForce::GTC, 1001, 20, 1}).rested);

    yubi::FixedSpreadConfig mcfg;
    mcfg.half_spread_ticks = 2;
    mcfg.quote_size = 5;
    mcfg.price_deadband_ticks = 1;
    mcfg.size_deadband = 2;
    yubi::FixedSpreadMarketMaker mm(mcfg);

    yubi::OrderId next_id = 100;
    yubi::MarketMakerRunStats stats;

    // Step 1: initial two-sided quote placement at [998, 1002]
    const auto d1 = mm.step_with_engine(make_tob(999, 1001, 2), 2, engine, guard, ledger, next_id, &stats);
    CHECK(d1.approved_orders.size() == 2);
    CHECK(mm.has_two_sided_quotes());
    CHECK(mm.active_bid()->price == 998);
    CHECK(mm.active_ask()->price == 1002);
    const yubi::OrderId initial_bid_id = mm.active_bid()->order_id;
    const yubi::OrderId initial_ask_id = mm.active_ask()->order_id;

    // Step 2: small mid move within deadband (999.5 / 1001.5 -> mid=1000.5 -> target [998, 1003],
    // bid diff=0, ask diff=1 <= deadband=1) -> NO cancel/replace!
    const auto d2 = mm.step_with_engine(make_tob(1000, 1001, 3), 3, engine, guard, ledger, next_id, &stats);
    CHECK(d2.approved_orders.empty());
    CHECK(stats.cancellations_sent == 0);
    CHECK(mm.active_bid()->order_id == initial_bid_id);
    CHECK(mm.active_ask()->order_id == initial_ask_id);

    // Step 3: partial fill of 2 on MM bid (remaining 3, diff=2 <= size_deadband=2) -> keep resting quote
    CHECK(engine.submit_order(yubi::OrderRequest{
        10, 102, yubi::Side::Sell, yubi::OrderType::Market, yubi::TimeInForce::IOC, 0, 2, 4}).accepted);
    // Counterparty filled at 999 first (bid=999 qty 20) — cancel 999 to expose MM bid at 998, then sell 2
    CHECK(engine.cancel_order(1).ok);
    const auto hit1 = engine.submit_order(yubi::OrderRequest{
        11, 102, yubi::Side::Sell, yubi::OrderType::Market, yubi::TimeInForce::IOC, 0, 2, 4});
    CHECK(hit1.filled_quantity == 2);
    for (const auto& t : hit1.trades) {
        CHECK(ledger.apply_trade(t).ok);
    }
    const auto d3 = mm.step_with_engine(make_tob(998, 1002, 4), 4, engine, guard, ledger, next_id, &stats);
    CHECK(d3.approved_orders.empty());
    CHECK(mm.active_bid()->order_id == initial_bid_id);
    CHECK(mm.active_bid()->remaining_quantity == 3);

    // Step 4: another partial fill of 1 (remaining 2, diff=3 > size_deadband=2) -> replenish bid!
    const auto hit2 = engine.submit_order(yubi::OrderRequest{
        12, 102, yubi::Side::Sell, yubi::OrderType::Market, yubi::TimeInForce::IOC, 0, 1, 5});
    CHECK(hit2.filled_quantity == 1);
    for (const auto& t : hit2.trades) {
        CHECK(ledger.apply_trade(t).ok);
    }
    const auto d4 = mm.step_with_engine(make_tob(998, 1002, 5), 5, engine, guard, ledger, next_id, &stats);
    CHECK(d4.approved_orders.size() == 1);
    CHECK(d4.approved_orders[0].side == yubi::Side::Buy);
    CHECK(mm.active_bid()->order_id != initial_bid_id);
    CHECK(mm.active_bid()->remaining_quantity == 5);
    CHECK(mm.active_ask()->order_id == initial_ask_id);

    // Step 5: large upward jump (mid -> 1010, target [1008, 1012]) -> cancels stale ask 1002
    // BEFORE placing bid 1008 so zero self-trade rejection occurs!
    // First remove old counterparty ask at 1001 so bid 1008 rests cleanly instead of taking 1001.
    CHECK(engine.cancel_order(2).ok);
    const auto d5 = mm.step_with_engine(make_tob(1009, 1011, 6), 6, engine, guard, ledger, next_id, &stats);
    CHECK(d5.approved_orders.size() == 2);
    CHECK(d5.rejected_orders.empty());
    CHECK(mm.active_bid()->price == 1008);
    CHECK(mm.active_ask()->price == 1012);
    CHECK(book.check_invariants());

    // Step 6: empty/one-sided book withdraws quotes safely
    yubi::TopOfBook bad_tob;
    bad_tob.timestamp = 7;
    const auto d6 = mm.step_with_engine(bad_tob, 7, engine, guard, ledger, next_id, &stats);
    CHECK(d6.approved_orders.empty());
    CHECK(!mm.active_bid().has_value());
    CHECK(!mm.active_ask().has_value());
}

void test_risk_limits_and_kill_switch_enforcement() {
    yubi::LimitOrderBook book;
    yubi::MatchingEngine engine(book);
    yubi::RiskConfig rcfg;
    rcfg.max_long_inventory = 5;
    rcfg.max_short_inventory = 5;
    rcfg.max_order_quantity = 5;
    rcfg.max_loss_threshold_fp = 100LL * yubi::kMoneyScale;
    yubi::RiskGuard guard(rcfg);
    yubi::Ledger ledger(yubi::kMarketMakerTraderId);

    // Bring inventory to max_long_inventory = 5 via prior trade
    yubi::TradeEvent init_fill;
    init_fill.trade_id = 900;
    init_fill.buyer_id = yubi::kMarketMakerTraderId;
    init_fill.seller_id = 100;
    init_fill.buy_order_id = 1;
    init_fill.sell_order_id = 2;
    init_fill.maker_order_id = 1;
    init_fill.taker_order_id = 2;
    init_fill.aggressor_side = yubi::Side::Sell;
    init_fill.price = 1000;
    init_fill.quantity = 5;
    init_fill.timestamp = 1;
    CHECK(ledger.apply_trade(init_fill).ok);

    yubi::FixedSpreadConfig mcfg;
    mcfg.half_spread_ticks = 2;
    mcfg.quote_size = 5;
    yubi::FixedSpreadMarketMaker mm(mcfg);

    yubi::OrderId next_id = 100;
    // At max_long_inventory=5, RiskGuard blocks Buy (MaxLongInventoryExceeded) and approves Sell!
    const auto d = mm.step_with_engine(make_tob(999, 1001, 2), 2, engine, guard, ledger, next_id);
    CHECK(d.rejected_orders.size() == 1);
    CHECK(d.rejected_orders[0].reason == yubi::RejectReason::MaxLongInventoryExceeded);
    CHECK(d.approved_orders.size() == 1);
    CHECK(d.approved_orders[0].side == yubi::Side::Sell);
    CHECK(!mm.active_bid().has_value());
    CHECK(mm.active_ask().has_value());

    // Partially execute the outstanding ask before the halt.
    const auto partial = engine.submit_order(yubi::OrderRequest{
        77, 777, yubi::Side::Buy, yubi::OrderType::Market,
        yubi::TimeInForce::IOC, yubi::kInvalidPriceTick, 2, 2});
    CHECK(partial.filled_quantity == 2);
    CHECK(partial.remaining_quantity == 0);
    for (const auto& trade : partial.trades) {
        CHECK(ledger.apply_trade(trade).ok);
        mm.on_trade(trade);
    }
    CHECK(ledger.inventory() == 3);
    CHECK(mm.active_ask().has_value());

    // Trigger kill switch -> cancels remaining ask and refuses new quotes
    guard.trigger_kill_switch("TEST_HALT");
    const auto d_halt = mm.step_with_engine(make_tob(999, 1001, 3), 3, engine, guard, ledger, next_id);
    CHECK(d_halt.approved_orders.empty());
    CHECK(!mm.active_bid().has_value());
    CHECK(!mm.active_ask().has_value());
    CHECK(book.empty());
    CHECK(ledger.inventory() == 3);  // halt cancels quotes but does not liquidate

    // Repeated activation remains latched; no proposal can create exposure.
    guard.trigger_kill_switch("REPEATED_HALT");
    const auto repeated = mm.step_with_engine(make_tob(999, 1001, 4), 4,
                                               engine, guard, ledger, next_id);
    CHECK(repeated.kill_switch_triggered);
    CHECK(repeated.approved_orders.empty());
    CHECK(ledger.inventory() == 3);
    CHECK(book.empty());
}

void test_end_to_end_simulator_and_determinism() {
    yubi::SystemConfig cfg;
    std::string err;
#ifdef YUBI_SOURCE_DIR
    const std::string base_dir = YUBI_SOURCE_DIR;
#else
    const std::string base_dir = ".";
#endif
    CHECK(yubi::load_config_file(base_dir + "/config/default.conf", cfg, err));
    cfg.simulation.seed = 42;
    cfg.simulation.num_steps = 3000;
    cfg.strategy.fixed_half_spread_ticks = 2;
    cfg.strategy.base_quote_size = 5;
    cfg.strategy.deadband_ticks = 1;
    cfg.strategy.size_deadband = 2;

    auto run_once = [&](const yubi::SystemConfig& run_cfg) {
        yubi::MarketSimulator sim(run_cfg, false);
        yubi::RiskGuard guard(run_cfg.risk, yubi::kMarketMakerTraderId);
        yubi::Ledger ledger(yubi::kMarketMakerTraderId, run_cfg.accounting);
        yubi::FixedSpreadMarketMaker mm(
            yubi::FixedSpreadConfig::from_strategy_config(run_cfg.strategy));
        const auto stats = mm.run_simulation(sim, guard, ledger, run_cfg.simulation.num_steps);
        CHECK(sim.book().check_invariants());
        const auto tob = sim.observable_top_of_book();
        if (tob.is_two_sided()) {
            CHECK(ledger.check_invariants(tob.midprice_fp()));
        }
        CHECK(std::abs(ledger.inventory()) <= run_cfg.risk.max_long_inventory);
        return stats;
    };

    const auto s1 = run_once(cfg);
    const auto s2 = run_once(cfg);

    // Exact deterministic reproducibility
    CHECK(s1.total_steps == 3000);
    CHECK(s1.fill_count == s2.fill_count);
    CHECK(s1.total_filled_qty == s2.total_filled_qty);
    CHECK(s1.final_inventory == s2.final_inventory);
    CHECK(s1.net_pnl_fp == s2.net_pnl_fp);
    CHECK(s1.two_sided_quoted_steps == s2.two_sided_quoted_steps);
    CHECK(s1.fill_count > 0);
    CHECK(s1.quote_uptime_pct() > 50.0);

    std::cout << "[Fixed-Spread Sample Run | regime=normal | seed=" << cfg.simulation.seed
              << " | steps=" << s1.total_steps << "]\n"
              << "  Fills:            " << s1.fill_count
              << " (qty=" << s1.total_filled_qty << ")\n"
              << "  Final Inventory:  " << s1.final_inventory << " units\n"
              << "  Realized P&L:     " << yubi::money_fp_to_tick_units(s1.realized_pnl_fp) << " ticks\n"
              << "  Unrealized P&L:   " << yubi::money_fp_to_tick_units(s1.unrealized_pnl_fp) << " ticks\n"
              << "  Total Fees:       " << yubi::money_fp_to_tick_units(s1.total_fees_fp) << " ticks\n"
              << "  Net P&L:          " << yubi::money_fp_to_tick_units(s1.net_pnl_fp) << " ticks\n"
              << "  Max Drawdown:     " << yubi::money_fp_to_tick_units(s1.max_drawdown_fp) << " ticks\n"
              << "  Quote Uptime:     " << s1.quote_uptime_pct() << "% ("
              << s1.two_sided_quoted_steps << "/" << s1.eligible_steps << ")\n"
              << "  Orders Approved/Rejected: " << s1.orders_approved << "/"
              << s1.orders_rejected << "\n";
}

}  // namespace

int main() {
    test_quote_generation_and_tick_rounding();
    test_order_management_deadband_and_partial_fills();
    test_risk_limits_and_kill_switch_enforcement();
    test_end_to_end_simulator_and_determinism();

    if (g_failures == 0) {
        std::cout << "All market_maker_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
