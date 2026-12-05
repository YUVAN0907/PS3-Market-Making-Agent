#include "order_book/order_book.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <unordered_map>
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
                              yubi::Timestamp ts = 1) {
    return yubi::OrderRequest{
        id,
        trader,
        side,
        yubi::OrderType::Limit,
        yubi::TimeInForce::GTC,
        price,
        qty,
        ts,
    };
}

void test_empty_book() {
    yubi::LimitOrderBook book;
    CHECK(book.empty());
    CHECK(book.active_order_count() == 0);
    CHECK(book.bid_level_count() == 0);
    CHECK(book.ask_level_count() == 0);
    CHECK(book.total_level_count() == 0);
    CHECK(!book.best_bid().has_value());
    CHECK(!book.best_ask().has_value());
    CHECK(book.best_bid_quantity() == 0);
    CHECK(book.best_ask_quantity() == 0);
    CHECK(!book.midprice().has_value());
    CHECK(!book.find_order(1).has_value());
    CHECK(!book.contains_order(1));
    CHECK(book.depth().bids.empty());
    CHECK(book.depth().asks.empty());
    CHECK(book.check_invariants());
}

void test_price_ordering_and_one_sided() {
    yubi::LimitOrderBook book;

    // Insert bids out of price order
    CHECK(book.add_limit_order(make_limit(1, 10, yubi::Side::Buy, 98, 5)).ok);
    CHECK(book.add_limit_order(make_limit(2, 11, yubi::Side::Buy, 100, 7)).ok);
    CHECK(book.add_limit_order(make_limit(3, 12, yubi::Side::Buy, 99, 4)).ok);

    CHECK(!book.empty());
    CHECK(book.best_bid() == 100);
    CHECK(book.best_bid_quantity() == 7);
    CHECK(!book.best_ask().has_value());
    CHECK(!book.midprice().has_value());  // One-sided book has no midprice

    // Insert asks out of price order
    CHECK(book.add_limit_order(make_limit(4, 13, yubi::Side::Sell, 105, 6)).ok);
    CHECK(book.add_limit_order(make_limit(5, 14, yubi::Side::Sell, 102, 3)).ok);
    CHECK(book.add_limit_order(make_limit(6, 15, yubi::Side::Sell, 103, 9)).ok);

    CHECK(book.best_ask() == 102);
    CHECK(book.best_ask_quantity() == 3);
    CHECK(book.midprice().has_value());
    CHECK(std::abs(*book.midprice() - 101.0) < 1e-12);

    const auto tob = book.top_of_book(42, 7);
    CHECK(tob.is_two_sided());
    CHECK(!tob.is_crossed());
    CHECK(tob.best_bid == 100);
    CHECK(tob.best_bid_qty == 7);
    CHECK(tob.best_ask == 102);
    CHECK(tob.best_ask_qty == 3);
    CHECK(tob.spread_ticks() == 2);
    CHECK(tob.timestamp == 42);
    CHECK(tob.sequence == 7);
    CHECK(book.check_invariants());
}

