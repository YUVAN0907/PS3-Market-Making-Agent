#include "risk/risk_guard.hpp"

#include <iostream>
#include <limits>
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
                         yubi::Timestamp ts = 100) {
    yubi::TopOfBook tob;
    tob.timestamp = ts;
    tob.sequence = 1;
    tob.has_bid = true;
    tob.has_ask = true;
    tob.best_bid = bid;
    tob.best_bid_qty = 10;
    tob.best_ask = ask;
    tob.best_ask_qty = 10;
    return tob;
}

yubi::OrderRequest make_limit(yubi::OrderId id,
                              yubi::Side side,
                              yubi::PriceTick price,
                              yubi::Quantity qty,
                              yubi::TraderId trader = yubi::kMarketMakerTraderId) {
    return yubi::OrderRequest{
        id,
        trader,
        side,
        yubi::OrderType::Limit,
        yubi::TimeInForce::GTC,
        price,
        qty,
        100,
    };
}

yubi::Order make_open_order(yubi::OrderId id,
                            yubi::Side side,
                            yubi::PriceTick price,
                            yubi::Quantity initial_qty,
                            yubi::Quantity remaining_qty,
                            yubi::OrderStatus status,
                            yubi::TraderId trader = yubi::kMarketMakerTraderId) {
    yubi::Order o;
    o.order_id = id;
    o.trader_id = trader;
    o.side = side;
    o.type = yubi::OrderType::Limit;
    o.tif = yubi::TimeInForce::GTC;
    o.price = price;
    o.initial_quantity = initial_qty;
    o.remaining_quantity = remaining_qty;
    o.status = status;
    o.created_at = 90;
    o.updated_at = 95;
    return o;
}

void test_normal_quoting_and_invalid_inputs() {
    yubi::RiskConfig cfg;
    cfg.max_long_inventory = 50;
    cfg.max_short_inventory = 50;
    cfg.max_order_quantity = 20;
    cfg.max_notional_exposure_fp = 1'000'000LL * yubi::kMoneyScale;
    yubi::RiskGuard guard(cfg);

    yubi::RiskContext ctx;
    ctx.current_timestamp = 100;
    ctx.market_data = make_tob(998, 1002, 100);

    // Valid two-sided quote pair
    const auto ok_pair = guard.evaluate_quote_pair(
        make_limit(1, yubi::Side::Buy, 999, 10),
        make_limit(2, yubi::Side::Sell, 1001, 10),
        ctx);
    CHECK(ok_pair.approved_orders.size() == 2);
    CHECK(ok_pair.rejected_orders.empty());
    CHECK(!ok_pair.cancel_all);
    CHECK(ok_pair.exposure.max_possible_inventory == 10);
    CHECK(ok_pair.exposure.min_possible_inventory == -10);

    // Invalid inputs
    const auto bad = guard.evaluate({
        make_limit(0, yubi::Side::Buy, 999, 5),
        make_limit(10, yubi::Side::Buy, 999, 5, 999),  // wrong trader_id
        make_limit(11, yubi::Side::Buy, 0, 5),
        make_limit(12, yubi::Side::Buy, -10, 5),
        make_limit(13, yubi::Side::Sell, 1001, 0),
        make_limit(14, yubi::Side::Sell, 1001, -2),
        yubi::OrderRequest{15, yubi::kMarketMakerTraderId, yubi::Side::Buy,
                           yubi::OrderType::Market, yubi::TimeInForce::GTC, 0, 5, 100},
        make_limit(16, yubi::Side::Buy, 999, 25),  // exceeds max_order_quantity=20
    }, ctx);

    CHECK(bad.approved_orders.empty());
    CHECK(bad.rejected_orders.size() == 8);
    CHECK(bad.rejected_orders[0].reason == yubi::RejectReason::InvalidOrderId);
    CHECK(bad.rejected_orders[1].reason == yubi::RejectReason::InvalidTraderId);
    CHECK(bad.rejected_orders[2].reason == yubi::RejectReason::InvalidPrice);
    CHECK(bad.rejected_orders[3].reason == yubi::RejectReason::InvalidPrice);
    CHECK(bad.rejected_orders[4].reason == yubi::RejectReason::InvalidQuantity);
    CHECK(bad.rejected_orders[5].reason == yubi::RejectReason::InvalidQuantity);
    CHECK(bad.rejected_orders[6].reason == yubi::RejectReason::InvalidTimeInForce);
    CHECK(bad.rejected_orders[7].reason == yubi::RejectReason::MaxOrderSizeExceeded);
}

