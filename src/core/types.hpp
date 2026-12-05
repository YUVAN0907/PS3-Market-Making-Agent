#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace yubi {

// -----------------------------------------------------------------------------
// Fundamental Discrete Identifiers & Quantities
// -----------------------------------------------------------------------------

/// Discrete integer price represented in minimum price ticks.
/// Valid executable/quoted prices must be strictly positive (> 0).
using PriceTick = std::int64_t;

/// Discrete integer order/fill quantity.
/// Valid submitted quantities must be strictly positive (> 0).
using Quantity = std::int64_t;

/// Globally unique order identifier (0 is reserved as invalid).
using OrderId = std::uint64_t;

/// Unique participant/agent identifier used for self-trade prevention and
/// isolating the market maker's own resting orders from market signals.
using TraderId = std::uint64_t;

/// Unique monotonic trade identifier (0 is reserved as invalid).
using TradeId = std::uint64_t;

/// Deterministic logical simulation timestamp (monotonically non-decreasing).
using Timestamp = std::int64_t;

/// Deterministic total ordering tie-breaker for events at the same timestamp.
using SequenceNumber = std::uint64_t;

inline constexpr PriceTick kInvalidPriceTick = 0;
inline constexpr Quantity kInvalidQuantity = 0;
inline constexpr OrderId kInvalidOrderId = 0;
inline constexpr TraderId kInvalidTraderId = 0;
inline constexpr TraderId kMarketMakerTraderId = 1;
inline constexpr TradeId kInvalidTradeId = 0;

// -----------------------------------------------------------------------------
// Fixed-Point Accounting Conventions
// -----------------------------------------------------------------------------
//
// All order book prices are exact integer ticks (PriceTick) and quantities are
// exact integers (Quantity).
//
// Accounting values (cash, realized P&L, unrealized P&L, fees, equity) use
// fixed-point signed 64-bit integers (MoneyFp) scaled by kMoneyScale = 10,000
// relative to 1 (PriceTick * Quantity) unit:
//
//   1 tick-notional unit == kMoneyScale (10,000) MoneyFp micro-units.
//
// Why 10,000?
//   1. Fee rates in integer basis points (1 bps = 1 / 10,000) multiply cleanly:
//      fee_fp = price_tick * quantity * fee_bps  (zero rounding error).
//   2. Half-tick midprices from an odd bid+ask spread ((bid + ask) / 2.0) are
//      represented exactly: midprice_fp = (bid + ask) * (kMoneyScale / 2).
//   3. At typical tick values (~10^4) and quantities (~10^2), single-fill
//      MoneyFp is ~10^10, leaving ~9 orders of magnitude below INT64_MAX
//      (9.22e18). Checked arithmetic helpers explicitly guard against overflow.

using MoneyFp = std::int64_t;

inline constexpr MoneyFp kMoneyScale = 10'000;
inline constexpr MoneyFp kBpsDenom = 10'000;
static_assert(kMoneyScale == kBpsDenom, "kMoneyScale must equal basis-point denominator");
static_assert(kMoneyScale % 2 == 0, "kMoneyScale must be even for exact half-tick midprices");

