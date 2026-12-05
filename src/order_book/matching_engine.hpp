#pragma once

#include "core/event.hpp"
#include "core/types.hpp"
#include "order_book/order_book.hpp"

#include <cstdint>
#include <vector>

namespace yubi {

struct MatchResult {
    bool accepted = false;
    RejectReason reject_reason = RejectReason::None;
    OrderStatus final_status = OrderStatus::Rejected;
    Quantity filled_quantity = 0;
    Quantity remaining_quantity = 0;
    Quantity cancelled_quantity = 0;
    bool rested = false;
    std::vector<TradeEvent> trades;
    std::vector<CancelAcknowledgedEvent> stp_cancellations;
};

/// Deterministic price-time (FIFO) matching engine operating on a LimitOrderBook.
///
/// Complexity summary (P = crossed price levels, M = resting orders consumed):
/// - Matching walks crossed levels from best to worst in O(P + M) plus O(log P_rest)
///   if an unfilled GTC limit remainder rests on the opposite book.
/// - Execution price is always the resting (maker) order's integer tick price.
class MatchingEngine {
public:
    explicit MatchingEngine(
        LimitOrderBook& book,
        SelfTradePolicy self_trade_policy = SelfTradePolicy::CancelNewest) noexcept;

    /// Validates, matches, and (for unfilled GTC limit remainders) rests an incoming order.
    MatchResult submit_order(const OrderRequest& request);

    /// Cancels an active resting order on the underlying book.
    CancelOrderResult cancel_order(OrderId order_id);

    const LimitOrderBook& book() const noexcept { return book_; }
    LimitOrderBook& book() noexcept { return book_; }

    SelfTradePolicy self_trade_policy() const noexcept { return self_trade_policy_; }
    void set_self_trade_policy(SelfTradePolicy policy) noexcept { self_trade_policy_ = policy; }

    TradeId next_trade_id() const noexcept { return next_trade_id_; }
    std::uint64_t total_trades() const noexcept { return next_trade_id_ - 1; }

private:
    template <typename OppBookMap>
    Quantity inspect_crossing_liquidity(const OppBookMap& opp_book,
                                        const OrderRequest& request,
                                        bool& would_self_trade) const noexcept;

    template <typename OppBookMap>
    void match_against_book(OppBookMap& opp_book,
                            const OrderRequest& request,
                            Quantity& remaining,
                            bool& stp_cancelled_incoming,
                            MatchResult& result);

    LimitOrderBook& book_;
    SelfTradePolicy self_trade_policy_;
    TradeId next_trade_id_ = 1;
};

}  // namespace yubi
