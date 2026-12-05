#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"

#include <cstdint>
#include <deque>
#include <optional>
#include <string_view>
#include <unordered_set>

namespace yubi {

enum class LedgerRejectReason : std::uint8_t {
    None = 0,
    InvalidTradeId = 1,
    DuplicateTradeId = 2,
    InvalidPrice = 3,
    InvalidQuantity = 4,
    InvalidTraderId = 5,
    SelfTradeNotAllowed = 6,
    NotOwnerTrade = 7,
    InconsistentTradeSide = 8,
    Overflow = 9,
};

inline std::string_view to_string(LedgerRejectReason reason) noexcept {
    switch (reason) {
        case LedgerRejectReason::None:
            return "NONE";
        case LedgerRejectReason::InvalidTradeId:
            return "INVALID_TRADE_ID";
        case LedgerRejectReason::DuplicateTradeId:
            return "DUPLICATE_TRADE_ID";
        case LedgerRejectReason::InvalidPrice:
            return "INVALID_PRICE";
        case LedgerRejectReason::InvalidQuantity:
            return "INVALID_QUANTITY";
        case LedgerRejectReason::InvalidTraderId:
            return "INVALID_TRADER_ID";
        case LedgerRejectReason::SelfTradeNotAllowed:
            return "SELF_TRADE_NOT_ALLOWED";
        case LedgerRejectReason::NotOwnerTrade:
            return "NOT_OWNER_TRADE";
        case LedgerRejectReason::InconsistentTradeSide:
            return "INCONSISTENT_TRADE_SIDE";
        case LedgerRejectReason::Overflow:
            return "OVERFLOW";
    }
    return "UNKNOWN";
}

struct ApplyTradeResult {
    bool ok = false;
    LedgerRejectReason reason = LedgerRejectReason::None;
    Side owner_side = Side::Buy;
    bool was_maker = false;
    MoneyFp notional_fp = 0;
    MoneyFp fee_fp = 0;
    MoneyFp realized_pnl_delta_fp = 0;
};

struct PositionLot {
    Quantity quantity = 0;
    PriceTick price = kInvalidPriceTick;
};

/// Deterministic fixed-point cash, inventory, fee, and P&L ledger.
///
/// Cost-basis method: **FIFO (First-In, First-Out) lot matching**.
/// - Opening or adding to a position pushes an exact-tick lot `(qty, price)`.
/// - Reducing or closing a position consumes the oldest opposite-side lots in FIFO
///   order; if a fill crosses zero inventory, the excess opens a new lot on the
///   opposite side.
/// - Because lots store exact integer `PriceTick` values, realized P&L is exact
///   in `MoneyFp` with zero division or rounding drift, preserving the identity:
///     equity_fp(mid) - initial_cash_fp
///       == realized_pnl_fp + unrealized_pnl_fp(mid) - total_fees_fp
class Ledger {
public:
    explicit Ledger(TraderId owner_id = kMarketMakerTraderId,
                    AccountingConfig config = {});

    /// Applies an executed TradeEvent belonging to `owner_id_` atomically.
    /// Rejects invalid fields, non-owner trades, duplicate TradeIds, and any
    /// arithmetic overflow without mutating ledger state.
    ApplyTradeResult apply_trade(const TradeEvent& trade);

    /// Updates mark-to-market tracking (peak equity and max drawdown) using an
    /// explicit fixed-point midprice (`> 0`). Returns false if invalid or overflow.
    bool mark_to_market(MoneyFp midprice_fp) noexcept;

    /// Updates mark-to-market tracking from a two-sided TopOfBook snapshot.
    bool mark_to_market(const TopOfBook& tob) noexcept;

    TraderId owner_id() const noexcept { return owner_id_; }
    const AccountingConfig& config() const noexcept { return config_; }

    MoneyFp initial_cash_fp() const noexcept { return config_.initial_cash_fp; }
    MoneyFp cash_fp() const noexcept { return cash_fp_; }
    Quantity inventory() const noexcept { return inventory_; }
    MoneyFp realized_pnl_fp() const noexcept { return realized_pnl_fp_; }
    MoneyFp total_fees_fp() const noexcept { return total_fees_fp_; }
    MoneyFp net_realized_pnl_fp() const noexcept { return realized_pnl_fp_ - total_fees_fp_; }
    std::uint64_t applied_trade_count() const noexcept { return applied_trade_count_; }

    /// Exact unrealized P&L on open FIFO lots at `midprice_fp` (`> 0`).
    std::optional<MoneyFp> try_unrealized_pnl_fp(MoneyFp midprice_fp) const noexcept;
    MoneyFp unrealized_pnl_fp(MoneyFp midprice_fp) const;

    /// Exact mark-to-market equity: `cash_fp + inventory * midprice_fp`.
    std::optional<MoneyFp> try_equity_fp(MoneyFp midprice_fp) const noexcept;
    MoneyFp equity_fp(MoneyFp midprice_fp) const;

    /// Net P&L relative to initial cash: `equity_fp(midprice_fp) - initial_cash_fp`.
    std::optional<MoneyFp> try_net_pnl_fp(MoneyFp midprice_fp) const noexcept;
    MoneyFp net_pnl_fp(MoneyFp midprice_fp) const;

    std::optional<MoneyFp> last_mark_midprice_fp() const noexcept { return last_mark_mid_fp_; }
    MoneyFp peak_equity_fp() const noexcept { return peak_equity_fp_; }
    MoneyFp max_drawdown_fp() const noexcept { return max_drawdown_fp_; }

    bool has_applied_trade(TradeId trade_id) const noexcept;

    const std::deque<PositionLot>& long_lots() const noexcept { return long_lots_; }
    const std::deque<PositionLot>& short_lots() const noexcept { return short_lots_; }

    /// Verifies structural lot-queue invariants and exact P&L reconciliation at `midprice_fp`.
    bool check_invariants(std::optional<MoneyFp> midprice_fp = std::nullopt) const noexcept;

private:
    TraderId owner_id_ = kMarketMakerTraderId;
    AccountingConfig config_{};

    MoneyFp cash_fp_ = 0;
    Quantity inventory_ = 0;
    MoneyFp realized_pnl_fp_ = 0;
    MoneyFp total_fees_fp_ = 0;
    std::uint64_t applied_trade_count_ = 0;

    std::optional<MoneyFp> last_mark_mid_fp_{};
    MoneyFp peak_equity_fp_ = 0;
    MoneyFp max_drawdown_fp_ = 0;

    std::deque<PositionLot> long_lots_;
    std::deque<PositionLot> short_lots_;
    std::unordered_set<TradeId> applied_trade_ids_;
};

}  // namespace yubi