void test_inventory_limits_and_no_netting_pending_exposure() {
    yubi::RiskConfig cfg;
    cfg.max_long_inventory = 30;
    cfg.max_short_inventory = 25;
    cfg.max_order_quantity = 20;
    cfg.max_notional_exposure_fp = 10'000'000LL * yubi::kMoneyScale;
    yubi::RiskGuard guard(cfg);

    yubi::RiskContext ctx;
    ctx.current_timestamp = 100;
    ctx.market_data = make_tob(995, 1005, 100);
    ctx.current_inventory = 10;

    // Open orders: Buy 12 (Active) + Sell 20 (Active).
    // Must NOT net +12 against -20:
    //   max_possible_inventory = 10 + 12 = 22 <= 30 (8 remaining buy room)
    //   min_possible_inventory = 10 - 20 = -10 >= -25 (15 remaining sell room)
    ctx.open_orders = {
        make_open_order(1, yubi::Side::Buy, 994, 12, 12, yubi::OrderStatus::Active),
        make_open_order(2, yubi::Side::Sell, 1006, 20, 20, yubi::OrderStatus::Active),
    };

    // Buy 9 pushes max_possible to 31 > 30 -> rejected; Buy 8 pushes to 30 -> approved;
    // Sell 16 pushes min_possible to -26 < -25 -> rejected; Sell 15 pushes to -25 -> approved.
    const auto res = guard.evaluate({
        make_limit(10, yubi::Side::Buy, 993, 9),
        make_limit(11, yubi::Side::Buy, 993, 8),
        make_limit(12, yubi::Side::Sell, 1007, 16),
        make_limit(13, yubi::Side::Sell, 1007, 15),
    }, ctx);

    CHECK(res.approved_orders.size() == 2);
    CHECK(res.approved_orders[0].order_id == 11);
    CHECK(res.approved_orders[1].order_id == 13);
    CHECK(res.rejected_orders.size() == 2);
    CHECK(res.rejected_orders[0].reason == yubi::RejectReason::MaxLongInventoryExceeded);
    CHECK(res.rejected_orders[1].reason == yubi::RejectReason::MaxShortInventoryExceeded);
    CHECK(res.exposure.max_possible_inventory == 30);
    CHECK(res.exposure.min_possible_inventory == -25);

    // Even when already at max_long_inventory, reducing sell order is permitted
    ctx.current_inventory = 30;
    ctx.open_orders.clear();
    const auto unwind = guard.evaluate({
        make_limit(20, yubi::Side::Buy, 995, 1),
        make_limit(21, yubi::Side::Sell, 1000, 10),
    }, ctx);
    CHECK(unwind.approved_orders.size() == 1);
    CHECK(unwind.approved_orders[0].order_id == 21);
    CHECK(unwind.rejected_orders.size() == 1);
    CHECK(unwind.rejected_orders[0].reason == yubi::RejectReason::MaxLongInventoryExceeded);
}

void test_exact_position_boundaries_and_cancel_pending_retention() {
    yubi::RiskConfig cfg;
    cfg.max_long_inventory = 10;
    cfg.max_short_inventory = 8;
    cfg.max_order_quantity = 10;
    yubi::RiskGuard guard(cfg);
    yubi::RiskContext ctx;
    ctx.current_timestamp = 50;
    ctx.market_data = make_tob(998, 1002, 50);
    ctx.current_inventory = 7;
    auto exact_long = guard.evaluate({make_limit(1, yubi::Side::Buy, 997, 3)}, ctx);
    CHECK(exact_long.approved_orders.size() == 1);
    ctx.current_inventory = 8;
    auto over_long = guard.evaluate({make_limit(2, yubi::Side::Buy, 997, 3)}, ctx);
    CHECK(over_long.rejected_orders.size() == 1);
    CHECK(over_long.rejected_orders[0].reason == yubi::RejectReason::MaxLongInventoryExceeded);
    ctx.current_inventory = -5;
    auto exact_short = guard.evaluate({make_limit(3, yubi::Side::Sell, 1003, 3)}, ctx);
    CHECK(exact_short.approved_orders.size() == 1);
    ctx.current_inventory = -6;
    auto over_short = guard.evaluate({make_limit(4, yubi::Side::Sell, 1003, 3)}, ctx);
    CHECK(over_short.rejected_orders.size() == 1);
    CHECK(over_short.rejected_orders[0].reason == yubi::RejectReason::MaxShortInventoryExceeded);

    // CancelPending orders remain charged against worst-case exposure.
    ctx.current_inventory = 7;
    yubi::Order pending;
    pending.order_id = 90; pending.trader_id = yubi::kMarketMakerTraderId;
    pending.side = yubi::Side::Buy; pending.price = 997;
    pending.remaining_quantity = 3; pending.status = yubi::OrderStatus::CancelPending;
    ctx.open_orders = {pending};
    const auto held = guard.evaluate({make_limit(5, yubi::Side::Buy, 997, 1)}, ctx);
    CHECK(held.exposure.pending_buy_qty == 3);
    CHECK(held.exposure.max_possible_inventory == 10);
    CHECK(held.rejected_orders.size() == 1);
}