namespace detail {

inline MoneyFp checked_add_i64(MoneyFp a, MoneyFp b) {
    if ((b > 0 && a > std::numeric_limits<MoneyFp>::max() - b) ||
        (b < 0 && a < std::numeric_limits<MoneyFp>::min() - b)) {
        throw std::overflow_error("int64 addition overflow in fixed-point accounting");
    }
    return a + b;
}

inline MoneyFp checked_sub_i64(MoneyFp a, MoneyFp b) {
    if ((b < 0 && a > std::numeric_limits<MoneyFp>::max() + b) ||
        (b > 0 && a < std::numeric_limits<MoneyFp>::min() + b)) {
        throw std::overflow_error("int64 subtraction overflow in fixed-point accounting");
    }
    return a - b;
}

inline MoneyFp checked_mul_i64(MoneyFp a, MoneyFp b) {
    if (a == 0 || b == 0) {
        return 0;
    }
    if ((a == -1 && b == std::numeric_limits<MoneyFp>::min()) ||
        (b == -1 && a == std::numeric_limits<MoneyFp>::min())) {
        throw std::overflow_error("int64 multiplication overflow in fixed-point accounting");
    }
    if (a > 0) {
        if (b > 0 && a > std::numeric_limits<MoneyFp>::max() / b) {
            throw std::overflow_error("int64 multiplication overflow in fixed-point accounting");
        }
        if (b < 0 && b < std::numeric_limits<MoneyFp>::min() / a) {
            throw std::overflow_error("int64 multiplication overflow in fixed-point accounting");
        }
    } else {
        if (b > 0 && a < std::numeric_limits<MoneyFp>::min() / b) {
            throw std::overflow_error("int64 multiplication overflow in fixed-point accounting");
        }
        if (b < 0 && a < std::numeric_limits<MoneyFp>::max() / b) {
            throw std::overflow_error("int64 multiplication overflow in fixed-point accounting");
        }
    }
    return a * b;
}

}  // namespace detail

/// Exact tick-notional converted to fixed-point MoneyFp: price * qty * kMoneyScale.
inline MoneyFp notional_to_money_fp(PriceTick price, Quantity qty) {
    const MoneyFp raw = detail::checked_mul_i64(price, qty);
    return detail::checked_mul_i64(raw, kMoneyScale);
}

/// Exact fee in MoneyFp for integer basis points: price * qty * fee_bps.
/// Positive fee_bps represents a fee paid; negative represents a maker rebate.
inline MoneyFp compute_fee_fp(PriceTick price, Quantity qty, std::int64_t fee_bps) {
    const MoneyFp raw = detail::checked_mul_i64(price, qty);
    return detail::checked_mul_i64(raw, fee_bps);
}

/// Exact fixed-point midprice for two-sided top of book: (bid + ask) * (kMoneyScale / 2).
inline MoneyFp midprice_to_money_fp(PriceTick best_bid, PriceTick best_ask) {
    const MoneyFp sum = detail::checked_add_i64(best_bid, best_ask);
    return detail::checked_mul_i64(sum, kMoneyScale / 2);
}

/// Converts MoneyFp to floating-point tick-notional units for reporting only.
inline double money_fp_to_tick_units(MoneyFp amount_fp) noexcept {
    return static_cast<double>(amount_fp) / static_cast<double>(kMoneyScale);
}

/// Converts MoneyFp to currency units given decimal tick size (e.g. 0.01) for reporting only.
inline double money_fp_to_currency(MoneyFp amount_fp, double tick_size) noexcept {
    return money_fp_to_tick_units(amount_fp) * tick_size;
}

/// Deterministic tick rounding for continuous strategy bid/ask proposals.
inline PriceTick floor_to_tick(double continuous_ticks) {
    if (!std::isfinite(continuous_ticks)) {
        return kInvalidPriceTick;
    }
    const double floored = std::floor(continuous_ticks);
    if (floored < 1.0 || floored > static_cast<double>(std::numeric_limits<PriceTick>::max())) {
        return floored < 1.0 ? PriceTick{1} : std::numeric_limits<PriceTick>::max();
    }
    return static_cast<PriceTick>(floored);
}

inline PriceTick ceil_to_tick(double continuous_ticks) {
    if (!std::isfinite(continuous_ticks)) {
        return kInvalidPriceTick;
    }
    const double ceiled = std::ceil(continuous_ticks);
    if (ceiled < 1.0 || ceiled > static_cast<double>(std::numeric_limits<PriceTick>::max())) {
        return ceiled < 1.0 ? PriceTick{1} : std::numeric_limits<PriceTick>::max();
    }
    return static_cast<PriceTick>(ceiled);
}

// -----------------------------------------------------------------------------
// Core Domain Enumerations
// -----------------------------------------------------------------------------

enum class Side : std::uint8_t {
    Buy = 0,
    Sell = 1,
};

