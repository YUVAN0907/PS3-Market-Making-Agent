#include "order_book/matching_engine.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <unordered_set>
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

yubi::OrderRequest make_limit(yubi::OrderId id,
                              yubi::TraderId trader,
                              yubi::Side side,
                              yubi::PriceTick price,
                              yubi::Quantity qty,
                              yubi::TimeInForce tif = yubi::TimeInForce::GTC,
                              yubi::Timestamp ts = 1) {
    return yubi::OrderRequest{
        id,
        trader,
        side,
        yubi::OrderType::Limit,
        tif,
        price,
        qty,
        ts,
    };
}

yubi::OrderRequest make_market(yubi::OrderId id,
                               yubi::TraderId trader,
                               yubi::Side side,
                               yubi::Quantity qty,
                               yubi::TimeInForce tif = yubi::TimeInForce::IOC,
                               yubi::Timestamp ts = 1) {
    return yubi::OrderRequest{
        id,
        trader,
        side,
        yubi::OrderType::Market,
        tif,
        0,
        qty,
        ts,
    };
}

void test_price_and_fifo_priority() {
    yubi::LimitOrderBook book;
    yubi::MatchingEngine engine(book);

    // Resting asks: 102 (id=1, qty=5), 101 (id=2, qty=4; id=3, qty=6), 103 (id=4, qty=8)
    CHECK(engine.submit_order(make_limit(1, 10, yubi::Side::Sell, 102, 5, yubi::TimeInForce::GTC, 1)).rested);
    CHECK(engine.submit_order(make_limit(2, 11, yubi::Side::Sell, 101, 4, yubi::TimeInForce::GTC, 2)).rested);
    CHECK(engine.submit_order(make_limit(3, 12, yubi::Side::Sell, 101, 6, yubi::TimeInForce::GTC, 3)).rested);
    CHECK(engine.submit_order(make_limit(4, 13, yubi::Side::Sell, 103, 8, yubi::TimeInForce::GTC, 4)).rested);

    // Aggressive buy limit at 102 for qty 12:
    // Must fill id=2 (4@101), then id=3 (6@101), then partial id=1 (2@102)
    const auto res = engine.submit_order(
        make_limit(5, 20, yubi::Side::Buy, 102, 12, yubi::TimeInForce::GTC, 5));

    CHECK(res.accepted);
    CHECK(res.final_status == yubi::OrderStatus::Filled);
    CHECK(res.filled_quantity == 12);
    CHECK(res.remaining_quantity == 0);
    CHECK(!res.rested);
    CHECK(res.trades.size() == 3);

    CHECK(res.trades[0].trade_id == 1);
    CHECK(res.trades[0].maker_order_id == 2);
    CHECK(res.trades[0].taker_order_id == 5);
    CHECK(res.trades[0].price == 101);
    CHECK(res.trades[0].quantity == 4);
    CHECK(res.trades[0].aggressor_side == yubi::Side::Buy);

    CHECK(res.trades[1].trade_id == 2);
    CHECK(res.trades[1].maker_order_id == 3);
    CHECK(res.trades[1].price == 101);
    CHECK(res.trades[1].quantity == 6);

    CHECK(res.trades[2].trade_id == 3);
    CHECK(res.trades[2].maker_order_id == 1);
    CHECK(res.trades[2].price == 102);
    CHECK(res.trades[2].quantity == 2);

    // id=1 should remain at 102 with remaining=3 and status=PartiallyFilled
    const auto rem1 = book.find_order(1);
    CHECK(rem1.has_value());
    CHECK(rem1->initial_quantity == 5);
    CHECK(rem1->remaining_quantity == 3);
    CHECK(rem1->status == yubi::OrderStatus::PartiallyFilled);
    CHECK(book.best_ask() == 102);
    CHECK(book.best_ask_quantity() == 3);
    CHECK(book.check_invariants());
}

void test_partial_fill_and_resting_remainder() {
    yubi::LimitOrderBook book;
    yubi::MatchingEngine engine(book);

    // Resting bid at 100 for qty=4
    CHECK(engine.submit_order(make_limit(1, 10, yubi::Side::Buy, 100, 4)).rested);

    // Incoming GTC sell at 99 for qty=10 -> fills 4@100, rests 6@99
    const auto res = engine.submit_order(
        make_limit(2, 20, yubi::Side::Sell, 99, 10, yubi::TimeInForce::GTC, 2));

    CHECK(res.accepted);
    CHECK(res.final_status == yubi::OrderStatus::PartiallyFilled);
    CHECK(res.filled_quantity == 4);
    CHECK(res.remaining_quantity == 6);
    CHECK(res.cancelled_quantity == 0);
    CHECK(res.rested);
    CHECK(res.trades.size() == 1);
    CHECK(res.trades[0].price == 100);
    CHECK(res.trades[0].quantity == 4);

    CHECK(!book.best_bid().has_value());
    CHECK(book.best_ask() == 99);
    CHECK(book.best_ask_quantity() == 6);

    const auto rested = book.find_order(2);
    CHECK(rested.has_value());
    CHECK(rested->initial_quantity == 10);
    CHECK(rested->remaining_quantity == 6);
    CHECK(rested->status == yubi::OrderStatus::PartiallyFilled);
    CHECK(book.check_invariants());
}