void test_cancel_pending_and_partial_fill_exposure() {
    yubi::RiskConfig cfg;
    cfg.max_long_inventory = 20;
    cfg.max_short_inventory = 20;
    cfg.max_order_quantity = 20;
    cfg.max_notional_exposure_fp = 10'000'000LL * yubi::kMoneyScale;
    yubi::RiskGuard guard(cfg);

    yubi::RiskContext ctx;
    ctx.current_timestamp = 100;
    ctx.market_data = make_tob(995, 1005, 100);
    ctx.current_inventory = 10;

    // CancelPending buy of remaining_quantity=8 (after partial fill of 2 from 10)
    // still counts as 8 toward pending exposure until CancelAck arrives.
    ctx.open_orders = {
        make_open_order(1, yubi::Side::Buy, 995, 10, 8, yubi::OrderStatus::CancelPending),
    };

    // max_possible = 10 + 8 = 18; Buy 3 -> 21 > 20 -> rejected; Buy 2 -> 20 -> approved
    const auto while_pending = guard.evaluate({
        make_limit(2, yubi::Side::Buy, 994, 3),
        make_limit(3, yubi::Side::Buy, 994, 2),
    }, ctx);
    CHECK(while_pending.rejected_orders.size() == 1);
    CHECK(while_pending.rejected_orders[0].reason == yubi::RejectReason::MaxLongInventoryExceeded);
    CHECK(while_pending.approved_orders.size() == 1);
    CHECK(while_pending.approved_orders[0].order_id == 3);

    // After cancellation acknowledgment (order status becomes Cancelled / removed from open)
    ctx.open_orders[0].status = yubi::OrderStatus::Cancelled;
    const auto after_ack = guard.evaluate({
        make_limit(4, yubi::Side::Buy, 994, 10),
    }, ctx);
    CHECK(after_ack.approved_orders.size() == 1);
    CHECK(after_ack.exposure.pending_buy_qty == 10);
    CHECK(after_ack.exposure.max_possible_inventory == 20);
}

void test_crossed_quotes_and_self_trade_prevention() {
    yubi::RiskConfig cfg;
    cfg.self_trade_policy = yubi::SelfTradePolicy::RejectIncoming;
    yubi::RiskGuard guard(cfg);

    yubi::RiskContext ctx;
    ctx.current_timestamp = 100;
    ctx.market_data = make_tob(998, 1002, 100);

    // Crossed quote pair rejected atomically
    const auto crossed_pair = guard.evaluate_quote_pair(
        make_limit(1, yubi::Side::Buy, 1001, 5),
        make_limit(2, yubi::Side::Sell, 1001, 5),
        ctx);
    CHECK(crossed_pair.approved_orders.empty());
    CHECK(crossed_pair.rejected_orders.size() == 2);
    CHECK(crossed_pair.rejected_orders[0].reason == yubi::RejectReason::CrossedQuote);
    CHECK(crossed_pair.rejected_orders[1].reason == yubi::RejectReason::CrossedQuote);

    // Crossed batch inside evaluate()
    const auto crossed_batch = guard.evaluate({
        make_limit(3, yubi::Side::Buy, 999, 5),
        make_limit(4, yubi::Side::Sell, 999, 5),
    }, ctx);
    CHECK(crossed_batch.approved_orders.size() == 1);
    CHECK(crossed_batch.rejected_orders.size() == 1);
    CHECK(crossed_batch.rejected_orders[0].reason == yubi::RejectReason::CrossedQuote);

    // Crossing own CancelPending / Active resting quote -> SelfTradePrevented
    ctx.open_orders = {
        make_open_order(50, yubi::Side::Sell, 1002, 5, 5, yubi::OrderStatus::CancelPending),
        make_open_order(51, yubi::Side::Buy, 998, 5, 5, yubi::OrderStatus::Active),
    };
    const auto stp = guard.evaluate({
        make_limit(5, yubi::Side::Buy, 1002, 2),
        make_limit(6, yubi::Side::Sell, 998, 2),
        yubi::OrderRequest{7, yubi::kMarketMakerTraderId, yubi::Side::Buy,
                           yubi::OrderType::Market, yubi::TimeInForce::IOC, 0, 2, 100},
    }, ctx);
    CHECK(stp.approved_orders.empty());
    CHECK(stp.rejected_orders.size() == 3);
    CHECK(stp.rejected_orders[0].reason == yubi::RejectReason::SelfTradePrevented);
    CHECK(stp.rejected_orders[1].reason == yubi::RejectReason::SelfTradePrevented);
    CHECK(stp.rejected_orders[2].reason == yubi::RejectReason::SelfTradePrevented);
}

