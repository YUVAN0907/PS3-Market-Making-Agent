#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"

#include <string>
#include <vector>

namespace yubi {

struct RejectedOrder {
    OrderRequest request{};
    RejectReason reason = RejectReason::None;
};

struct ModifiedOrder {
    OrderRequest original{};
    OrderRequest modified{};
    std::string reason;
};

struct ExposureSnapshot {
    Quantity current_inventory = 0;
    Quantity pending_buy_qty = 0;
    Quantity pending_sell_qty = 0;
    Quantity max_possible_inventory = 0;
    Quantity min_possible_inventory = 0;
    MoneyFp worst_case_notional_fp = 0;
    bool overflow_detected = false;
};

struct RiskContext {
    Timestamp current_timestamp = 0;
    TopOfBook market_data{};
    Quantity current_inventory = 0;
    MoneyFp current_net_pnl_fp = 0;
    /// All non-terminal orders for this participant, including Submitted,
    /// Active, PartiallyFilled, and CancelPending orders.
    std::vector<Order> open_orders;
};

struct RiskDecision {
    std::vector<OrderRequest> approved_orders;
    std::vector<RejectedOrder> rejected_orders;
    std::vector<ModifiedOrder> modified_orders;
    bool cancel_all = false;
    bool kill_switch_triggered = false;
    std::string summary_reason;
    ExposureSnapshot exposure{};
};

/// Independent pre-trade and portfolio risk guard.
///
/// Operates strictly separate from quoting strategies:
/// - Tracks worst-case inventory exposure without netting pending buys and sells:
///     max_possible_inventory = q + sum(B_i) <= max_long_inventory
///     min_possible_inventory = q - sum(A_i) >= -max_short_inventory
/// - Keeps CancelPending orders in exposure until cancellation is acknowledged.
/// - Enforces order size, notional bounds, positive price/quantity, stale market
///   data protection, non-crossing/self-trade prevention, and a latching loss
///   kill switch.
class RiskGuard {
public:
    explicit RiskGuard(RiskConfig config = {},
                       TraderId protected_trader_id = kMarketMakerTraderId);

    /// Evaluates proposed orders independently against `context`.
    /// May latch the kill switch if `context.current_net_pnl_fp <= -max_loss_threshold_fp`.
    RiskDecision evaluate(const std::vector<OrderRequest>& proposals,
                          const RiskContext& context);

    /// Convenience helper for evaluating a two-sided quote pair (bid, ask).
    /// Atomically rejects both legs with CrossedQuote if `bid.price >= ask.price`.
    RiskDecision evaluate_quote_pair(const OrderRequest& bid,
                                     const OrderRequest& ask,
                                     const RiskContext& context);

    /// Computes worst-case inventory and notional exposure from `context` without
    /// netting pending buy and sell quantities against one another.
    ExposureSnapshot compute_exposure(const RiskContext& context) const noexcept;

    /// Manually engages the emergency kill switch with an explicit audit reason.
    void trigger_kill_switch(std::string reason);

    /// Resets the kill switch (for controlled test/harness reset only).
    void reset_kill_switch() noexcept;

    bool is_kill_switch_active() const noexcept { return kill_switch_active_; }
    const std::string& kill_switch_reason() const noexcept { return kill_switch_reason_; }

    const RiskConfig& config() const noexcept { return config_; }
    TraderId protected_trader_id() const noexcept { return protected_trader_id_; }

private:
    RiskConfig config_{};
    TraderId protected_trader_id_ = kMarketMakerTraderId;
    bool kill_switch_active_ = false;
    std::string kill_switch_reason_;
};

}  // namespace yubi