void test_ioc_fok_and_market_orders() {
    yubi::LimitOrderBook book;
    yubi::MatchingEngine engine(book);

    // Empty book: Market buy gets 0 fills, cancels full remainder, never rests
    const auto mkt_empty = engine.submit_order(make_market(1, 20, yubi::Side::Buy, 5));
    CHECK(mkt_empty.accepted);
    CHECK(mkt_empty.final_status == yubi::OrderStatus::Cancelled);
    CHECK(mkt_empty.filled_quantity == 0);
    CHECK(mkt_empty.cancelled_quantity == 5);
    CHECK(!mkt_empty.rested);
    CHECK(book.empty());

    // Add asks: 100 (qty=3), 102 (qty=4)
    CHECK(engine.submit_order(make_limit(2, 10, yubi::Side::Sell, 100, 3)).rested);
    CHECK(engine.submit_order(make_limit(3, 11, yubi::Side::Sell, 102, 4)).rested);

    // FOK buy at 101 for qty=5 -> only 3 available <= 101 -> atomic reject, book intact
    const auto fok_fail = engine.submit_order(
        make_limit(4, 20, yubi::Side::Buy, 101, 5, yubi::TimeInForce::FOK));
    CHECK(!fok_fail.accepted);
    CHECK(fok_fail.reject_reason == yubi::RejectReason::InsufficientLiquidity);
    CHECK(fok_fail.final_status == yubi::OrderStatus::Rejected);
    CHECK(fok_fail.trades.empty());
    CHECK(book.active_order_count() == 2);

    // IOC buy at 101 for qty=5 -> fills 3@100, cancels 2, does not rest
    const auto ioc_res = engine.submit_order(
        make_limit(5, 20, yubi::Side::Buy, 101, 5, yubi::TimeInForce::IOC));
    CHECK(ioc_res.accepted);
    CHECK(ioc_res.final_status == yubi::OrderStatus::Cancelled);
    CHECK(ioc_res.filled_quantity == 3);
    CHECK(ioc_res.cancelled_quantity == 2);
    CHECK(!ioc_res.rested);
    CHECK(book.best_ask() == 102);
    CHECK(!book.best_bid().has_value());

    // Market buy for qty=10 -> fills remaining 4@102, cancels 6, never rests
    const auto mkt_partial = engine.submit_order(make_market(6, 20, yubi::Side::Buy, 10));
    CHECK(mkt_partial.accepted);
    CHECK(mkt_partial.final_status == yubi::OrderStatus::Cancelled);
    CHECK(mkt_partial.filled_quantity == 4);
    CHECK(mkt_partial.cancelled_quantity == 6);
    CHECK(!mkt_partial.rested);
    CHECK(book.empty());

    // FOK success across multiple levels
    CHECK(engine.submit_order(make_limit(7, 10, yubi::Side::Buy, 99, 3)).rested);
    CHECK(engine.submit_order(make_limit(8, 11, yubi::Side::Buy, 98, 5)).rested);
    const auto fok_ok = engine.submit_order(make_market(9, 20, yubi::Side::Sell, 7, yubi::TimeInForce::FOK));
    CHECK(fok_ok.accepted);
    CHECK(fok_ok.final_status == yubi::OrderStatus::Filled);
    CHECK(fok_ok.filled_quantity == 7);
    CHECK(fok_ok.trades.size() == 2);
    CHECK(book.best_bid() == 98);
    CHECK(book.best_bid_quantity() == 1);
    CHECK(book.check_invariants());
}