void test_notional_and_stale_market_data() {
    yubi::RiskConfig cfg;
    cfg.max_long_inventory = 100;
    cfg.max_short_inventory = 100;
    cfg.max_order_quantity = 20;
    cfg.max_notional_exposure_fp = 15'000LL * yubi::kMoneyScale;
    cfg.max_market_data_staleness = 10;
    yubi::RiskGuard guard(cfg);

    yubi::RiskContext ctx;
    ctx.current_timestamp = 110;
    ctx.market_data = make_tob(990, 1010, 100);  // staleness == 10 (fresh)

    // Order notional = 16 * 1000 = 16,000 > 15,000 -> MaxNotionalExceeded
    // Order notional = 10 * 1000 = 10,000 <= 15,000 -> approved
    // Second buy of 6 * 1000 = 6,000 -> worst-case 16 * 1000 = 16,000 > 15,000 -> rejected
    const auto not_res = guard.evaluate({
        make_limit(1, yubi::Side::Buy, 1000, 16),
        make_limit(2, yubi::Side::Buy, 1000, 10),
        make_limit(3, yubi::Side::Buy, 999, 6),
    }, ctx);
    CHECK(not_res.approved_orders.size() == 1);
    CHECK(not_res.approved_orders[0].order_id == 2);
    CHECK(not_res.rejected_orders.size() == 2);
    CHECK(not_res.rejected_orders[0].reason == yubi::RejectReason::MaxNotionalExceeded);
    CHECK(not_res.rejected_orders[1].reason == yubi::RejectReason::MaxNotionalExceeded);

    // Stale market data (age = 11 > 10)
    ctx.current_timestamp = 111;
    const auto stale = guard.evaluate({make_limit(4, yubi::Side::Buy, 995, 5)}, ctx);
    CHECK(stale.approved_orders.empty());
    CHECK(stale.rejected_orders.size() == 1);
    CHECK(stale.rejected_orders[0].reason == yubi::RejectReason::StaleMarketData);

    // Empty / crossed market data
    ctx.current_timestamp = 100;
    ctx.market_data = yubi::TopOfBook{};
    ctx.market_data.timestamp = 100;
    CHECK(guard.evaluate({make_limit(5, yubi::Side::Buy, 995, 5)}, ctx)
              .rejected_orders[0]
              .reason == yubi::RejectReason::StaleMarketData);

    ctx.market_data = make_tob(1005, 1005, 100);  // crossed book
    CHECK(guard.evaluate({make_limit(6, yubi::Side::Buy, 995, 5)}, ctx)
              .rejected_orders[0]
              .reason == yubi::RejectReason::StaleMarketData);
}

