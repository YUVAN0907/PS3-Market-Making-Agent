#pragma once

#include "core/event.hpp"
#include "core/types.hpp"

#include <vector>

namespace yubi {

// Components use tick-notional units. Markout is diagnostic only and is not
// added to the reconciliation because it overlaps post-fill price movement.
struct PnlAttribution {
    double spread_capture = 0.0;
    double other_trading_pnl = 0.0;  // favorable post-fill mid movement
    double adverse_selection_cost = 0.0;  // adverse post-fill mid movement
    double inventory_holding_pnl = 0.0;
    double fees_paid = 0.0;  // negative values are rebates
    double liquidation_cost = 0.0;  // zero until an actual liquidation is modeled
    double net_pnl() const noexcept {
        return spread_capture + other_trading_pnl - adverse_selection_cost +
               inventory_holding_pnl - fees_paid - liquidation_cost;
    }
};

struct PnlAttributionFill {
    Side owner_side = Side::Buy;
    PriceTick price = 0;
    Quantity quantity = 0;
};

// Attributes one mark interval. previous_mid_fp/current_mid_fp are exact
// fixed-point prices; one tick-notional unit is kMoneyScale MoneyFp.
PnlAttribution attribute_pnl_interval(
    TraderId owner, Quantity inventory_before,
    MoneyFp previous_mid_fp, MoneyFp current_mid_fp,
    const std::vector<PnlAttributionFill>& fills, MoneyFp fees_delta_fp);

}  // namespace yubi