void test_self_trade_prevention_policies() {
    // 1. CancelNewest
    {
        yubi::LimitOrderBook book;
        yubi::MatchingEngine engine(book, yubi::SelfTradePolicy::CancelNewest);
        CHECK(engine.submit_order(make_limit(1, 100, yubi::Side::Sell, 100, 4)).rested);
        CHECK(engine.submit_order(make_limit(2, 999, yubi::Side::Sell, 100, 5)).rested);  // self

        // Trader 999 buys 10@100: fills 4 against trader 100, then cancels incoming remaining 6
        const auto res = engine.submit_order(make_limit(3, 999, yubi::Side::Buy, 100, 10));
        CHECK(res.accepted);
        CHECK(res.final_status == yubi::OrderStatus::Cancelled);
        CHECK(res.filled_quantity == 4);
        CHECK(res.cancelled_quantity == 6);
        CHECK(!res.rested);
        CHECK(res.trades.size() == 1);
        CHECK(res.trades[0].seller_id == 100);
        CHECK(book.contains_order(2));
        CHECK(!book.contains_order(3));
        CHECK(book.check_invariants());
    }

    // 2. CancelOldest
    {
        yubi::LimitOrderBook book;
        yubi::MatchingEngine engine(book, yubi::SelfTradePolicy::CancelOldest);
        CHECK(engine.submit_order(make_limit(1, 999, yubi::Side::Sell, 100, 5)).rested);  // self
        CHECK(engine.submit_order(make_limit(2, 100, yubi::Side::Sell, 100, 6)).rested);  // other

        // Trader 999 buys 8@100: cancels own resting order 1, fills 6 against order 2, rests 2
        const auto res = engine.submit_order(make_limit(3, 999, yubi::Side::Buy, 100, 8));
        CHECK(res.accepted);
        CHECK(res.final_status == yubi::OrderStatus::PartiallyFilled);
        CHECK(res.filled_quantity == 6);
        CHECK(res.remaining_quantity == 2);
        CHECK(res.rested);
        CHECK(res.stp_cancellations.size() == 1);
        CHECK(res.stp_cancellations[0].order_id == 1);
        CHECK(res.stp_cancellations[0].cancelled_qty == 5);
        CHECK(!book.contains_order(1));
        CHECK(!book.contains_order(2));
        CHECK(book.best_bid() == 100);
        CHECK(book.best_bid_quantity() == 2);
        CHECK(book.check_invariants());
    }

    // 3. RejectIncoming
    {
        yubi::LimitOrderBook book;
        yubi::MatchingEngine engine(book, yubi::SelfTradePolicy::RejectIncoming);
        CHECK(engine.submit_order(make_limit(1, 100, yubi::Side::Sell, 100, 4)).rested);
        CHECK(engine.submit_order(make_limit(2, 999, yubi::Side::Sell, 100, 5)).rested);  // self

        // Trader 999 buys 6@100 -> would reach self order 2 -> reject atomically with 0 fills!
        const auto rejected = engine.submit_order(make_limit(3, 999, yubi::Side::Buy, 100, 6));
        CHECK(!rejected.accepted);
        CHECK(rejected.reject_reason == yubi::RejectReason::SelfTradePrevented);
        CHECK(rejected.final_status == yubi::OrderStatus::Rejected);
        CHECK(rejected.trades.empty());
        CHECK(book.best_ask_quantity() == 9);  // order 1 untouched!

        // Trader 999 buys 4@100 -> filled completely by order 1 before reaching self order 2 -> allowed!
        const auto allowed = engine.submit_order(make_limit(4, 999, yubi::Side::Buy, 100, 4));
        CHECK(allowed.accepted);
        CHECK(allowed.final_status == yubi::OrderStatus::Filled);
        CHECK(allowed.filled_quantity == 4);
        CHECK(book.best_ask_quantity() == 5);
        CHECK(book.check_invariants());
    }
}

void test_invalid_duplicates_and_overflow() {
    yubi::LimitOrderBook book;
    yubi::MatchingEngine engine(book);

    CHECK(engine.submit_order(make_limit(1, 10, yubi::Side::Buy, 100, 5)).rested);

    CHECK(engine.submit_order(make_limit(0, 10, yubi::Side::Buy, 100, 5)).reject_reason ==
          yubi::RejectReason::InvalidOrderId);
    CHECK(engine.submit_order(make_limit(2, 0, yubi::Side::Buy, 100, 5)).reject_reason ==
          yubi::RejectReason::InvalidTraderId);
    CHECK(engine.submit_order(make_limit(2, 10, yubi::Side::Buy, 0, 5)).reject_reason ==
          yubi::RejectReason::InvalidPrice);
    CHECK(engine.submit_order(make_limit(2, 10, yubi::Side::Buy, 100, 0)).reject_reason ==
          yubi::RejectReason::InvalidQuantity);
    CHECK(engine.submit_order(make_limit(1, 10, yubi::Side::Sell, 105, 5)).reject_reason ==
          yubi::RejectReason::DuplicateOrderId);
    CHECK(engine.submit_order(make_market(2, 10, yubi::Side::Buy, 5, yubi::TimeInForce::GTC))
              .reject_reason == yubi::RejectReason::InvalidTimeInForce);

    // Overflow guard on resting side
    constexpr yubi::Quantity kMaxQty = std::numeric_limits<yubi::Quantity>::max();
    CHECK(engine.submit_order(make_limit(10, 10, yubi::Side::Sell, 200, kMaxQty)).rested);
    const auto ov = engine.submit_order(make_limit(11, 11, yubi::Side::Sell, 200, 1));
    CHECK(!ov.accepted);
    CHECK(ov.reject_reason == yubi::RejectReason::InvalidQuantity);
    CHECK(book.check_invariants());
}