void test_fifo_and_cancellation_positions() {
    yubi::LimitOrderBook book;

    // Add 4 orders at the same bid price level: [10, 20, 30, 40]
    CHECK(book.add_limit_order(make_limit(10, 100, yubi::Side::Buy, 500, 5, 1)).ok);
    CHECK(book.add_limit_order(make_limit(20, 101, yubi::Side::Buy, 500, 8, 2)).ok);
    CHECK(book.add_limit_order(make_limit(30, 102, yubi::Side::Buy, 500, 3, 3)).ok);
    CHECK(book.add_limit_order(make_limit(40, 103, yubi::Side::Buy, 500, 9, 4)).ok);

    auto lvl = book.orders_at_level(yubi::Side::Buy, 500);
    CHECK(lvl.size() == 4);
    CHECK(lvl[0].order_id == 10);
    CHECK(lvl[1].order_id == 20);
    CHECK(lvl[2].order_id == 30);
    CHECK(lvl[3].order_id == 40);
    CHECK(book.best_bid_quantity() == 25);

    // Cancel middle order (20)
    const auto c_mid = book.cancel_order(20);
    CHECK(c_mid.ok);
    CHECK(c_mid.cancelled_order.order_id == 20);
    CHECK(c_mid.cancelled_order.status == yubi::OrderStatus::Cancelled);
    CHECK(!book.contains_order(20));
    lvl = book.orders_at_level(yubi::Side::Buy, 500);
    CHECK(lvl.size() == 3);
    CHECK(lvl[0].order_id == 10);
    CHECK(lvl[1].order_id == 30);
    CHECK(lvl[2].order_id == 40);
    CHECK(book.best_bid_quantity() == 17);
    CHECK(book.check_invariants());

    // Cancel first order (10)
    const auto c_first = book.cancel_order(10);
    CHECK(c_first.ok);
    lvl = book.orders_at_level(yubi::Side::Buy, 500);
    CHECK(lvl.size() == 2);
    CHECK(lvl[0].order_id == 30);
    CHECK(lvl[1].order_id == 40);
    CHECK(book.best_bid_quantity() == 12);
    CHECK(book.check_invariants());

    // Cancel last order (40)
    const auto c_last = book.cancel_order(40);
    CHECK(c_last.ok);
    lvl = book.orders_at_level(yubi::Side::Buy, 500);
    CHECK(lvl.size() == 1);
    CHECK(lvl[0].order_id == 30);
    CHECK(book.best_bid_quantity() == 3);
    CHECK(book.bid_level_count() == 1);
    CHECK(book.check_invariants());

    // Cancel final remaining order (30) -> price level must be removed
    const auto c_final = book.cancel_order(30);
    CHECK(c_final.ok);
    CHECK(book.empty());
    CHECK(book.bid_level_count() == 0);
    CHECK(!book.best_bid().has_value());
    CHECK(book.best_bid_quantity() == 0);
    CHECK(book.check_invariants());

    // Re-cancelling already cancelled order fails cleanly
    const auto c_again = book.cancel_order(30);
    CHECK(!c_again.ok);
    CHECK(c_again.reason == yubi::RejectReason::UnknownOrderId);
    CHECK(book.check_invariants());
}

void test_duplicates_and_invalid_orders() {
    yubi::LimitOrderBook book;

    CHECK(book.add_limit_order(make_limit(1, 10, yubi::Side::Buy, 1000, 10)).ok);

    // Duplicate order ID on same side and opposite side must be rejected
    auto dup_same = book.add_limit_order(make_limit(1, 10, yubi::Side::Buy, 1000, 5));
    CHECK(!dup_same.ok);
    CHECK(dup_same.reason == yubi::RejectReason::DuplicateOrderId);

    auto dup_opp = book.add_limit_order(make_limit(1, 11, yubi::Side::Sell, 1005, 5));
    CHECK(!dup_opp.ok);
    CHECK(dup_opp.reason == yubi::RejectReason::DuplicateOrderId);

    // Invalid fields
    auto bad_id = book.add_limit_order(make_limit(0, 10, yubi::Side::Buy, 1000, 5));
    CHECK(!bad_id.ok);
    CHECK(bad_id.reason == yubi::RejectReason::InvalidOrderId);

    auto bad_trader = book.add_limit_order(make_limit(2, 0, yubi::Side::Buy, 1000, 5));
    CHECK(!bad_trader.ok);
    CHECK(bad_trader.reason == yubi::RejectReason::InvalidTraderId);

    auto zero_price = book.add_limit_order(make_limit(3, 10, yubi::Side::Buy, 0, 5));
    CHECK(!zero_price.ok);
    CHECK(zero_price.reason == yubi::RejectReason::InvalidPrice);

    auto neg_price = book.add_limit_order(make_limit(4, 10, yubi::Side::Sell, -50, 5));
    CHECK(!neg_price.ok);
    CHECK(neg_price.reason == yubi::RejectReason::InvalidPrice);

    auto zero_qty = book.add_limit_order(make_limit(5, 10, yubi::Side::Buy, 1000, 0));
    CHECK(!zero_qty.ok);
    CHECK(zero_qty.reason == yubi::RejectReason::InvalidQuantity);

    auto neg_qty = book.add_limit_order(make_limit(6, 10, yubi::Side::Sell, 1005, -3));
    CHECK(!neg_qty.ok);
    CHECK(neg_qty.reason == yubi::RejectReason::InvalidQuantity);

    yubi::OrderRequest market_req{7, 10, yubi::Side::Buy, yubi::OrderType::Market,
                                  yubi::TimeInForce::IOC, 0, 5, 1};
    auto mkt = book.add_limit_order(market_req);
    CHECK(!mkt.ok);
    CHECK(mkt.reason == yubi::RejectReason::InvalidTimeInForce);

    yubi::OrderRequest ioc_req{8, 10, yubi::Side::Buy, yubi::OrderType::Limit,
                               yubi::TimeInForce::IOC, 1000, 5, 1};
    auto ioc = book.add_limit_order(ioc_req);
    CHECK(!ioc.ok);
    CHECK(ioc.reason == yubi::RejectReason::InvalidTimeInForce);

    // Unknown cancellations must not mutate book
    CHECK(!book.cancel_order(0).ok);
    CHECK(!book.cancel_order(999).ok);

    // Original order remains intact
    CHECK(book.active_order_count() == 1);
    CHECK(book.total_level_count() == 1);
    const auto found = book.find_order(1);
    CHECK(found.has_value());
    CHECK(found->remaining_quantity == 10);
    CHECK(book.check_invariants());
}

