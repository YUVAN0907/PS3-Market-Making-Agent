#pragma once

#include "core/types.hpp"

#include <cstdint>
#include <string_view>
#include <variant>

namespace yubi {

enum class RejectReason : std::uint8_t {
    None = 0,
    InvalidOrderId = 1,
    InvalidTraderId = 2,
    InvalidPrice = 3,
    InvalidQuantity = 4,
    InvalidTimeInForce = 5,
    DuplicateOrderId = 6,
    UnknownOrderId = 7,
    OrderAlreadyTerminal = 8,
    MaxLongInventoryExceeded = 9,
    MaxShortInventoryExceeded = 10,
    MaxOrderSizeExceeded = 11,
    MaxNotionalExceeded = 12,
    CrossedQuote = 13,
    SelfTradePrevented = 14,
    StaleMarketData = 15,
    KillSwitchActive = 16,
    InsufficientLiquidity = 17,
};

inline std::string_view to_string(RejectReason reason) noexcept {
    switch (reason) {
        case RejectReason::None:
            return "NONE";
        case RejectReason::InvalidOrderId:
            return "INVALID_ORDER_ID";
        case RejectReason::InvalidTraderId:
            return "INVALID_TRADER_ID";
        case RejectReason::InvalidPrice:
            return "INVALID_PRICE";
        case RejectReason::InvalidQuantity:
            return "INVALID_QUANTITY";
        case RejectReason::InvalidTimeInForce:
            return "INVALID_TIME_IN_FORCE";
        case RejectReason::DuplicateOrderId:
            return "DUPLICATE_ORDER_ID";
        case RejectReason::UnknownOrderId:
            return "UNKNOWN_ORDER_ID";
        case RejectReason::OrderAlreadyTerminal:
            return "ORDER_ALREADY_TERMINAL";
        case RejectReason::MaxLongInventoryExceeded:
            return "MAX_LONG_INVENTORY_EXCEEDED";
        case RejectReason::MaxShortInventoryExceeded:
            return "MAX_SHORT_INVENTORY_EXCEEDED";
        case RejectReason::MaxOrderSizeExceeded:
            return "MAX_ORDER_SIZE_EXCEEDED";
        case RejectReason::MaxNotionalExceeded:
            return "MAX_NOTIONAL_EXCEEDED";
        case RejectReason::CrossedQuote:
            return "CROSSED_QUOTE";
        case RejectReason::SelfTradePrevented:
            return "SELF_TRADE_PREVENTED";
        case RejectReason::StaleMarketData:
            return "STALE_MARKET_DATA";
        case RejectReason::KillSwitchActive:
            return "KILL_SWITCH_ACTIVE";
        case RejectReason::InsufficientLiquidity:
            return "INSUFFICIENT_LIQUIDITY";
    }
    return "UNKNOWN";
}

// -----------------------------------------------------------------------------
// Event Payloads
// -----------------------------------------------------------------------------

struct OrderSubmittedEvent {
    OrderRequest request{};
};

struct OrderAcceptedEvent {
    OrderId order_id = kInvalidOrderId;
    TraderId trader_id = kInvalidTraderId;
    Side side = Side::Buy;
    PriceTick price = kInvalidPriceTick;
    Quantity remaining_qty = 0;
};

struct OrderRejectedEvent {
    OrderId order_id = kInvalidOrderId;
    TraderId trader_id = kInvalidTraderId;
    RejectReason reason = RejectReason::None;
};

struct CancelRequestedEvent {
    OrderId order_id = kInvalidOrderId;
    TraderId trader_id = kInvalidTraderId;
};

struct CancelAcknowledgedEvent {
    OrderId order_id = kInvalidOrderId;
    TraderId trader_id = kInvalidTraderId;
    Quantity cancelled_qty = 0;
};

struct CancelRejectedEvent {
    OrderId order_id = kInvalidOrderId;
    TraderId trader_id = kInvalidTraderId;
    RejectReason reason = RejectReason::UnknownOrderId;
};

struct TradeEvent {
    TradeId trade_id = kInvalidTradeId;
    OrderId buy_order_id = kInvalidOrderId;
    OrderId sell_order_id = kInvalidOrderId;
    TraderId buyer_id = kInvalidTraderId;
    TraderId seller_id = kInvalidTraderId;
    OrderId maker_order_id = kInvalidOrderId;
    OrderId taker_order_id = kInvalidOrderId;
    Side aggressor_side = Side::Buy;
    PriceTick price = kInvalidPriceTick;
    Quantity quantity = 0;
    Timestamp timestamp = 0;
};

struct BookUpdateEvent {
    TopOfBook top_of_book{};
};

struct TimerTickEvent {
    std::int64_t step_index = 0;
};

enum class EventType : std::uint8_t {
    OrderSubmitted = 0,
    OrderAccepted = 1,
    OrderRejected = 2,
    CancelRequested = 3,
    CancelAcknowledged = 4,
    CancelRejected = 5,
    Trade = 6,
    BookUpdate = 7,
    TimerTick = 8,
};

inline std::string_view to_string(EventType type) noexcept {
    switch (type) {
        case EventType::OrderSubmitted:
            return "ORDER_SUBMITTED";
        case EventType::OrderAccepted:
            return "ORDER_ACCEPTED";
        case EventType::OrderRejected:
            return "ORDER_REJECTED";
        case EventType::CancelRequested:
            return "CANCEL_REQUESTED";
        case EventType::CancelAcknowledged:
            return "CANCEL_ACKNOWLEDGED";
        case EventType::CancelRejected:
            return "CANCEL_REJECTED";
        case EventType::Trade:
            return "TRADE";
        case EventType::BookUpdate:
            return "BOOK_UPDATE";
        case EventType::TimerTick:
            return "TIMER_TICK";
    }
    return "UNKNOWN";
}

using EventPayload = std::variant<
    OrderSubmittedEvent,
    OrderAcceptedEvent,
    OrderRejectedEvent,
    CancelRequestedEvent,
    CancelAcknowledgedEvent,
    CancelRejectedEvent,
    TradeEvent,
    BookUpdateEvent,
    TimerTickEvent>;

struct Event {
    Timestamp timestamp = 0;
    SequenceNumber sequence = 0;
    EventType type = EventType::TimerTick;
    EventPayload payload = TimerTickEvent{};

    /// Strict total ordering for deterministic single-threaded event dispatch.
    bool operator<(const Event& other) const noexcept {
        if (timestamp != other.timestamp) {
            return timestamp < other.timestamp;
        }
        return sequence < other.sequence;
    }
};

}  // namespace yubi