constexpr Side opposite_side(Side side) noexcept {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

inline std::string_view to_string(Side side) noexcept {
    switch (side) {
        case Side::Buy:
            return "BUY";
        case Side::Sell:
            return "SELL";
    }
    return "UNKNOWN";
}

enum class OrderType : std::uint8_t {
    Limit = 0,
    Market = 1,
};

inline std::string_view to_string(OrderType type) noexcept {
    switch (type) {
        case OrderType::Limit:
            return "LIMIT";
        case OrderType::Market:
            return "MARKET";
    }
    return "UNKNOWN";
}

enum class TimeInForce : std::uint8_t {
    GTC = 0,  // Good-Till-Cancelled (rests on book if unfilled)
    IOC = 1,  // Immediate-or-Cancel (unfilled remainder cancelled immediately)
    FOK = 2,  // Fill-or-Kill (must fill completely or reject/cancel with zero fills)
};

inline std::string_view to_string(TimeInForce tif) noexcept {
    switch (tif) {
        case TimeInForce::GTC:
            return "GTC";
        case TimeInForce::IOC:
            return "IOC";
        case TimeInForce::FOK:
            return "FOK";
    }
    return "UNKNOWN";
}

enum class SelfTradePolicy : std::uint8_t {
    CancelNewest = 0,    // Cancel incoming aggressive remainder on self-match
    CancelOldest = 1,    // Cancel resting order from same trader and continue matching
    RejectIncoming = 2,  // Reject incoming order prior to any self-trade
};

inline std::string_view to_string(SelfTradePolicy policy) noexcept {
    switch (policy) {
        case SelfTradePolicy::CancelNewest:
            return "CANCEL_NEWEST";
        case SelfTradePolicy::CancelOldest:
            return "CANCEL_OLDEST";
        case SelfTradePolicy::RejectIncoming:
            return "REJECT_INCOMING";
    }
    return "UNKNOWN";
}

enum class OrderStatus : std::uint8_t {
    Proposed = 0,
    Rejected = 1,
    Submitted = 2,
    Active = 3,
    PartiallyFilled = 4,
    CancelPending = 5,
    Cancelled = 6,
    Filled = 7,
};

inline bool is_terminal_status(OrderStatus status) noexcept {
    return status == OrderStatus::Rejected || status == OrderStatus::Cancelled ||
           status == OrderStatus::Filled;
}

inline std::string_view to_string(OrderStatus status) noexcept {
    switch (status) {
        case OrderStatus::Proposed:
            return "PROPOSED";
        case OrderStatus::Rejected:
            return "REJECTED";
        case OrderStatus::Submitted:
            return "SUBMITTED";
        case OrderStatus::Active:
            return "ACTIVE";
        case OrderStatus::PartiallyFilled:
            return "PARTIALLY_FILLED";
        case OrderStatus::CancelPending:
            return "CANCEL_PENDING";
        case OrderStatus::Cancelled:
            return "CANCELLED";
        case OrderStatus::Filled:
            return "FILLED";
    }
    return "UNKNOWN";
}

enum class MarketRegime : std::uint8_t {
    Normal = 0,
    HighVolatility = 1,
    PriceJump = 2,
    HighToxicity = 3,
    SpoofingHeavy = 4,
    StrongUptrend = 5,
    StrongDowntrend = 6,
    CombinedAdversarial = 7,
};

inline std::string_view to_string(MarketRegime regime) noexcept {
    switch (regime) {
        case MarketRegime::Normal:
            return "normal";
        case MarketRegime::HighVolatility:
            return "high_volatility";
        case MarketRegime::PriceJump:
            return "price_jump";
        case MarketRegime::HighToxicity:
            return "high_toxicity";
        case MarketRegime::SpoofingHeavy:
            return "spoofing_heavy";
        case MarketRegime::StrongUptrend:
            return "strong_uptrend";
        case MarketRegime::StrongDowntrend:
            return "strong_downtrend";
        case MarketRegime::CombinedAdversarial:
            return "combined_adversarial";
    }
    return "unknown";
}

enum class TraderCategory : std::uint8_t {
    MarketMaker = 0,
    Noise = 1,
    Informed = 2,
    Momentum = 3,
    Spoofing = 4,
};

inline std::string_view to_string(TraderCategory category) noexcept {
    switch (category) {
        case TraderCategory::MarketMaker:
            return "MARKET_MAKER";
        case TraderCategory::Noise:
            return "NOISE";
        case TraderCategory::Informed:
            return "INFORMED";
        case TraderCategory::Momentum:
            return "MOMENTUM";
        case TraderCategory::Spoofing:
            return "SPOOFING";
    }
    return "UNKNOWN";
}

enum class StrategyKind : std::uint8_t {
    FixedSpread = 0,
    AvellanedaStoikov = 1,
    EnhancedAdversarial = 2,
};

inline std::string_view to_string(StrategyKind kind) noexcept {
    switch (kind) {
        case StrategyKind::FixedSpread:
            return "fixed_spread";
        case StrategyKind::AvellanedaStoikov:
            return "avellaneda_stoikov";
        case StrategyKind::EnhancedAdversarial:
            return "enhanced_adversarial";
    }
    return "unknown";
}

// -----------------------------------------------------------------------------
// Core Value Structures
// -----------------------------------------------------------------------------

struct OrderRequest {
    OrderId order_id = kInvalidOrderId;
    TraderId trader_id = kInvalidTraderId;
    Side side = Side::Buy;
    OrderType type = OrderType::Limit;
    TimeInForce tif = TimeInForce::GTC;
    PriceTick price = kInvalidPriceTick;
    Quantity quantity = kInvalidQuantity;
    Timestamp timestamp = 0;

    bool has_valid_shape() const noexcept {
        if (order_id == kInvalidOrderId || trader_id == kInvalidTraderId) {
            return false;
        }
        if (quantity <= 0) {
            return false;
        }
        if (type == OrderType::Limit && price <= 0) {
            return false;
        }
        if (type == OrderType::Market && tif == TimeInForce::GTC) {
            return false;
        }
        return true;
    }
};

struct Order {
    OrderId order_id = kInvalidOrderId;
    TraderId trader_id = kInvalidTraderId;
    Side side = Side::Buy;
    OrderType type = OrderType::Limit;
    TimeInForce tif = TimeInForce::GTC;
    PriceTick price = kInvalidPriceTick;
    Quantity initial_quantity = kInvalidQuantity;
    Quantity remaining_quantity = kInvalidQuantity;
    OrderStatus status = OrderStatus::Proposed;
    Timestamp created_at = 0;
    Timestamp updated_at = 0;
};

struct TopOfBook {
    Timestamp timestamp = 0;
    SequenceNumber sequence = 0;
    bool has_bid = false;
    bool has_ask = false;
    PriceTick best_bid = kInvalidPriceTick;
    Quantity best_bid_qty = 0;
    PriceTick best_ask = kInvalidPriceTick;
    Quantity best_ask_qty = 0;

    bool is_two_sided() const noexcept {
        return has_bid && has_ask && best_bid > 0 && best_ask > 0;
    }

    bool is_crossed() const noexcept {
        return is_two_sided() && best_bid >= best_ask;
    }

    PriceTick spread_ticks() const noexcept {
        return is_two_sided() ? (best_ask - best_bid) : 0;
    }

    MoneyFp midprice_fp() const {
        if (!is_two_sided()) {
            return 0;
        }
        return midprice_to_money_fp(best_bid, best_ask);
    }

    double midprice_ticks() const noexcept {
        if (is_two_sided()) {
            return 0.5 * (static_cast<double>(best_bid) + static_cast<double>(best_ask));
        }
        if (has_bid) {
            return static_cast<double>(best_bid);
        }
        if (has_ask) {
            return static_cast<double>(best_ask);
        }
        return 0.0;
    }
};

}  // namespace yubi