void test_randomized_matching_invariants() {
    const std::vector<yubi::SelfTradePolicy> policies{
        yubi::SelfTradePolicy::CancelNewest,
        yubi::SelfTradePolicy::CancelOldest,
        yubi::SelfTradePolicy::RejectIncoming,
    };

    for (yubi::SelfTradePolicy policy : policies) {
        yubi::LimitOrderBook book;
        yubi::MatchingEngine engine(book, policy);
        std::mt19937_64 rng(9001ULL + static_cast<std::uint64_t>(policy));
        std::vector<yubi::OrderId> active_candidates;
        std::unordered_set<yubi::TradeId> seen_trade_ids;
        yubi::TradeId last_trade_id = 0;
        yubi::OrderId next_id = 1;

        for (int step = 0; step < 1500; ++step) {
            const int action = static_cast<int>(rng() % 10);
            if (action < 2 && !active_candidates.empty()) {
                const std::size_t idx = static_cast<std::size_t>(rng() % active_candidates.size());
                const yubi::OrderId cid = active_candidates[idx];
                (void)engine.cancel_order(cid);
                active_candidates[idx] = active_candidates.back();
                active_candidates.pop_back();
            } else {
                const yubi::TraderId trader = static_cast<yubi::TraderId>(1 + (rng() % 4));
                const yubi::Side side = (rng() % 2 == 0) ? yubi::Side::Buy : yubi::Side::Sell;
                const yubi::Quantity qty = static_cast<yubi::Quantity>(1 + (rng() % 25));
                const int kind_roll = static_cast<int>(rng() % 10);
                yubi::OrderRequest req;
                if (kind_roll < 7) {
                    const yubi::PriceTick px = static_cast<yubi::PriceTick>(995 + (rng() % 12));
                    req = make_limit(next_id++, trader, side, px, qty, yubi::TimeInForce::GTC, step);
                } else if (kind_roll == 7) {
                    const yubi::PriceTick px = static_cast<yubi::PriceTick>(995 + (rng() % 12));
                    req = make_limit(next_id++, trader, side, px, qty, yubi::TimeInForce::IOC, step);
                } else if (kind_roll == 8) {
                    const yubi::PriceTick px = static_cast<yubi::PriceTick>(995 + (rng() % 12));
                    req = make_limit(next_id++, trader, side, px, qty, yubi::TimeInForce::FOK, step);
                } else {
                    req = make_market(next_id++, trader, side, qty, yubi::TimeInForce::IOC, step);
                }

                const auto res = engine.submit_order(req);
                if (res.accepted) {
                    CHECK(res.filled_quantity + res.remaining_quantity + res.cancelled_quantity ==
                          req.quantity);
                    if (res.rested) {
                        active_candidates.push_back(req.order_id);
                    }
                    yubi::Quantity trade_sum = 0;
                    for (const auto& t : res.trades) {
                        CHECK(t.trade_id > last_trade_id);
                        last_trade_id = t.trade_id;
                        CHECK(seen_trade_ids.insert(t.trade_id).second);
                        CHECK(t.price > 0);
                        CHECK(t.quantity > 0);
                        CHECK(t.buyer_id != t.seller_id);
                        CHECK(t.buy_order_id != t.sell_order_id);
                        trade_sum += t.quantity;
                    }
                    CHECK(trade_sum == res.filled_quantity);
                } else {
                    CHECK(res.trades.empty());
                    CHECK(res.filled_quantity == 0);
                }
            }

            CHECK(book.check_invariants());
            const auto tob = book.top_of_book(step, step);
            CHECK(!tob.is_crossed());
        }
    }
}

}  // namespace

int main() {
    test_price_and_fifo_priority();
    test_partial_fill_and_resting_remainder();
    test_ioc_fok_and_market_orders();
    test_self_trade_prevention_policies();
    test_invalid_duplicates_and_overflow();
    test_randomized_matching_invariants();

    if (g_failures == 0) {
        std::cout << "All matching_engine_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
