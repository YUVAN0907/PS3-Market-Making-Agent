#include "execution/ledger.hpp"
#include "order_book/matching_engine.hpp"

#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL [line " << line << "]: " << expr << '\n';
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

yubi::TradeEvent make_trade(yubi::TradeId id,
                            yubi::TraderId buyer,
                            yubi::TraderId seller,
                            yubi::Side aggressor,
                            yubi::PriceTick price,
                            yubi::Quantity qty,
                            yubi::OrderId buy_order = 10,
                            yubi::OrderId sell_order = 20) {
    yubi::TradeEvent t;
    t.trade_id = id;
    t.buyer_id = buyer;
    t.seller_id = seller;
    t.buy_order_id = buy_order;
    t.sell_order_id = sell_order;
    t.aggressor_side = aggressor;
    t.maker_order_id = (aggressor == yubi::Side::Buy) ? sell_order : buy_order;
    t.taker_order_id = (aggressor == yubi::Side::Buy) ? buy_order : sell_order;
    t.price = price;
    t.quantity = qty;
    t.timestamp = static_cast<yubi::Timestamp>(id);
    return t;
}

void test_buy_sell_zero_inventory_and_fifo_lots() {
    yubi::AccountingConfig cfg;
    cfg.initial_cash_fp = 10'000LL * yubi::kMoneyScale;
    cfg.maker_fee_bps = 0;
    cfg.taker_fee_bps = 0;

    yubi::Ledger ledger(1, cfg);
    CHECK(ledger.cash_fp() == 10'000LL * yubi::kMoneyScale);
    CHECK(ledger.inventory() == 0);
    CHECK(ledger.check_invariants(100 * yubi::kMoneyScale));

    // Buy 4@100, then buy 6@105 (both maker buys: seller is aggressor)
    auto r1 = ledger.apply_trade(make_trade(1, 1, 2, yubi::Side::Sell, 100, 4));
    CHECK(r1.ok);
    CHECK(r1.owner_side == yubi::Side::Buy);
    CHECK(r1.was_maker);
    CHECK(r1.realized_pnl_delta_fp == 0);

    auto r2 = ledger.apply_trade(make_trade(2, 1, 3, yubi::Side::Sell, 105, 6));
    CHECK(r2.ok);
    CHECK(ledger.inventory() == 10);
    CHECK(ledger.cash_fp() == (10'000LL - 400 - 630) * yubi::kMoneyScale);
    CHECK(ledger.long_lots().size() == 2);

    // Mark at half-tick midprice 102.5: unrealized = 4*(2.5) + 6*(-2.5) = -5.0 ticks
    const yubi::MoneyFp mid_102_5 = yubi::midprice_to_money_fp(102, 103);
    CHECK(ledger.unrealized_pnl_fp(mid_102_5) == -5LL * yubi::kMoneyScale);
    CHECK(ledger.net_pnl_fp(mid_102_5) == -5LL * yubi::kMoneyScale);
    CHECK(ledger.check_invariants(mid_102_5));

    // Sell 5@110 -> closes 4@100 (+40) and 1@105 (+5) => realized +45
    auto r3 = ledger.apply_trade(make_trade(3, 4, 1, yubi::Side::Buy, 110, 5));
    CHECK(r3.ok);
    CHECK(r3.realized_pnl_delta_fp == 45LL * yubi::kMoneyScale);
    CHECK(ledger.realized_pnl_fp() == 45LL * yubi::kMoneyScale);
    CHECK(ledger.inventory() == 5);
    CHECK(ledger.long_lots().size() == 1);
    CHECK(ledger.long_lots().front().quantity == 5);
    CHECK(ledger.long_lots().front().price == 105);

    // Remaining 5@105 marked at 107 -> unrealized = +10, equity = initial + 45 + 10
    const yubi::MoneyFp mid_107 = 107LL * yubi::kMoneyScale;
    CHECK(ledger.unrealized_pnl_fp(mid_107) == 10LL * yubi::kMoneyScale);
    CHECK(ledger.net_pnl_fp(mid_107) == 55LL * yubi::kMoneyScale);
    CHECK(ledger.check_invariants(mid_107));

    // Close final 5@103 -> realized delta = -10, net realized = +35, inventory = 0
    auto r4 = ledger.apply_trade(make_trade(4, 5, 1, yubi::Side::Buy, 103, 5));
    CHECK(r4.ok);
    CHECK(r4.realized_pnl_delta_fp == -10LL * yubi::kMoneyScale);
    CHECK(ledger.inventory() == 0);
    CHECK(ledger.realized_pnl_fp() == 35LL * yubi::kMoneyScale);
    CHECK(ledger.unrealized_pnl_fp(mid_107) == 0);
    CHECK(ledger.cash_fp() == (10'000LL + 35) * yubi::kMoneyScale);
    CHECK(ledger.check_invariants(mid_107));
}

void test_short_and_zero_crossing_flips() {
    yubi::AccountingConfig cfg;
    cfg.initial_cash_fp = 0;
    cfg.maker_fee_bps = 0;
    cfg.taker_fee_bps = 0;
    yubi::Ledger ledger(1, cfg);

    // Open short -5@200
    CHECK(ledger.apply_trade(make_trade(1, 2, 1, yubi::Side::Buy, 200, 5)).ok);
    CHECK(ledger.inventory() == -5);
    CHECK(ledger.cash_fp() == 1000LL * yubi::kMoneyScale);
    CHECK(ledger.short_lots().size() == 1);

    // Mark at 196 -> short unrealized = +20
    CHECK(ledger.unrealized_pnl_fp(196LL * yubi::kMoneyScale) == 20LL * yubi::kMoneyScale);
    CHECK(ledger.equity_fp(196LL * yubi::kMoneyScale) == 20LL * yubi::kMoneyScale);
    CHECK(ledger.check_invariants(196LL * yubi::kMoneyScale));

    // Buy 8@195 -> closes short -5@200 (+25 realized), opens long +3@195
    auto flip1 = ledger.apply_trade(make_trade(2, 1, 3, yubi::Side::Sell, 195, 8));
    CHECK(flip1.ok);
    CHECK(flip1.realized_pnl_delta_fp == 25LL * yubi::kMoneyScale);
    CHECK(ledger.inventory() == 3);
    CHECK(ledger.short_lots().empty());
    CHECK(ledger.long_lots().size() == 1);
    CHECK(ledger.long_lots().front().quantity == 3);
    CHECK(ledger.long_lots().front().price == 195);
    CHECK(ledger.check_invariants(198LL * yubi::kMoneyScale));

    // Sell 6@199 -> closes long +3@195 (+12 realized), opens short -3@199
    auto flip2 = ledger.apply_trade(make_trade(3, 4, 1, yubi::Side::Buy, 199, 6));
    CHECK(flip2.ok);
    CHECK(flip2.realized_pnl_delta_fp == 12LL * yubi::kMoneyScale);
    CHECK(ledger.inventory() == -3);
    CHECK(ledger.realized_pnl_fp() == 37LL * yubi::kMoneyScale);
    CHECK(ledger.long_lots().empty());
    CHECK(ledger.short_lots().size() == 1);
    CHECK(ledger.check_invariants(201LL * yubi::kMoneyScale));
}

void test_fees_rebates_and_drawdown() {
    yubi::AccountingConfig cfg;
    cfg.initial_cash_fp = 50'000LL * yubi::kMoneyScale;
    cfg.maker_fee_bps = -1;  // 1 bps rebate
    cfg.taker_fee_bps = 2;   // 2 bps fee
    yubi::Ledger ledger(1, cfg);

    // Maker buy 10@10000: notional=100,000 ticks, rebate=-1 bps => fee=-10 ticks (-100,000 fp)
    auto r1 = ledger.apply_trade(make_trade(1, 1, 2, yubi::Side::Sell, 10'000, 10));
    CHECK(r1.ok);
    CHECK(r1.was_maker);
    CHECK(r1.fee_fp == -100'000);
    CHECK(ledger.total_fees_fp() == -100'000);

    // Mark at 10000 -> equity = initial + 10 ticks (rebate)
    CHECK(ledger.mark_to_market(10'000LL * yubi::kMoneyScale));
    CHECK(ledger.peak_equity_fp() == 50'010LL * yubi::kMoneyScale);
    CHECK(ledger.max_drawdown_fp() == 0);

    // Mark at 9980 -> equity drops by 200 ticks -> drawdown = 200 ticks
    CHECK(ledger.mark_to_market(9'980LL * yubi::kMoneyScale));
    CHECK(ledger.max_drawdown_fp() == 200LL * yubi::kMoneyScale);

    // Taker sell 10@10000: notional=100,000 ticks, fee=+2 bps => fee=+20 ticks (+200,000 fp)
    auto r2 = ledger.apply_trade(make_trade(2, 3, 1, yubi::Side::Sell, 10'000, 10));
    CHECK(r2.ok);
    CHECK(!r2.was_maker);
    CHECK(r2.fee_fp == 200'000);
    CHECK(ledger.total_fees_fp() == 100'000);  // net +10 ticks paid
    CHECK(ledger.realized_pnl_fp() == 0);
    CHECK(ledger.net_realized_pnl_fp() == -100'000);
    CHECK(ledger.cash_fp() == 49'990LL * yubi::kMoneyScale);
    CHECK(ledger.check_invariants(10'000LL * yubi::kMoneyScale));

    // TopOfBook mark_to_market
    yubi::TopOfBook one_sided;
    one_sided.has_bid = true;
    one_sided.best_bid = 10'000;
    CHECK(!ledger.mark_to_market(one_sided));

    yubi::TopOfBook two_sided;
    two_sided.has_bid = true;
    two_sided.has_ask = true;
    two_sided.best_bid = 9'999;
    two_sided.best_ask = 10'001;
    CHECK(ledger.mark_to_market(two_sided));
    CHECK(ledger.last_mark_midprice_fp() == 10'000LL * yubi::kMoneyScale);
}

void test_duplicates_invalid_and_overflow() {
    yubi::AccountingConfig cfg;
    cfg.initial_cash_fp = 1'000LL * yubi::kMoneyScale;
    yubi::Ledger ledger(1, cfg);

    const auto t1 = make_trade(100, 1, 2, yubi::Side::Sell, 50, 4);
    CHECK(ledger.apply_trade(t1).ok);
    CHECK(ledger.has_applied_trade(100));

    // Duplicate trade must be rejected with zero state change
    const auto dup = ledger.apply_trade(t1);
    CHECK(!dup.ok);
    CHECK(dup.reason == yubi::LedgerRejectReason::DuplicateTradeId);
    CHECK(ledger.inventory() == 4);
    CHECK(ledger.applied_trade_count() == 1);

    // Invalid fields
    auto bad = t1;
    bad.trade_id = yubi::kInvalidTradeId;
    CHECK(ledger.apply_trade(bad).reason == yubi::LedgerRejectReason::InvalidTradeId);

    bad = make_trade(101, 1, 2, yubi::Side::Sell, 0, 4);
    CHECK(ledger.apply_trade(bad).reason == yubi::LedgerRejectReason::InvalidPrice);

    bad = make_trade(102, 1, 2, yubi::Side::Sell, 50, 0);
    CHECK(ledger.apply_trade(bad).reason == yubi::LedgerRejectReason::InvalidQuantity);

    bad = make_trade(103, 1, 1, yubi::Side::Sell, 50, 4);
    CHECK(ledger.apply_trade(bad).reason == yubi::LedgerRejectReason::SelfTradeNotAllowed);

    bad = make_trade(104, 2, 3, yubi::Side::Sell, 50, 4);
    CHECK(ledger.apply_trade(bad).reason == yubi::LedgerRejectReason::NotOwnerTrade);

    // Inconsistent maker/taker vs aggressor side
    bad = make_trade(105, 1, 2, yubi::Side::Buy, 50, 4, 10, 20);
    bad.maker_order_id = 10;  // contradicts aggressor_side == Buy with buy_order_id == 10
    bad.taker_order_id = 20;
    CHECK(ledger.apply_trade(bad).reason == yubi::LedgerRejectReason::InconsistentTradeSide);

    // Invalid midprice checks
    CHECK(!ledger.mark_to_market(0));
    CHECK(!ledger.mark_to_market(-100));
    CHECK(!ledger.try_equity_fp(0).has_value());
    CHECK(!ledger.try_unrealized_pnl_fp(-1).has_value());
    bool threw = false;
    try {
        (void)ledger.equity_fp(0);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    // Overflow boundaries: huge notional must fail atomically without corrupting ledger
    const yubi::MoneyFp cash_before = ledger.cash_fp();
    const yubi::Quantity inv_before = ledger.inventory();
    auto ov_notional = make_trade(106, 1, 2, yubi::Side::Sell, 1'000'000'000'000LL, 10'000);
    const auto ov_res = ledger.apply_trade(ov_notional);
    CHECK(!ov_res.ok);
    CHECK(ov_res.reason == yubi::LedgerRejectReason::Overflow);
    CHECK(ledger.cash_fp() == cash_before);
    CHECK(ledger.inventory() == inv_before);
    CHECK(!ledger.has_applied_trade(106));
    CHECK(ledger.check_invariants(50LL * yubi::kMoneyScale));
}

void test_matching_engine_partial_fills_integration() {
    yubi::LimitOrderBook book;
    yubi::MatchingEngine engine(book);
    yubi::AccountingConfig cfg;
    cfg.initial_cash_fp = 100'000LL * yubi::kMoneyScale;
    cfg.maker_fee_bps = -1;
    cfg.taker_fee_bps = 2;
    yubi::Ledger mm_ledger(yubi::kMarketMakerTraderId, cfg);

    // Market maker rests bid 10@999 and ask 10@1001
    CHECK(engine.submit_order(yubi::OrderRequest{
        1, yubi::kMarketMakerTraderId, yubi::Side::Buy, yubi::OrderType::Limit,
        yubi::TimeInForce::GTC, 999, 10, 1}).rested);
    CHECK(engine.submit_order(yubi::OrderRequest{
        2, yubi::kMarketMakerTraderId, yubi::Side::Sell, yubi::OrderType::Limit,
        yubi::TimeInForce::GTC, 1001, 10, 2}).rested);

    // Counterparty sells 4 market, then sells 6 market, then buys 10 market
    const auto m1 = engine.submit_order(yubi::OrderRequest{
        3, 2, yubi::Side::Sell, yubi::OrderType::Market, yubi::TimeInForce::IOC, 0, 4, 3});
    const auto m2 = engine.submit_order(yubi::OrderRequest{
        4, 2, yubi::Side::Sell, yubi::OrderType::Market, yubi::TimeInForce::IOC, 0, 6, 4});
    const auto m3 = engine.submit_order(yubi::OrderRequest{
        5, 3, yubi::Side::Buy, yubi::OrderType::Market, yubi::TimeInForce::IOC, 0, 10, 5});

    for (const auto& t : m1.trades) {
        CHECK(mm_ledger.apply_trade(t).ok);
    }
    for (const auto& t : m2.trades) {
        CHECK(mm_ledger.apply_trade(t).ok);
    }
    for (const auto& t : m3.trades) {
        CHECK(mm_ledger.apply_trade(t).ok);
    }

    // Spread captured: 10 * (1001 - 999) = 20 ticks; plus 1 bps maker rebate on both legs!
    CHECK(mm_ledger.inventory() == 0);
    CHECK(mm_ledger.realized_pnl_fp() == 20LL * yubi::kMoneyScale);
    CHECK(mm_ledger.total_fees_fp() < 0);  // Rebate earned
    CHECK(mm_ledger.check_invariants(1000LL * yubi::kMoneyScale));
}

}  // namespace

int main() {
    test_buy_sell_zero_inventory_and_fifo_lots();
    test_short_and_zero_crossing_flips();
    test_fees_rebates_and_drawdown();
    test_duplicates_invalid_and_overflow();
    test_matching_engine_partial_fills_integration();

    if (g_failures == 0) {
        std::cout << "All accounting_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
