#include "order_book/matching_engine.hpp"

#include <algorithm>
#include <limits>

namespace yubi {
namespace {

inline bool prices_cross(Side incoming_side,
                         OrderType incoming_type,
                         PriceTick incoming_price,
                         PriceTick resting_price) noexcept {
    if (incoming_type == OrderType::Market) {
        return true;
    }
    if (incoming_side == Side::Buy) {
        return resting_price <= incoming_price;
    }
    return resting_price >= incoming_price;
}

}  // namespace

MatchingEngine::MatchingEngine(LimitOrderBook& book,
                               SelfTradePolicy self_trade_policy) noexcept
    : book_(book), self_trade_policy_(self_trade_policy) {}

template <typename OppBookMap>
Quantity MatchingEngine::inspect_crossing_liquidity(const OppBookMap& opp_book,
                                                    const OrderRequest& request,
                                                    bool& would_self_trade) const noexcept {
    would_self_trade = false;
    Quantity available = 0;

    for (const auto& [level_price, level] : opp_book) {
        if (!prices_cross(request.side, request.type, request.price, level_price)) {
            break;
        }
        for (const Order& resting : level.orders) {
            if (resting.trader_id == request.trader_id) {
                if (self_trade_policy_ == SelfTradePolicy::RejectIncoming) {
                    would_self_trade = true;
                    return available;
                }
                if (self_trade_policy_ == SelfTradePolicy::CancelNewest) {
                    return available;
                }
                // CancelOldest skips resting self-order without counting it toward fill liquidity.
                continue;
            }
            const Quantity needed = request.quantity - available;
            const Quantity take = std::min(needed, resting.remaining_quantity);
            available += take;
            if (available >= request.quantity) {
                return available;
            }
        }
    }
    return available;
}

template <typename OppBookMap>
void MatchingEngine::match_against_book(OppBookMap& opp_book,
                                          const OrderRequest& request,
                                          Quantity& remaining,
                                          bool& stp_cancelled_incoming,
                                          MatchResult& result) {
    stp_cancelled_incoming = false;

    while (remaining > 0 && !opp_book.empty()) {
        auto level_it = opp_book.begin();
        const PriceTick level_price = level_it->first;
        if (!prices_cross(request.side, request.type, request.price, level_price)) {
            break;
        }

        auto& level = level_it->second;
        while (remaining > 0 && !level.orders.empty()) {
            Order& resting = level.orders.front();
            if (resting.trader_id == request.trader_id) {
                if (self_trade_policy_ == SelfTradePolicy::CancelNewest) {
                    stp_cancelled_incoming = true;
                    break;
                }
                if (self_trade_policy_ == SelfTradePolicy::CancelOldest) {
                    result.stp_cancellations.push_back(CancelAcknowledgedEvent{
                        resting.order_id,
                        resting.trader_id,
                        resting.remaining_quantity,
                    });
                    level.total_quantity -= resting.remaining_quantity;
                    book_.order_index_.erase(resting.order_id);
                    level.orders.pop_front();
                    continue;
                }
                // RejectIncoming is handled prior to entering matching.
            }

            const Quantity fill_qty = std::min(remaining, resting.remaining_quantity);

            TradeEvent trade;
            trade.trade_id = next_trade_id_++;
            trade.aggressor_side = request.side;
            trade.maker_order_id = resting.order_id;
            trade.taker_order_id = request.order_id;
            trade.price = level_price;
            trade.quantity = fill_qty;
            trade.timestamp = request.timestamp;

            if (request.side == Side::Buy) {
                trade.buy_order_id = request.order_id;
                trade.buyer_id = request.trader_id;
                trade.sell_order_id = resting.order_id;
                trade.seller_id = resting.trader_id;
            } else {
                trade.buy_order_id = resting.order_id;
                trade.buyer_id = resting.trader_id;
                trade.sell_order_id = request.order_id;
                trade.seller_id = request.trader_id;
            }
            result.trades.push_back(trade);

            remaining -= fill_qty;
            result.filled_quantity += fill_qty;

            resting.remaining_quantity -= fill_qty;
            resting.updated_at = request.timestamp;
            level.total_quantity -= fill_qty;

            if (resting.remaining_quantity == 0) {
                book_.order_index_.erase(resting.order_id);
                level.orders.pop_front();
            } else {
                resting.status = OrderStatus::PartiallyFilled;
            }
        }

        if (level.orders.empty()) {
            opp_book.erase(level_it);
        }
        if (stp_cancelled_incoming) {
            break;
        }
    }
}

MatchResult MatchingEngine::submit_order(const OrderRequest& request) {
    MatchResult result;

    if (request.order_id == kInvalidOrderId) {
        result.reject_reason = RejectReason::InvalidOrderId;
        return result;
    }
    if (request.trader_id == kInvalidTraderId) {
        result.reject_reason = RejectReason::InvalidTraderId;
        return result;
    }
    if (request.quantity <= 0) {
        result.reject_reason = RejectReason::InvalidQuantity;
        return result;
    }
    if (request.type == OrderType::Limit && request.price <= 0) {
        result.reject_reason = RejectReason::InvalidPrice;
        return result;
    }
    if (request.type == OrderType::Market && request.tif == TimeInForce::GTC) {
        result.reject_reason = RejectReason::InvalidTimeInForce;
        return result;
    }
    if (book_.contains_order(request.order_id)) {
        result.reject_reason = RejectReason::DuplicateOrderId;
        return result;
    }

    // Guard resting level total_quantity against signed int64 overflow prior to matching.
    if (request.type == OrderType::Limit && request.tif == TimeInForce::GTC) {
        if (request.side == Side::Buy) {
            const auto lvl = book_.bids_.find(request.price);
            if (lvl != book_.bids_.end() &&
                lvl->second.total_quantity >
                    std::numeric_limits<Quantity>::max() - request.quantity) {
                result.reject_reason = RejectReason::InvalidQuantity;
                return result;
            }
        } else {
            const auto lvl = book_.asks_.find(request.price);
            if (lvl != book_.asks_.end() &&
                lvl->second.total_quantity >
                    std::numeric_limits<Quantity>::max() - request.quantity) {
                result.reject_reason = RejectReason::InvalidQuantity;
                return result;
            }
        }
    }

    // Atomic pre-checks for RejectIncoming STP and FOK liquidity sufficiency.
    const bool need_pre_scan =
        (self_trade_policy_ == SelfTradePolicy::RejectIncoming) ||
        (request.tif == TimeInForce::FOK);
    if (need_pre_scan) {
        bool would_self_trade = false;
        const Quantity available =
            (request.side == Side::Buy)
                ? inspect_crossing_liquidity(book_.asks_, request, would_self_trade)
                : inspect_crossing_liquidity(book_.bids_, request, would_self_trade);

        if (self_trade_policy_ == SelfTradePolicy::RejectIncoming && would_self_trade) {
            result.reject_reason = RejectReason::SelfTradePrevented;
            return result;
        }
        if (request.tif == TimeInForce::FOK && available < request.quantity) {
            result.reject_reason = RejectReason::InsufficientLiquidity;
            return result;
        }
    }

    Quantity remaining = request.quantity;
    bool stp_cancelled_incoming = false;

    if (request.side == Side::Buy) {
        match_against_book(book_.asks_, request, remaining, stp_cancelled_incoming, result);
    } else {
        match_against_book(book_.bids_, request, remaining, stp_cancelled_incoming, result);
    }

    if (remaining == 0) {
        result.accepted = true;
        result.final_status = OrderStatus::Filled;
        result.remaining_quantity = 0;
        return result;
    }

    if (stp_cancelled_incoming) {
        result.accepted = true;
        result.final_status = OrderStatus::Cancelled;
        result.cancelled_quantity = remaining;
        result.remaining_quantity = 0;
        return result;
    }

    if (request.type == OrderType::Limit && request.tif == TimeInForce::GTC) {
        Order rest_order;
        rest_order.order_id = request.order_id;
        rest_order.trader_id = request.trader_id;
        rest_order.side = request.side;
        rest_order.type = OrderType::Limit;
        rest_order.tif = TimeInForce::GTC;
        rest_order.price = request.price;
        rest_order.initial_quantity = request.quantity;
        rest_order.remaining_quantity = remaining;
        rest_order.status =
            (result.filled_quantity > 0) ? OrderStatus::PartiallyFilled : OrderStatus::Active;
        rest_order.created_at = request.timestamp;
        rest_order.updated_at = request.timestamp;

        const AddOrderResult add_res = book_.add_resting_order(rest_order);
        result.accepted = add_res.ok;
        result.reject_reason = add_res.reason;
        result.rested = add_res.ok;
        result.final_status = add_res.ok ? rest_order.status : OrderStatus::Rejected;
        result.remaining_quantity = add_res.ok ? remaining : 0;
        return result;
    }

    // Market and IOC unfilled remainders never rest on the book.
    result.accepted = true;
    result.final_status = OrderStatus::Cancelled;
    result.cancelled_quantity = remaining;
    result.remaining_quantity = 0;
    result.rested = false;
    return result;
}

CancelOrderResult MatchingEngine::cancel_order(OrderId order_id) {
    return book_.cancel_order(order_id);
}

}  // namespace yubi
