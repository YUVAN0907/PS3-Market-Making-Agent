#include "evaluation/pnl_attribution.hpp"

#include <stdexcept>

namespace yubi {

PnlAttribution attribute_pnl_interval(
    TraderId /*owner*/, Quantity inventory_before,
    MoneyFp previous_mid_fp, MoneyFp current_mid_fp,
    const std::vector<PnlAttributionFill>& fills, MoneyFp fees_delta_fp) {
    if (previous_mid_fp <= 0 || current_mid_fp <= 0) {
        throw std::invalid_argument("P&L attribution requires positive valid marks");
    }
    PnlAttribution out;
    const double prev = money_fp_to_tick_units(previous_mid_fp);
    const double now = money_fp_to_tick_units(current_mid_fp);
    const double mid_change = now - prev;
    out.inventory_holding_pnl = static_cast<double>(inventory_before) * mid_change;
    for (const auto& fill : fills) {
        if (fill.price <= 0 || fill.quantity <= 0) {
            throw std::invalid_argument("P&L attribution fill must be valid");
        }
        const double sign = fill.owner_side == Side::Buy ? 1.0 : -1.0;
        const double qty = static_cast<double>(fill.quantity);
        const double edge = sign * qty * (prev - static_cast<double>(fill.price));
        const double post_fill = sign * qty * mid_change;
        out.spread_capture += edge;
        if (post_fill < 0.0) out.adverse_selection_cost += -post_fill;
        else out.other_trading_pnl += post_fill;
    }
    out.fees_paid = money_fp_to_tick_units(fees_delta_fp);
    return out;
}

}  // namespace yubi
