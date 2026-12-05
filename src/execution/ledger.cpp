#include "execution/ledger.hpp"

#include <algorithm>
#include <stdexcept>

namespace yubi {

Ledger::Ledger(TraderId owner_id, AccountingConfig config)
    : owner_id_(owner_id),
      config_(config),
      cash_fp_(config.initial_cash_fp),
      peak_equity_fp_(config.initial_cash_fp) {}

ApplyTradeResult Ledger::apply_trade(const TradeEvent& trade) {
    ApplyTradeResult result;

    if (owner_id_ == kInvalidTraderId) {
        result.reason = LedgerRejectReason::InvalidTraderId;
        return result;
    }
    if (trade.trade_id == kInvalidTradeId) {
        result.reason = LedgerRejectReason::InvalidTradeId;
        return result;
    }
    if (trade.price <= 0) {
        result.reason = LedgerRejectReason::InvalidPrice;
        return result;
    }
    if (trade.quantity <= 0) {
        result.reason = LedgerRejectReason::InvalidQuantity;
        return result;
    }
    if (trade.buyer_id == kInvalidTraderId || trade.seller_id == kInvalidTraderId) {
        result.reason = LedgerRejectReason::InvalidTraderId;
        return result;
    }
    if (trade.buyer_id == trade.seller_id) {
        result.reason = LedgerRejectReason::SelfTradeNotAllowed;
        return result;
    }
    if (trade.buyer_id != owner_id_ && trade.seller_id != owner_id_) {
        result.reason = LedgerRejectReason::NotOwnerTrade;
        return result;
    }
    if (applied_trade_ids_.find(trade.trade_id) != applied_trade_ids_.end()) {
        result.reason = LedgerRejectReason::DuplicateTradeId;
        return result;
    }

    const Side owner_side = (trade.buyer_id == owner_id_) ? Side::Buy : Side::Sell;
    const OrderId owner_order_id =
        (owner_side == Side::Buy) ? trade.buy_order_id : trade.sell_order_id;

    bool was_maker = (trade.aggressor_side != owner_side);
    if (trade.maker_order_id != kInvalidOrderId && trade.taker_order_id != kInvalidOrderId &&
        owner_order_id != kInvalidOrderId) {
        if (owner_order_id == trade.maker_order_id) {
            if (trade.aggressor_side == owner_side) {
                result.reason = LedgerRejectReason::InconsistentTradeSide;
                return result;
            }
            was_maker = true;
        } else if (owner_order_id == trade.taker_order_id) {
            if (trade.aggressor_side != owner_side) {
                result.reason = LedgerRejectReason::InconsistentTradeSide;
                return result;
            }
            was_maker = false;
        } else {
            result.reason = LedgerRejectReason::InconsistentTradeSide;
            return result;
        }
    }

    const std::int64_t fee_bps =
        was_maker ? config_.maker_fee_bps : config_.taker_fee_bps;

    MoneyFp notional_fp = 0;
    MoneyFp fee_fp = 0;
    MoneyFp new_cash_fp = 0;
    Quantity new_inventory = 0;
    MoneyFp new_total_fees_fp = 0;
    MoneyFp realized_delta_fp = 0;
    MoneyFp new_realized_pnl_fp = 0;

    // Pre-compute FIFO realized P&L delta without mutating lot queues so that
    // any arithmetic overflow leaves the ledger completely unmodified.
    auto simulate_fifo_close = [&](const std::deque<PositionLot>& opp_lots,
                                   bool closing_long) -> MoneyFp {
        Quantity rem = trade.quantity;
        MoneyFp acc = 0;
        for (const PositionLot& lot : opp_lots) {
            if (rem == 0) {
                break;
            }
            const Quantity close_qty = std::min(rem, lot.quantity);
            const PriceTick price_diff =
                closing_long ? detail::checked_sub_i64(trade.price, lot.price)
                             : detail::checked_sub_i64(lot.price, trade.price);
            const MoneyFp lot_pnl = notional_to_money_fp(price_diff, close_qty);
            acc = detail::checked_add_i64(acc, lot_pnl);
            rem -= close_qty;
        }
        return acc;
    };

    try {
        notional_fp = notional_to_money_fp(trade.price, trade.quantity);
        fee_fp = compute_fee_fp(trade.price, trade.quantity, fee_bps);
        new_total_fees_fp = detail::checked_add_i64(total_fees_fp_, fee_fp);

        if (owner_side == Side::Buy) {
            const MoneyFp debit = detail::checked_add_i64(notional_fp, fee_fp);
            new_cash_fp = detail::checked_sub_i64(cash_fp_, debit);
            new_inventory = detail::checked_add_i64(inventory_, trade.quantity);
            if (inventory_ < 0) {
                realized_delta_fp = simulate_fifo_close(short_lots_, false);
            }
        } else {
            const MoneyFp credit = detail::checked_sub_i64(notional_fp, fee_fp);
            new_cash_fp = detail::checked_add_i64(cash_fp_, credit);
            new_inventory = detail::checked_sub_i64(inventory_, trade.quantity);
            if (inventory_ > 0) {
                realized_delta_fp = simulate_fifo_close(long_lots_, true);
            }
        }

        new_realized_pnl_fp = detail::checked_add_i64(realized_pnl_fp_, realized_delta_fp);
        (void)detail::checked_sub_i64(new_realized_pnl_fp, new_total_fees_fp);
    } catch (const std::overflow_error&) {
        result.reason = LedgerRejectReason::Overflow;
        return result;
    }

    // Record TradeId first for exception safety before mutating lots/balances.
    applied_trade_ids_.insert(trade.trade_id);

    auto apply_lots = [&](std::deque<PositionLot>& close_lots,
                          std::deque<PositionLot>& open_lots) {
        Quantity rem = trade.quantity;
        while (rem > 0 && !close_lots.empty()) {
            PositionLot& front = close_lots.front();
            const Quantity close_qty = std::min(rem, front.quantity);
            front.quantity -= close_qty;
            rem -= close_qty;
            if (front.quantity == 0) {
                close_lots.pop_front();
            }
        }
        if (rem > 0) {
            open_lots.push_back(PositionLot{rem, trade.price});
        }
    };

    if (owner_side == Side::Buy) {
        apply_lots(short_lots_, long_lots_);
    } else {
        apply_lots(long_lots_, short_lots_);
    }

    cash_fp_ = new_cash_fp;
    inventory_ = new_inventory;
    realized_pnl_fp_ = new_realized_pnl_fp;
    total_fees_fp_ = new_total_fees_fp;
    ++applied_trade_count_;

    result.ok = true;
    result.reason = LedgerRejectReason::None;
    result.owner_side = owner_side;
    result.was_maker = was_maker;
    result.notional_fp = notional_fp;
    result.fee_fp = fee_fp;
    result.realized_pnl_delta_fp = realized_delta_fp;
    return result;
}

bool Ledger::mark_to_market(MoneyFp midprice_fp) noexcept {
    const std::optional<MoneyFp> eq = try_equity_fp(midprice_fp);
    if (!eq.has_value()) {
        return false;
    }
    try {
        if (*eq > peak_equity_fp_) {
            peak_equity_fp_ = *eq;
        }
        const MoneyFp drawdown = detail::checked_sub_i64(peak_equity_fp_, *eq);
        if (drawdown > max_drawdown_fp_) {
            max_drawdown_fp_ = drawdown;
        }
    } catch (const std::overflow_error&) {
        return false;
    }
    last_mark_mid_fp_ = midprice_fp;
    return true;
}

bool Ledger::mark_to_market(const TopOfBook& tob) noexcept {
    if (!tob.is_two_sided()) {
        return false;
    }
    try {
        const MoneyFp mid_fp = tob.midprice_fp();
        return mark_to_market(mid_fp);
    } catch (const std::overflow_error&) {
        return false;
    }
}

std::optional<MoneyFp> Ledger::try_unrealized_pnl_fp(MoneyFp midprice_fp) const noexcept {
    if (midprice_fp <= 0) {
        return std::nullopt;
    }
    try {
        MoneyFp unrealized = 0;
        for (const PositionLot& lot : long_lots_) {
            const MoneyFp entry_fp = detail::checked_mul_i64(lot.price, kMoneyScale);
            const MoneyFp diff_fp = detail::checked_sub_i64(midprice_fp, entry_fp);
            const MoneyFp lot_pnl = detail::checked_mul_i64(diff_fp, lot.quantity);
            unrealized = detail::checked_add_i64(unrealized, lot_pnl);
        }
        for (const PositionLot& lot : short_lots_) {
            const MoneyFp entry_fp = detail::checked_mul_i64(lot.price, kMoneyScale);
            const MoneyFp diff_fp = detail::checked_sub_i64(entry_fp, midprice_fp);
            const MoneyFp lot_pnl = detail::checked_mul_i64(diff_fp, lot.quantity);
            unrealized = detail::checked_add_i64(unrealized, lot_pnl);
        }
        return unrealized;
    } catch (const std::overflow_error&) {
        return std::nullopt;
    }
}

MoneyFp Ledger::unrealized_pnl_fp(MoneyFp midprice_fp) const {
    if (midprice_fp <= 0) {
        throw std::invalid_argument("midprice_fp must be positive");
    }
    const auto val = try_unrealized_pnl_fp(midprice_fp);
    if (!val.has_value()) {
        throw std::overflow_error("unrealized P&L overflow");
    }
    return *val;
}

std::optional<MoneyFp> Ledger::try_equity_fp(MoneyFp midprice_fp) const noexcept {
    if (midprice_fp <= 0) {
        return std::nullopt;
    }
    try {
        const MoneyFp position_val = detail::checked_mul_i64(inventory_, midprice_fp);
        return detail::checked_add_i64(cash_fp_, position_val);
    } catch (const std::overflow_error&) {
        return std::nullopt;
    }
}

MoneyFp Ledger::equity_fp(MoneyFp midprice_fp) const {
    if (midprice_fp <= 0) {
        throw std::invalid_argument("midprice_fp must be positive");
    }
    const auto val = try_equity_fp(midprice_fp);
    if (!val.has_value()) {
        throw std::overflow_error("equity overflow");
    }
    return *val;
}

std::optional<MoneyFp> Ledger::try_net_pnl_fp(MoneyFp midprice_fp) const noexcept {
    const auto eq = try_equity_fp(midprice_fp);
    if (!eq.has_value()) {
        return std::nullopt;
    }
    try {
        return detail::checked_sub_i64(*eq, config_.initial_cash_fp);
    } catch (const std::overflow_error&) {
        return std::nullopt;
    }
}

MoneyFp Ledger::net_pnl_fp(MoneyFp midprice_fp) const {
    if (midprice_fp <= 0) {
        throw std::invalid_argument("midprice_fp must be positive");
    }
    const auto val = try_net_pnl_fp(midprice_fp);
    if (!val.has_value()) {
        throw std::overflow_error("net P&L overflow");
    }
    return *val;
}

bool Ledger::has_applied_trade(TradeId trade_id) const noexcept {
    return applied_trade_ids_.find(trade_id) != applied_trade_ids_.end();
}

bool Ledger::check_invariants(std::optional<MoneyFp> midprice_fp) const noexcept {
    if (!long_lots_.empty() && !short_lots_.empty()) {
        return false;
    }
    if (inventory_ == 0 && (!long_lots_.empty() || !short_lots_.empty())) {
        return false;
    }
    if (inventory_ > 0) {
        if (!short_lots_.empty()) {
            return false;
        }
        Quantity sum = 0;
        for (const PositionLot& lot : long_lots_) {
            if (lot.quantity <= 0 || lot.price <= 0) {
                return false;
            }
            sum += lot.quantity;
        }
        if (sum != inventory_) {
            return false;
        }
    }
    if (inventory_ < 0) {
        if (!long_lots_.empty()) {
            return false;
        }
        Quantity sum = 0;
        for (const PositionLot& lot : short_lots_) {
            if (lot.quantity <= 0 || lot.price <= 0) {
                return false;
            }
            sum += lot.quantity;
        }
        if (sum != -inventory_) {
            return false;
        }
    }

    if (midprice_fp.has_value()) {
        const auto eq = try_equity_fp(*midprice_fp);
        const auto unreal = try_unrealized_pnl_fp(*midprice_fp);
        if (!eq.has_value() || !unreal.has_value()) {
            return false;
        }
        try {
            const MoneyFp lhs = detail::checked_sub_i64(*eq, config_.initial_cash_fp);
            const MoneyFp rhs = detail::checked_sub_i64(
                detail::checked_add_i64(realized_pnl_fp_, *unreal), total_fees_fp_);
            if (lhs != rhs) {
                return false;
            }
        } catch (const std::overflow_error&) {
            return false;
        }
    }
    return true;
}

}  // namespace yubi
