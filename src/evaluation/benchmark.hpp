#pragma once

#include "core/config.hpp"
#include "core/types.hpp"
#include "evaluation/metrics.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace yubi {

struct BenchmarkOptions {
    bool run_calibration_split = true;
    bool run_evaluation_split = true;
    double as_gamma = 0.015;
    double as_kappa = 0.55;
    bool as_passive_only = true;
    double experimental_convex_inventory_penalty_weight = 0.0;
    double experimental_convex_long_penalty_weight = 0.0;
    double experimental_convex_short_penalty_weight = 0.0;
    double experimental_inventory_target_reversion_weight = 0.0;
    double experimental_dynamic_vol_inventory_skew_weight = 0.0;
    double experimental_toxicity_inventory_skew_weight = 0.0;
    double experimental_inventory_size_exponent = 1.0;
};

struct BenchmarkResult {
    std::vector<EpisodeMetrics> episodes;
    std::vector<AggregatedStrategyMetrics> calibration_summaries;
    std::vector<AggregatedStrategyMetrics> evaluation_summaries;
    double total_wall_time_ms = 0.0;
};

/// Reproducible multi-strategy, multi-seed, multi-scenario evaluation runner.
///
/// Guarantees identical MarketSimulator seeds, initial balances, initial
/// inventory, and market event streams across FixedSpreadMarketMaker,
/// AvellanedaStoikovMarketMaker, and EnhancedAdversarialMarketMaker.
class BenchmarkRunner {
public:
    BenchmarkRunner(SystemConfig base_config,
                    std::vector<NamedScenarioConfig> scenarios,
                    BenchmarkOptions options = {});

    /// Runs a single deterministic episode for `strategy_kind` using `episode_cfg`.
    EpisodeMetrics run_episode(const SystemConfig& episode_cfg,
                               StrategyKind strategy_kind,
                               const std::string& split_name,
                               const std::string& scenario_name) const;

    /// Runs all configured splits, scenarios, seeds, and strategies.
    BenchmarkResult run_all() const;

    /// Writes per-episode metrics and configuration metadata to CSV.
    static bool write_episodes_csv(const std::string& path,
                                   const std::vector<EpisodeMetrics>& episodes,
                                   std::string& error);

    /// Writes aggregated statistical summaries (mean, median, stddev, 95% CI) to CSV.
    static bool write_summary_csv(const std::string& path,
                                  const std::vector<AggregatedStrategyMetrics>& summaries,
                                  std::string& error);

    /// Formats a concise human-readable terminal report of benchmark results.
    static std::string format_terminal_report(const BenchmarkResult& result);

    const SystemConfig& base_config() const noexcept { return base_config_; }
    const std::vector<NamedScenarioConfig>& scenarios() const noexcept { return scenarios_; }
    const BenchmarkOptions& options() const noexcept { return options_; }

private:
    std::vector<AggregatedStrategyMetrics> build_split_summaries(
        const std::string& split_name,
        const std::vector<EpisodeMetrics>& split_episodes) const;

    SystemConfig base_config_{};
    std::vector<NamedScenarioConfig> scenarios_;
    BenchmarkOptions options_{};
};

}  // namespace yubi
