#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"
#include "execution/ledger.hpp"
#include "evaluation/pnl_attribution.hpp"
#include "risk/risk_guard.hpp"
#include "strategy/market_maker.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace yubi {

struct EpisodeMetrics {
    // Reproducibility metadata
    std::string split_name;
    std::string scenario_name;
    MarketRegime regime = MarketRegime::Normal;
    StrategyKind strategy_kind = StrategyKind::FixedSpread;
    std::string strategy_name;
    std::uint64_t seed = 0;
    std::int64_t num_steps = 0;
    std::int64_t markout_horizon_steps = 10;
    std::int64_t sharpe_sampling_interval = 50;
    PriceTick fixed_half_spread_ticks = 2;
    Quantity base_quote_size = 5;
    double gamma = 0.015;
    double kappa = 0.55;

    // P&L and fees (tick units)
    double net_pnl_ticks = 0.0;
    double realized_pnl_ticks = 0.0;
    double unrealized_pnl_ticks = 0.0;
    double total_fees_ticks = 0.0;
    double max_drawdown_ticks = 0.0;
    double spread_capture_ticks = 0.0;
    PnlAttribution pnl_attribution{};
    double pnl_attribution_reconciliation_error = 0.0;
    double long_inventory_carry_pnl_ticks = 0.0;
    double short_inventory_carry_pnl_ticks = 0.0;
    double inventory_carry_with_market_direction_ticks = 0.0;
    double inventory_carry_against_market_direction_ticks = 0.0;
    double low_exposure_inventory_carry_ticks = 0.0;
    double high_exposure_inventory_carry_ticks = 0.0;
    double time_at_half_inventory_limit_pct = 0.0;
    double time_at_eighty_percent_inventory_limit_pct = 0.0;

    // Inventory exposure
    Quantity final_inventory = 0;
    double mean_abs_inventory = 0.0;
    Quantity p95_abs_inventory = 0;
    Quantity p99_abs_inventory = 0;
    Quantity max_abs_inventory = 0;

    // Execution, uptime, and risk rejections
    std::uint64_t fill_count = 0;
    Quantity filled_qty = 0;
    Quantity submitted_qty = 0;
    double fill_rate = 0.0;
    double quote_uptime_pct = 0.0;
    std::uint64_t orders_proposed = 0;
    std::uint64_t orders_approved = 0;
    std::uint64_t orders_rejected = 0;
    double rejection_rate_pct = 0.0;

    // Exact-horizon adverse selection and markout validity
    double mean_as_cost_ticks = 0.0;
    std::uint64_t valid_markout_fills = 0;
    std::uint64_t censored_markout_fills = 0;
    double markout_validity_pct = 0.0;

    // Fixed-interval mark-to-market P&L change statistics:
    // r_i = net_pnl(i * interval) - net_pnl((i - 1) * interval) in tick units.
    // Sharpe is reported per sampling interval (no arbitrary calendar annualization)
    // and scaled by sqrt(num_intervals) for per-episode horizon comparison.
    std::size_t return_sample_count = 0;
    double return_volatility_ticks = 0.0;
    double sharpe_ratio_per_interval = 0.0;
    double sharpe_ratio_per_episode = 0.0;

    // Measured runtime performance
    double wall_time_ms = 0.0;
    double decision_latency_us = 0.0;
    double throughput_steps_per_sec = 0.0;
};

struct MetricSummary {
    std::size_t count = 0;
    double mean = 0.0;
    double median = 0.0;
    double stddev = 0.0;
    double ci95_half_width = 0.0;
    double min_value = 0.0;
    double max_value = 0.0;
};

struct AggregatedStrategyMetrics {
    std::string split_name;
    std::string scenario_name;
    StrategyKind strategy_kind = StrategyKind::FixedSpread;
    std::string strategy_name;

    MetricSummary net_pnl_ticks{};
    MetricSummary max_drawdown_ticks{};
    MetricSummary sharpe_per_interval{};
    MetricSummary sharpe_per_episode{};
    MetricSummary return_volatility_ticks{};
    MetricSummary mean_abs_inventory{};
    MetricSummary p95_abs_inventory{};
    MetricSummary p99_abs_inventory{};
    MetricSummary max_abs_inventory{};
    MetricSummary mean_as_cost_ticks{};
    MetricSummary markout_validity_pct{};
    MetricSummary spread_capture_ticks{};
    MetricSummary fill_count{};
    MetricSummary fill_rate{};
    MetricSummary quote_uptime_pct{};
    MetricSummary rejection_rate_pct{};
    MetricSummary decision_latency_us{};
};