void test_depth_snapshots_and_clear() {
    yubi::LimitOrderBook book;

    CHECK(book.add_limit_order(make_limit(1, 10, yubi::Side::Buy, 98, 2)).ok);
    CHECK(book.add_limit_order(make_limit(2, 10, yubi::Side::Buy, 99, 3)).ok);
    CHECK(book.add_limit_order(make_limit(3, 11, yubi::Side::Buy, 99, 4)).ok);
    CHECK(book.add_limit_order(make_limit(4, 10, yubi::Side::Buy, 100, 5)).ok);

    CHECK(book.add_limit_order(make_limit(5, 12, yubi::Side::Sell, 101, 6)).ok);
    CHECK(book.add_limit_order(make_limit(6, 13, yubi::Side::Sell, 102, 7)).ok);
    CHECK(book.add_limit_order(make_limit(7, 14, yubi::Side::Sell, 102, 8)).ok);
    CHECK(book.add_limit_order(make_limit(8, 15, yubi::Side::Sell, 105, 9)).ok);

    CHECK(book.active_order_count() == 8);
    CHECK(book.bid_level_count() == 3);
    CHECK(book.ask_level_count() == 3);
    CHECK(book.total_level_count() == 6);

    const auto full = book.depth();
    CHECK(full.bids.size() == 3);
    CHECK(full.bids[0].price == 100 && full.bids[0].total_quantity == 5 && full.bids[0].order_count == 1);
    CHECK(full.bids[1].price == 99 && full.bids[1].total_quantity == 7 && full.bids[1].order_count == 2);
    CHECK(full.bids[2].price == 98 && full.bids[2].total_quantity == 2 && full.bids[2].order_count == 1);

    CHECK(full.asks.size() == 3);
    CHECK(full.asks[0].price == 101 && full.asks[0].total_quantity == 6 && full.asks[0].order_count == 1);
    CHECK(full.asks[1].price == 102 && full.asks[1].total_quantity == 15 && full.asks[1].order_count == 2);
    CHECK(full.asks[2].price == 105 && full.asks[2].total_quantity == 9 && full.asks[2].order_count == 1);

    const auto top2 = book.depth(2);
    CHECK(top2.bids.size() == 2);
    CHECK(top2.asks.size() == 2);
    CHECK(top2.bids[0].price == 100);
    CHECK(top2.bids[1].price == 99);
    CHECK(top2.asks[0].price == 101);
    CHECK(top2.asks[1].price == 102);

    const auto zero_depth = book.depth(0);
    CHECK(zero_depth.bids.empty());
    CHECK(zero_depth.asks.empty());

    book.clear();
    CHECK(book.empty());
    CHECK(book.active_order_count() == 0);
    CHECK(book.total_level_count() == 0);
    CHECK(!book.contains_order(1));
    CHECK(book.check_invariants());
}

