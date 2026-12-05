#pragma once

#include "core/event.hpp"
#include "core/types.hpp"

#include <cstddef>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

namespace yubi {

struct DepthLevel {
    PriceTick price = kInvalidPriceTick;
    Quantity total_quantity = 0;
    std::size_t order_count = 0;
};

struct BookDepth {
    std::vector<DepthLevel> bids;
    std::vector<DepthLevel> asks;
};

struct AddOrderResult {
    bool ok = false;
    RejectReason reason = RejectReason::None;
    Order order{};
};

struct CancelOrderResult {
    bool ok = false;
    RejectReason reason = RejectReason::None;
    Order cancelled_order{};
};

/// Deterministic price-time (FIFO) Limit Order Book using integer tick prices.
///
/// Complexity summary (P = price levels on side, K = orders at touched level):
/// - add_limit_order: O(log P) map lookup/insertion + O(1) amortized deque push_back + O(1) avg hash insert.
/// - cancel_order:    O(1) avg hash lookup + O(log P) map lookup + O(K) deque scan/erase.
/// - best_bid/ask:    O(1) via map begin().
/// - find_order:      O(1) avg hash lookup + O(log P) map lookup + O(K) deque scan.
class LimitOrderBook {
public:
    LimitOrderBook() = default;

    /// Adds a valid GTC resting limit order to the book.
    /// Rejects invalid order IDs, trader IDs, prices, quantities, non-Limit/non-GTC
    /// requests, duplicate order IDs, or level quantity overflows without mutating state.
    AddOrderResult add_limit_order(const OrderRequest& request);

    /// Cancels an active resting order by ID, removing it from its price level
    /// and erasing the price level if it becomes empty.
    CancelOrderResult cancel_order(OrderId order_id);

    /// Returns best bid/ask prices, or std::nullopt when the side is empty.
    std::optional<PriceTick> best_bid() const noexcept;
    std::optional<PriceTick> best_ask() const noexcept;

    /// Returns total resting quantity at the best bid/ask level (0 if empty).
    Quantity best_bid_quantity() const noexcept;
    Quantity best_ask_quantity() const noexcept;

    /// Returns continuous tick midprice when both sides are present, else std::nullopt.
    std::optional<double> midprice() const noexcept;

    /// Builds a TopOfBook snapshot from the current book state.
    TopOfBook top_of_book(Timestamp timestamp = 0,
                          SequenceNumber sequence = 0) const noexcept;

    /// Returns aggregated price-level depth ordered from best to worst price.
    std::vector<DepthLevel> bid_depth(
        std::size_t max_levels = std::numeric_limits<std::size_t>::max()) const;
    std::vector<DepthLevel> ask_depth(
        std::size_t max_levels = std::numeric_limits<std::size_t>::max()) const;
    BookDepth depth(
        std::size_t max_levels = std::numeric_limits<std::size_t>::max()) const;

    /// Looks up a copy of an active resting order by ID.
    std::optional<Order> find_order(OrderId order_id) const;
    bool contains_order(OrderId order_id) const noexcept;

    /// Returns a FIFO-ordered copy of all active orders at the given side and price level.
    std::vector<Order> orders_at_level(Side side, PriceTick price) const;

    /// Counts of active orders and non-empty price levels.
    std::size_t active_order_count() const noexcept;
    std::size_t bid_level_count() const noexcept;
    std::size_t ask_level_count() const noexcept;
    std::size_t total_level_count() const noexcept;
    bool empty() const noexcept;

    /// Clears all price levels and the order-ID index.
    void clear() noexcept;

    /// Verifies structural invariants between price levels and the order-ID index.
    bool check_invariants() const noexcept;

private:
    friend class MatchingEngine;

    struct PriceLevel {
        Quantity total_quantity = 0;
        std::deque<Order> orders;
    };

    struct OrderLocation {
        Side side = Side::Buy;
        PriceTick price = kInvalidPriceTick;
    };

    using BidBook = std::map<PriceTick, PriceLevel, std::greater<PriceTick>>;
    using AskBook = std::map<PriceTick, PriceLevel, std::less<PriceTick>>;

    template <typename BookMap>
    static std::vector<DepthLevel> extract_depth(const BookMap& book,
                                                 std::size_t max_levels);

    template <typename BookMap>
    static const Order* find_in_book(const BookMap& book,
                                     PriceTick price,
                                     OrderId order_id) noexcept;

    template <typename BookMap>
    static bool cancel_in_book(BookMap& book,
                               PriceTick price,
                               OrderId order_id,
                               Order& out_cancelled);

    AddOrderResult add_resting_order(const Order& order);

    BidBook bids_;
    AskBook asks_;
    std::unordered_map<OrderId, OrderLocation> order_index_;
};

}  // namespace yubi
