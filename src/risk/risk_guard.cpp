#include "risk/risk_guard.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <stdexcept>

namespace yubi {
namespace {

bool is_open_exposure_status(OrderStatus status) noexcept {
    return status == OrderStatus::Submitted || status == OrderStatus::Active ||
           status == OrderStatus::PartiallyFilled || status == OrderStatus::CancelPending;
}

bool is_market_data_valid_and_fresh(const RiskContext& context,
                                    Timestamp max_staleness) noexcept {
    if (context.current_timestamp < context.market_data.timestamp) {
        return false;
    }
    if (context.current_timestamp - context.market_data.timestamp > max_staleness) {
        return false;
    }
    const TopOfBook& tob = context.market_data;
    if (!tob.has_bid && !tob.has_ask) {
        return false;
    }
    if (tob.has_bid && tob.best_bid <= 0) {
        return false;
    }
    if (tob.has_ask && tob.best_ask <= 0) {
        return false;
    }
    if (tob.is_crossed()) {
        return false;
    }
    return true;
}

std::optional<MoneyFp> reference_mid_fp(const TopOfBook& tob) noexcept {
    try {
        if (tob.is_two_sided()) {
            return tob.midprice_fp();
        }
        if (tob.has_bid && tob.best_bid > 0) {
            return detail::checked_mul_i64(tob.best_bid, kMoneyScale);
        }
        if (tob.has_ask && tob.best_ask > 0) {
            return detail::checked_mul_i64(tob.best_ask, kMoneyScale);
        }
        return std::nullopt;
    } catch (const std::overflow_error&) {
        return std::nullopt;
    }
}

std::optional<MoneyFp> reference_order_price_fp(const OrderRequest& req,
                                                const TopOfBook& tob) noexcept {
    try {
        if (req.type == OrderType::Limit) {
            return detail::checked_mul_i64(req.price, kMoneyScale);
        }
        if (req.side == Side::Buy && tob.has_ask && tob.best_ask > 0) {
            return detail::checked_mul_i64(tob.best_ask, kMoneyScale);
        }
        if (req.side == Side::Sell && tob.has_bid && tob.best_bid > 0) {
            return detail::checked_mul_i64(tob.best_bid, kMoneyScale);
        }
        return reference_mid_fp(tob);
    } catch (const std::overflow_error&) {
        return std::nullopt;
    }
}

bool loss_threshold_breached(MoneyFp net_pnl_fp, MoneyFp max_loss_threshold_fp) noexcept {
    if (max_loss_threshold_fp <= 0) {
        return true;
    }
    if (net_pnl_fp >= 0) {
        return false;
    }
    if (net_pnl_fp == std::numeric_limits<MoneyFp>::min()) {
        return true;
    }
    return (-net_pnl_fp) >= max_loss_threshold_fp;
}

}  // namespace

RiskGuard::RiskGuard(RiskConfig config, TraderId protected_trader_id)
    : config_(config), protected_trader_id_(protected_trader_id) {}

ExposureSnapshot RiskGuard::compute_exposure(const RiskContext& context) const noexcept {
    ExposureSnapshot snap;
    snap.current_inventory = context.current_inventory;

    Quantity pending_buy = 0;
    Quantity pending_sell = 0;

    try {
        for (const Order& order : context.open_orders) {
            if (order.trader_id != protected_trader_id_) {
                continue;
            }
            if (!is_open_exposure_status(order.status) || order.remaining_quantity <= 0) {
                continue;
            }
            if (order.side == Side::Buy) {
                pending_buy = detail::checked_add_i64(pending_buy, order.remaining_quantity);
            } else {
                pending_sell = detail::checked_add_i64(pending_sell, order.remaining_quantity);
            }
        }

        snap.pending_buy_qty = pending_buy;
        snap.pending_sell_qty = pending_sell;
        snap.max_possible_inventory =
            detail::checked_add_i64(context.current_inventory, pending_buy);
        snap.min_possible_inventory =
            detail::checked_sub_i64(context.current_inventory, pending_sell);

        const auto mid_fp = reference_mid_fp(context.market_data);
        if (mid_fp.has_value()) {
            const Quantity worst_long = std::max<Quantity>(0, snap.max_possible_inventory);
            Quantity worst_short = 0;
            if (snap.min_possible_inventory < 0) {
                if (snap.min_possible_inventory == std::numeric_limits<Quantity>::min()) {
                    snap.overflow_detected = true;
                    return snap;
                }
                worst_short = -snap.min_possible_inventory;
            }
            const MoneyFp long_notional = detail::checked_mul_i64(worst_long, *mid_fp);
            const MoneyFp short_notional = detail::checked_mul_i64(worst_short, *mid_fp);
            snap.worst_case_notional_fp = std::max(long_notional, short_notional);
        }
    } catch (const std::overflow_error&) {
        snap.overflow_detected = true;
    }

    return snap;
}

void RiskGuard::trigger_kill_switch(std::string reason) {
    kill_switch_active_ = true;
    if (reason.empty()) {
        kill_switch_reason_ = "MANUAL_KILL_SWITCH";
    } else {
        kill_switch_reason_ = std::move(reason);
    }
}

void RiskGuard::reset_kill_switch() noexcept {
    kill_switch_active_ = false;
    kill_switch_reason_.clear();
}

RiskDecision RiskGuard::evaluate_quote_pair(const OrderRequest& bid,
                                            const OrderRequest& ask,
                                            const RiskContext& context) {
    if (bid.side == Side::Buy && ask.side == Side::Sell &&
        bid.type == OrderType::Limit && ask.type == OrderType::Limit &&
        bid.price > 0 && ask.price > 0 && bid.price >= ask.price) {
        RiskDecision decision;
        decision.exposure = compute_exposure(context);
        if (loss_threshold_breached(context.current_net_pnl_fp,
                                    config_.max_loss_threshold_fp)) {
            trigger_kill_switch("MAX_LOSS_THRESHOLD_BREACHED");
        }
        if (kill_switch_active_) {
            decision.cancel_all = true;
            decision.kill_switch_triggered = true;
            decision.summary_reason = kill_switch_reason_;
            decision.rejected_orders.push_back({bid, RejectReason::KillSwitchActive});
            decision.rejected_orders.push_back({ask, RejectReason::KillSwitchActive});
            return decision;
        }
        decision.summary_reason = "CROSSED_QUOTE_PAIR";
        decision.rejected_orders.push_back({bid, RejectReason::CrossedQuote});
        decision.rejected_orders.push_back({ask, RejectReason::CrossedQuote});
        return decision;
    }
    return evaluate({bid, ask}, context);
}

RiskDecision RiskGuard::evaluate(const std::vector<OrderRequest>& proposals,
                                 const RiskContext& context) {
    RiskDecision decision;
    decision.exposure = compute_exposure(context);

    if (!kill_switch_active_ &&
        loss_threshold_breached(context.current_net_pnl_fp, config_.max_loss_threshold_fp)) {
        trigger_kill_switch("MAX_LOSS_THRESHOLD_BREACHED");
    }

    if (kill_switch_active_) {
        decision.cancel_all = true;
        decision.kill_switch_triggered = true;
        decision.summary_reason = kill_switch_reason_;
        for (const OrderRequest& req : proposals) {
            decision.rejected_orders.push_back({req, RejectReason::KillSwitchActive});
        }
        return decision;
    }

    const bool md_ok =
        is_market_data_valid_and_fresh(context, config_.max_market_data_staleness);
    const std::optional<MoneyFp> mid_fp = reference_mid_fp(context.market_data);

    std::optional<PriceTick> max_open_buy_price;
    std::optional<PriceTick> min_open_sell_price;
    for (const Order& order : context.open_orders) {
        if (order.trader_id != protected_trader_id_) {
            continue;
        }
        if (!is_open_exposure_status(order.status) || order.remaining_quantity <= 0 ||
            order.price <= 0) {
            continue;
        }
        if (order.side == Side::Buy) {
            if (!max_open_buy_price.has_value() || order.price > *max_open_buy_price) {
                max_open_buy_price = order.price;
            }
        } else {
            if (!min_open_sell_price.has_value() || order.price < *min_open_sell_price) {
                min_open_sell_price = order.price;
            }
        }
    }

    Quantity running_max_inv = decision.exposure.max_possible_inventory;
    Quantity running_min_inv = decision.exposure.min_possible_inventory;
    std::optional<PriceTick> max_batch_buy_price;
    std::optional<PriceTick> min_batch_sell_price;

    for (const OrderRequest& req : proposals) {
        auto reject = [&](RejectReason reason) {
            decision.rejected_orders.push_back({req, reason});
        };

        // 1. Basic structural & identity validation
        if (req.order_id == kInvalidOrderId) {
            reject(RejectReason::InvalidOrderId);
            continue;
        }
        if (req.trader_id == kInvalidTraderId || req.trader_id != protected_trader_id_) {
            reject(RejectReason::InvalidTraderId);
            continue;
        }
        if (req.quantity <= 0) {
            reject(RejectReason::InvalidQuantity);
            continue;
        }
        if (req.type == OrderType::Limit && req.price <= 0) {
            reject(RejectReason::InvalidPrice);
            continue;
        }
        if (req.type == OrderType::Market && req.tif == TimeInForce::GTC) {
            reject(RejectReason::InvalidTimeInForce);
            continue;
        }

        // 2. Market data freshness & validity
        if (!md_ok || !mid_fp.has_value()) {
            reject(RejectReason::StaleMarketData);
            continue;
        }

        // 3. Per-order quantity cap
        if (req.quantity > config_.max_order_quantity) {
            reject(RejectReason::MaxOrderSizeExceeded);
            continue;
        }

        // 4. Self-trade prevention & non-crossing quote validation
        if (req.type == OrderType::Limit) {
            if (req.side == Side::Buy) {
                if (min_open_sell_price.has_value() && req.price >= *min_open_sell_price) {
                    reject(RejectReason::SelfTradePrevented);
                    continue;
                }
                if (min_batch_sell_price.has_value() && req.price >= *min_batch_sell_price) {
                    reject(RejectReason::CrossedQuote);
                    continue;
                }
            } else {
                if (max_open_buy_price.has_value() && req.price <= *max_open_buy_price) {
                    reject(RejectReason::SelfTradePrevented);
                    continue;
                }
                if (max_batch_buy_price.has_value() && req.price <= *max_batch_buy_price) {
                    reject(RejectReason::CrossedQuote);
                    continue;
                }
            }
        } else {
            // Market order STP check against own resting liquidity at top of book
            if (req.side == Side::Buy && min_open_sell_price.has_value()) {
                if (!context.market_data.has_ask ||
                    context.market_data.best_ask >= *min_open_sell_price) {
                    reject(RejectReason::SelfTradePrevented);
                    continue;
                }
            }
            if (req.side == Side::Sell && max_open_buy_price.has_value()) {
                if (!context.market_data.has_bid ||
                    context.market_data.best_bid <= *max_open_buy_price) {
                    reject(RejectReason::SelfTradePrevented);
                    continue;
                }
            }
        }

        // 5. Worst-case inventory limits (no netting between pending buys and sells)
        if (decision.exposure.overflow_detected) {
            reject(req.side == Side::Buy ? RejectReason::MaxLongInventoryExceeded
                                         : RejectReason::MaxShortInventoryExceeded);
            continue;
        }

        Quantity candidate_max_inv = running_max_inv;
        Quantity candidate_min_inv = running_min_inv;
        bool inv_overflow = false;
        try {
            if (req.side == Side::Buy) {
                candidate_max_inv = detail::checked_add_i64(running_max_inv, req.quantity);
            } else {
                candidate_min_inv = detail::checked_sub_i64(running_min_inv, req.quantity);
            }
        } catch (const std::overflow_error&) {
            inv_overflow = true;
        }

        if (inv_overflow ||
            (req.side == Side::Buy && candidate_max_inv > config_.max_long_inventory)) {
            reject(RejectReason::MaxLongInventoryExceeded);
            continue;
        }
        if (req.side == Side::Sell && candidate_min_inv < -config_.max_short_inventory) {
            reject(RejectReason::MaxShortInventoryExceeded);
            continue;
        }

        // 6. Per-order and worst-case notional exposure limits
        const std::optional<MoneyFp> order_px_fp =
            reference_order_price_fp(req, context.market_data);
        if (!order_px_fp.has_value()) {
            reject(RejectReason::MaxNotionalExceeded);
            continue;
        }

        MoneyFp worst_notional_fp = 0;
        bool notional_exceeded = false;
        try {
            const MoneyFp order_notional_fp = detail::checked_mul_i64(req.quantity, *order_px_fp);
            if (order_notional_fp > config_.max_notional_exposure_fp) {
                notional_exceeded = true;
            } else {
                const Quantity worst_long = std::max<Quantity>(0, candidate_max_inv);
                Quantity worst_short = 0;
                if (candidate_min_inv < 0) {
                    if (candidate_min_inv == std::numeric_limits<Quantity>::min()) {
                        notional_exceeded = true;
                    } else {
                        worst_short = -candidate_min_inv;
                    }
                }
                if (!notional_exceeded) {
                    const MoneyFp long_ref =
                        (req.side == Side::Buy) ? std::max(*mid_fp, *order_px_fp) : *mid_fp;
                    const MoneyFp short_ref =
                        (req.side == Side::Sell) ? std::max(*mid_fp, *order_px_fp) : *mid_fp;
                    const MoneyFp long_notional = detail::checked_mul_i64(worst_long, long_ref);
                    const MoneyFp short_notional = detail::checked_mul_i64(worst_short, short_ref);
                    worst_notional_fp = std::max(long_notional, short_notional);
                    if (worst_notional_fp > config_.max_notional_exposure_fp) {
                        notional_exceeded = true;
                    }
                }
            }
        } catch (const std::overflow_error&) {
            notional_exceeded = true;
        }

        if (notional_exceeded) {
            reject(RejectReason::MaxNotionalExceeded);
            continue;
        }

        // Approved: commit running state for remaining proposals in this batch
        decision.approved_orders.push_back(req);
        running_max_inv = candidate_max_inv;
        running_min_inv = candidate_min_inv;
        decision.exposure.max_possible_inventory = running_max_inv;
        decision.exposure.min_possible_inventory = running_min_inv;
        if (worst_notional_fp > decision.exposure.worst_case_notional_fp) {
            decision.exposure.worst_case_notional_fp = worst_notional_fp;
        }
        if (req.side == Side::Buy) {
            decision.exposure.pending_buy_qty += req.quantity;
            if (req.type == OrderType::Limit &&
                (!max_batch_buy_price.has_value() || req.price > *max_batch_buy_price)) {
                max_batch_buy_price = req.price;
            }
        } else {
            decision.exposure.pending_sell_qty += req.quantity;
            if (req.type == OrderType::Limit &&
                (!min_batch_sell_price.has_value() || req.price < *min_batch_sell_price)) {
                min_batch_sell_price = req.price;
            }
        }
    }

    if (decision.rejected_orders.empty()) {
        decision.summary_reason = "ALL_APPROVED";
    } else if (decision.approved_orders.empty()) {
        decision.summary_reason = "ALL_REJECTED";
    } else {
        decision.summary_reason = "PARTIAL_APPROVAL";
    }

    return decision;
}

}  // namespace yubi