void test_max_loss_and_kill_switch() {
    yubi::RiskConfig cfg;
    cfg.max_loss_threshold_fp = 500LL * yubi::kMoneyScale;
    yubi::RiskGuard guard(cfg);

    yubi::RiskContext ctx;
    ctx.current_timestamp = 100;
    ctx.market_data = make_tob(998, 1002, 100);
    ctx.current_net_pnl_fp = -499LL * yubi::kMoneyScale;

    // Below loss threshold -> normal quoting allowed
    const auto before_breach = guard.evaluate({make_limit(1, yubi::Side::Buy, 999, 5)}, ctx);
    CHECK(before_breach.approved_orders.size() == 1);
    CHECK(!before_breach.kill_switch_triggered);
    CHECK(!before_breach.cancel_all);
    CHECK(!guard.is_kill_switch_active());

    // Breaches threshold (-500 <= -500) -> kill switch engages and cancels all
    ctx.current_net_pnl_fp = -500LL * yubi::kMoneyScale;
    const auto on_breach = guard.evaluate({make_limit(2, yubi::Side::Buy, 999, 5)}, ctx);
    CHECK(on_breach.approved_orders.empty());
    CHECK(on_breach.cancel_all);
    CHECK(on_breach.kill_switch_triggered);
    CHECK(guard.is_kill_switch_active());
    CHECK(on_breach.rejected_orders.size() == 1);
    CHECK(on_breach.rejected_orders[0].reason == yubi::RejectReason::KillSwitchActive);

    // Remains latched even if P&L later recovers
    ctx.current_net_pnl_fp = 1000LL * yubi::kMoneyScale;
    const auto while_latched = guard.evaluate({make_limit(3, yubi::Side::Sell, 1001, 5)}, ctx);
    CHECK(while_latched.approved_orders.empty());
    CHECK(while_latched.cancel_all);
    CHECK(while_latched.rejected_orders[0].reason == yubi::RejectReason::KillSwitchActive);

    // Controlled reset + manual trigger
    guard.reset_kill_switch();
    CHECK(!guard.is_kill_switch_active());
    guard.trigger_kill_switch("OPERATOR_HALT");
    CHECK(guard.is_kill_switch_active());
    CHECK(guard.kill_switch_reason() == "OPERATOR_HALT");
}

void test_integer_overflow_boundaries() {
    yubi::RiskConfig cfg;
    cfg.max_long_inventory = std::numeric_limits<yubi::Quantity>::max();
    cfg.max_short_inventory = std::numeric_limits<yubi::Quantity>::max();
    cfg.max_order_quantity = std::numeric_limits<yubi::Quantity>::max();
    cfg.max_notional_exposure_fp = std::numeric_limits<yubi::MoneyFp>::max();
    yubi::RiskGuard guard(cfg);

    yubi::RiskContext ctx;
    ctx.current_timestamp = 100;
    ctx.market_data = make_tob(998, 1002, 100);
    ctx.current_inventory = std::numeric_limits<yubi::Quantity>::max() - 5;
    ctx.open_orders = {
        make_open_order(1, yubi::Side::Buy, 995, 10, 10, yubi::OrderStatus::Active),
    };

    // Pending exposure overflow detected cleanly
    const auto exp = guard.compute_exposure(ctx);
    CHECK(exp.overflow_detected);

    const auto ov_inv = guard.evaluate({make_limit(2, yubi::Side::Buy, 995, 1)}, ctx);
    CHECK(ov_inv.approved_orders.empty());
    CHECK(ov_inv.rejected_orders.size() == 1);
    CHECK(ov_inv.rejected_orders[0].reason == yubi::RejectReason::MaxLongInventoryExceeded);

    // Notional overflow detected cleanly without UB
    ctx.current_inventory = 0;
    ctx.open_orders.clear();
    const auto ov_notional = guard.evaluate({
        make_limit(3, yubi::Side::Buy, 1'000'000'000'000LL, 10'000),
    }, ctx);
    CHECK(ov_notional.approved_orders.empty());
    CHECK(ov_notional.rejected_orders.size() == 1);
    CHECK(ov_notional.rejected_orders[0].reason == yubi::RejectReason::MaxNotionalExceeded);
}

}  // namespace

int main() {
    test_normal_quoting_and_invalid_inputs();
    test_inventory_limits_and_no_netting_pending_exposure();
    test_exact_position_boundaries_and_cancel_pending_retention();
    test_cancel_pending_and_partial_fill_exposure();
    test_crossed_quotes_and_self_trade_prevention();
    test_notional_and_stale_market_data();
    test_max_loss_and_kill_switch();
    test_integer_overflow_boundaries();

    if (g_failures == 0) {
        std::cout << "All risk_guard_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