void test_large_quantities_and_boundaries() {
    yubi::LimitOrderBook book;
    constexpr yubi::Quantity kMaxQty = std::numeric_limits<yubi::Quantity>::max();
    constexpr yubi::PriceTick kMaxTick = std::numeric_limits<yubi::PriceTick>::max();

    CHECK(book.add_limit_order(make_limit(1, 10, yubi::Side::Buy, 1, kMaxQty)).ok);
    CHECK(book.best_bid_quantity() == kMaxQty);
    CHECK(book.check_invariants());

    // Adding another order at the same price would overflow level total_quantity -> reject safely
    const auto overflow_res = book.add_limit_order(make_limit(2, 11, yubi::Side::Buy, 1, 1));
    CHECK(!overflow_res.ok);
    CHECK(overflow_res.reason == yubi::RejectReason::InvalidQuantity);
    CHECK(book.active_order_count() == 1);
    CHECK(book.best_bid_quantity() == kMaxQty);
    CHECK(book.check_invariants());

    // Large price tick on ask side works cleanly without floating-point comparisons
    CHECK(book.add_limit_order(make_limit(3, 12, yubi::Side::Sell, kMaxTick, 10)).ok);
    CHECK(book.add_limit_order(make_limit(4, 13, yubi::Side::Sell, kMaxTick - 1, 10)).ok);
    CHECK(book.best_ask() == kMaxTick - 1);
    CHECK(book.check_invariants());
}

void test_randomized_index_consistency() {
    yubi::LimitOrderBook book;
    std::mt19937_64 rng(20261204ULL);
    std::unordered_map<yubi::OrderId, yubi::OrderRequest> expected_active;
    std::vector<yubi::OrderId> active_ids;

    yubi::OrderId next_id = 1;
    for (int step = 0; step < 2000; ++step) {
        const bool do_add = active_ids.empty() || (rng() % 100 < 60);
        if (do_add) {
            const yubi::Side side = (rng() % 2 == 0) ? yubi::Side::Buy : yubi::Side::Sell;
            const yubi::PriceTick price =
                (side == yubi::Side::Buy)
                    ? static_cast<yubi::PriceTick>(9990 + (rng() % 10))
                    : static_cast<yubi::PriceTick>(10001 + (rng() % 10));
            const yubi::Quantity qty = static_cast<yubi::Quantity>(1 + (rng() % 50));
            const auto req = make_limit(next_id++, static_cast<yubi::TraderId>(1 + (rng() % 5)),
                                        side, price, qty, step);
            const auto res = book.add_limit_order(req);
            CHECK(res.ok);
            expected_active.emplace(req.order_id, req);
            active_ids.push_back(req.order_id);
        } else {
            const std::size_t idx = static_cast<std::size_t>(rng() % active_ids.size());
            const yubi::OrderId id = active_ids[idx];
            const auto res = book.cancel_order(id);
            CHECK(res.ok);
            CHECK(res.cancelled_order.order_id == id);
            expected_active.erase(id);
            active_ids[idx] = active_ids.back();
            active_ids.pop_back();
        }

        CHECK(book.active_order_count() == expected_active.size());
        CHECK(book.check_invariants());
    }

    for (const auto& [id, req] : expected_active) {
        const auto found = book.find_order(id);
        CHECK(found.has_value());
        if (found.has_value()) {
            CHECK(found->price == req.price);
            CHECK(found->remaining_quantity == req.quantity);
            CHECK(found->side == req.side);
        }
    }
}

}  // namespace

int main() {
    test_empty_book();
    test_price_ordering_and_one_sided();
    test_fifo_and_cancellation_positions();
    test_duplicates_and_invalid_orders();
    test_depth_snapshots_and_clear();
    test_large_quantities_and_boundaries();
    test_randomized_index_consistency();

    if (g_failures == 0) {
        std::cout << "All order_book_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