/// Computes sample mean, median, sample stddev (ddof=1), normal-approx 95% CI
/// half-width (1.96 * stddev / sqrt(n)), min, and max. Safe on empty/single inputs.
MetricSummary summarize_samples(const std::vector<double>& samples);

/// Computes aggregated statistics across a collection of EpisodeMetrics.
AggregatedStrategyMetrics aggregate_episodes(
    const std::string& split_name,
    const std::string& scenario_name,
    StrategyKind strategy_kind,
    const std::string& strategy_name,
    const std::vector<EpisodeMetrics>& episodes);

/// Stateful single-episode metric collector guaranteeing identical evaluation
/// across all strategies.
class EpisodeMetricsCollector {
public:
    EpisodeMetricsCollector(std::int64_t num_steps,
                            std::int64_t markout_horizon_steps,
                            std::int64_t sharpe_sampling_interval,
                            TraderId maker_trader_id = kMarketMakerTraderId,
                            Quantity max_long_inventory = 100,
                            Quantity max_short_inventory = 100);

    /// Must be called at step `t` BEFORE step's trades settle for markout resolution
    /// when `tob` is the step's closing observable book, OR:
    /// 1) call `resolve_markouts(t, current_tob)` when `t`'s book update arrives,
    /// 2) call `record_fill(t, pre_fill_tob, trade)` for each maker fill at step `t`,
    /// 3) call `record_step_end(t, current_tob, ledger)`.
    void resolve_markouts(std::int64_t step_index, const TopOfBook& current_tob);

    void record_fill(std::int64_t step_index,
                     const TopOfBook& pre_fill_tob,
                     const TradeEvent& trade);

    void initialize_pnl_attribution(const TopOfBook& initial_tob,
                                    const Ledger& ledger);

    void record_submitted_order(const OrderRequest& approved_order);

    void record_step_end(std::int64_t step_index,
                         const TopOfBook& current_tob,
                         const Ledger& ledger);

    EpisodeMetrics finalize(const MarketMakerRunStats& run_stats,
                            const Ledger& ledger,
                            const TopOfBook& final_tob,
                            double wall_time_ms) const;

private:
    struct PendingMarkout {
        std::int64_t target_step = 0;
        int trade_sign = 0;  // +1 buyer-initiated, -1 seller-initiated
        double fill_mid_ticks = 0.0;
        Quantity quantity = 0;
    };

    std::int64_t num_steps_ = 0;
    std::int64_t markout_horizon_steps_ = 10;
    std::int64_t sharpe_sampling_interval_ = 50;
    TraderId maker_trader_id_ = kMarketMakerTraderId;

    std::deque<PendingMarkout> pending_markouts_;
    double weighted_as_sum_ = 0.0;
    Quantity valid_as_qty_ = 0;
    std::uint64_t valid_markout_fills_ = 0;
    std::uint64_t censored_markout_fills_ = 0;

    double weighted_spread_capture_sum_ = 0.0;
    Quantity spread_capture_qty_ = 0;
    PnlAttribution pnl_attribution_{};
    double previous_attribution_mid_ticks_ = 0.0;
    Quantity previous_attribution_inventory_ = 0;
    MoneyFp previous_attribution_fees_fp_ = 0;
    double previous_attribution_net_pnl_ticks_ = 0.0;
    double reconciliation_error_ = 0.0;
    std::vector<PnlAttributionFill> attribution_fills_;
    Quantity max_long_inventory_ = 100;
    Quantity max_short_inventory_ = 100;
    std::uint64_t half_limit_steps_ = 0;
    std::uint64_t eighty_limit_steps_ = 0;
    double long_carry_pnl_ = 0.0;
    double short_carry_pnl_ = 0.0;
    double directional_carry_pnl_ = 0.0;
    double counter_directional_carry_pnl_ = 0.0;
    double low_exposure_carry_pnl_ = 0.0;
    double high_exposure_carry_pnl_ = 0.0;

    Quantity submitted_qty_ = 0;
    std::vector<Quantity> abs_inv_history_;

    double prev_sampled_pnl_ticks_ = 0.0;
    std::vector<double> interval_pnl_returns_;
};

}  // namespace yubi
