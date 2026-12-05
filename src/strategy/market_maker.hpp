#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"
#include "execution/ledger.hpp"
#include "order_book/matching_engine.hpp"
#include "order_book/order_book.hpp"
#include "risk/risk_guard.hpp"
#include "simulator/market_simulator.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace yubi {

struct FixedSpreadConfig {
    TraderId trader_id = kMarketMakerTraderId;
    PriceTick half_spread_ticks = 2;
    Quantity quote_size = 5;
    PriceTick price_deadband_ticks = 1;
    Quantity size_deadband = 2;

    static FixedSpreadConfig from_strategy_config(
        const StrategyConfig& strat_cfg,
        TraderId trader_id = kMarketMakerTraderId) noexcept {
        FixedSpreadConfig cfg;
        cfg.trader_id = trader_id;
        cfg.half_spread_ticks = strat_cfg.fixed_half_spread_ticks;
        cfg.quote_size = strat_cfg.base_quote_size;
        cfg.price_deadband_ticks = strat_cfg.deadband_ticks;
        cfg.size_deadband = strat_cfg.size_deadband;
        return cfg;
    }
};

struct QuoteTarget {
    bool valid = false;
    PriceTick bid_price = kInvalidPriceTick;
    Quantity bid_size = 0;
    PriceTick ask_price = kInvalidPriceTick;
    Quantity ask_size = 0;
    double midprice_ticks = 0.0;
};

struct QuoteOrderPlan {
    QuoteTarget target{};
    std::vector<OrderId> cancellations;
    std::vector<OrderRequest> new_orders;
    bool kept_existing_bid = false;
    bool kept_existing_ask = false;
};

struct MarketMakerRunStats {
    std::int64_t total_steps = 0;
    std::int64_t eligible_steps = 0;
    std::int64_t two_sided_quoted_steps = 0;
    std::uint64_t orders_proposed = 0;
    std::uint64_t orders_approved = 0;
    std::uint64_t orders_rejected = 0;
    std::uint64_t cancellations_sent = 0;
    std::uint64_t quotes_retained_steps = 0;
    std::uint64_t fill_count = 0;
    Quantity total_filled_qty = 0;
    Quantity final_inventory = 0;
    MoneyFp realized_pnl_fp = 0;
    MoneyFp unrealized_pnl_fp = 0;
    MoneyFp total_fees_fp = 0;
    MoneyFp net_pnl_fp = 0;
    MoneyFp max_drawdown_fp = 0;

    double quote_uptime_pct() const noexcept {
        if (eligible_steps <= 0) {
            return 0.0;
        }
        return 100.0 * static_cast<double>(two_sided_quoted_steps) /
               static_cast<double>(eligible_steps);
    }
};

/// Deterministic fixed-spread baseline market-making agent.
///
/// Observes strictly public TopOfBook/LimitOrderBook state, computes integer-tick
/// bid/ask quotes around observable midprice, manages one intended bid and one
/// intended ask with deadband hysteresis, and routes all orders through RiskGuard.
class FixedSpreadMarketMaker {
public:
    explicit FixedSpreadMarketMaker(FixedSpreadConfig config = {});

    /// Pure quote computation from observable TopOfBook only.
    QuoteTarget compute_target_quotes(const TopOfBook& tob) const noexcept;

    /// Synchronizes internal tracked bid/ask state with the authoritative LimitOrderBook.
    void sync_with_book(const LimitOrderBook& book);

    /// Updates tracked order state when an order rests on the book.
    void on_order_resting(const Order& order);

    /// Updates tracked order state upon cancellation acknowledgment.
    void on_cancel_acknowledged(OrderId order_id);

    /// Updates tracked order state upon receiving a fill involving this agent.
    void on_trade(const TradeEvent& trade);

    /// Plans cancellations and new limit order proposals for the current step,
    /// avoiding unnecessary cancel-and-replace within configured deadbands.
    QuoteOrderPlan plan_quote_updates(const TopOfBook& tob,
                                        Timestamp timestamp,
                                        OrderId& next_order_id,
                                        bool kill_switch_active = false) const;

    /// Executes one full decision cycle directly against MatchingEngine, RiskGuard,
    /// and Ledger (without bypassing RiskGuard).
    RiskDecision step_with_engine(const TopOfBook& tob,
                                  Timestamp timestamp,
                                  MatchingEngine& engine,
                                  RiskGuard& guard,
                                  Ledger& ledger,
                                  OrderId& next_order_id,
                                  MarketMakerRunStats* stats = nullptr);

    /// Executes one full decision cycle inside an active MarketSimulator.
    RiskDecision step_with_simulator(MarketSimulator& simulator,
                                     RiskGuard& guard,
                                     Ledger& ledger,
                                     MarketMakerRunStats* stats = nullptr);

    /// Runs an end-to-end simulation loop of `num_steps` steps, updating the
    /// simulator, applying fills to `ledger`, and quoting through `guard`.
    MarketMakerRunStats run_simulation(MarketSimulator& simulator,
                                       RiskGuard& guard,
                                       Ledger& ledger,
                                       std::int64_t num_steps);

    const FixedSpreadConfig& config() const noexcept { return config_; }
    const std::optional<Order>& active_bid() const noexcept { return active_bid_; }
    const std::optional<Order>& active_ask() const noexcept { return active_ask_; }
    std::vector<Order> active_orders() const;
    bool has_two_sided_quotes() const noexcept {
        return active_bid_.has_value() && active_ask_.has_value();
    }

private:
    static void sync_slot(std::optional<Order>& slot, const LimitOrderBook& book);

    FixedSpreadConfig config_{};
    std::optional<Order> active_bid_{};
    std::optional<Order> active_ask_{};
};

}  // namespace yubi
