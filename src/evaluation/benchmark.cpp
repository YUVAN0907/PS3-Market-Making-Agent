#include "evaluation/benchmark.hpp"

#include "execution/ledger.hpp"
#include "risk/risk_guard.hpp"
#include "simulator/market_simulator.hpp"
#include "strategy/adversarial_market_maker.hpp"
#include "strategy/avellaneda_stoikov.hpp"
#include "strategy/market_maker.hpp"

#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace yubi {
namespace {

template <typename StrategyT>
EpisodeMetrics execute_episode_loop(const SystemConfig& episode_cfg,
                                    StrategyKind strategy_kind,
                                    const std::string& split_name,
                                    const std::string& scenario_name,
                                    double used_gamma,
                                    double used_kappa,
                                    StrategyT strategy) {
    const auto t_start = std::chrono::steady_clock::now();

    MarketSimulator sim(episode_cfg, false);
    RiskGuard guard(episode_cfg.risk, kMarketMakerTraderId);
    Ledger ledger(kMarketMakerTraderId, episode_cfg.accounting);

    const std::int64_t num_steps = episode_cfg.simulation.num_steps;
    EpisodeMetricsCollector collector(
        num_steps,
        episode_cfg.evaluation.markout_horizon_steps,
        episode_cfg.evaluation.sharpe_sampling_interval,
        kMarketMakerTraderId,
        episode_cfg.risk.max_long_inventory,
        episode_cfg.risk.max_short_inventory);
    collector.initialize_pnl_attribution(sim.observable_top_of_book(), ledger);

    MarketMakerRunStats run_stats;

    for (std::int64_t t = 1; t <= num_steps; ++t) {
        const TopOfBook pre_tob = sim.observable_top_of_book();
        const StepResult step_res = sim.step();

        collector.resolve_markouts(t, step_res.top_of_book);

        for (const TradeEvent& trade : step_res.trades) {
            if (trade.buyer_id == kMarketMakerTraderId ||
                trade.seller_id == kMarketMakerTraderId) {
                if (ledger.apply_trade(trade).ok) {
                    strategy.on_trade(trade);
                    ++run_stats.fill_count;
                    run_stats.total_filled_qty += trade.quantity;
                    collector.record_fill(t, pre_tob, trade);
                }
            }
        }

        for (const CancelAcknowledgedEvent& ack : step_res.cancellations) {
            if (ack.trader_id == kMarketMakerTraderId) {
                strategy.on_cancel_acknowledged(ack.order_id);
            }
        }

        if (step_res.top_of_book.is_two_sided()) {
            (void)ledger.mark_to_market(step_res.top_of_book);
        }

        RiskDecision decision;
        if constexpr (std::is_same_v<StrategyT, EnhancedAdversarialMarketMaker>) {
            decision = strategy.step_with_simulator(
                sim, guard, ledger, step_res.trades, step_res.cancellations, &run_stats);
        } else {
            decision = strategy.step_with_simulator(sim, guard, ledger, &run_stats);
        }

        for (const OrderRequest& approved : decision.approved_orders) {
            collector.record_submitted_order(approved);
        }

        collector.record_step_end(t, sim.observable_top_of_book(), ledger);
    }

    const auto t_end = std::chrono::steady_clock::now();
    const double wall_ms =
        std::chrono::duration<double, std::milli>(t_end - t_start).count();

    EpisodeMetrics metrics =
        collector.finalize(run_stats, ledger, sim.observable_top_of_book(), wall_ms);
    metrics.split_name = split_name;
    metrics.scenario_name = scenario_name;
    metrics.regime = episode_cfg.simulation.regime;
    metrics.strategy_kind = strategy_kind;
    metrics.strategy_name = std::string(to_string(strategy_kind));
    metrics.seed = episode_cfg.simulation.seed;
    metrics.fixed_half_spread_ticks = episode_cfg.strategy.fixed_half_spread_ticks;
    metrics.base_quote_size = episode_cfg.strategy.base_quote_size;
    metrics.gamma = used_gamma;
    metrics.kappa = used_kappa;
    return metrics;
}

void write_summary_csv_columns(std::ostream& os, const MetricSummary& m) {
    os << ',' << m.mean << ',' << m.median << ',' << m.stddev << ',' << m.ci95_half_width;
}

}  // namespace

BenchmarkRunner::BenchmarkRunner(SystemConfig base_config,
                                 std::vector<NamedScenarioConfig> scenarios,
                                 BenchmarkOptions options)
    : base_config_(std::move(base_config)),
      scenarios_(std::move(scenarios)),
      options_(options) {
    const ValidationResult validation = validate_config(base_config_);
    if (!validation.ok) {
        throw std::invalid_argument("Invalid base config: " + validation.errors.front());
    }
    if (scenarios_.empty()) {
        throw std::invalid_argument("BenchmarkRunner requires at least one scenario");
    }
}

EpisodeMetrics BenchmarkRunner::run_episode(const SystemConfig& episode_cfg,
                                            StrategyKind strategy_kind,
                                            const std::string& split_name,
                                            const std::string& scenario_name) const {
    switch (strategy_kind) {
        case StrategyKind::FixedSpread: {
            const auto fs_cfg =
                FixedSpreadConfig::from_strategy_config(episode_cfg.strategy);
            return execute_episode_loop(
                episode_cfg,
                strategy_kind,
                split_name,
                scenario_name,
                0.0,
                0.0,
                FixedSpreadMarketMaker(fs_cfg));
        }
        case StrategyKind::AvellanedaStoikov: {
            auto as_cfg = AvellanedaStoikovConfig::from_strategy_config(
                episode_cfg.strategy,
                kMarketMakerTraderId,
                episode_cfg.simulation.base_volatility);
            as_cfg.gamma = options_.as_gamma;
            as_cfg.kappa = options_.as_kappa;
            as_cfg.passive_only = options_.as_passive_only;
            return execute_episode_loop(
                episode_cfg,
                strategy_kind,
                split_name,
                scenario_name,
                as_cfg.gamma,
                as_cfg.kappa,
                AvellanedaStoikovMarketMaker(as_cfg));
        }
        case StrategyKind::EnhancedAdversarial: {
            auto enh_cfg = AdversarialStrategyConfig::from_system_config(episode_cfg);
            enh_cfg.gamma = options_.as_gamma;
            enh_cfg.kappa = options_.as_kappa;
            // Config supplies the defaults; BenchmarkOptions may override (non-zero) for ablations.
            auto override_if_set = [](double option, double& target) {
                if (option != 0.0) {
                    target = option;
                }
            };
            override_if_set(options_.experimental_convex_inventory_penalty_weight,
                            enh_cfg.convex_inventory_penalty_weight);
            override_if_set(options_.experimental_convex_long_penalty_weight,
                            enh_cfg.convex_long_penalty_weight);
            override_if_set(options_.experimental_convex_short_penalty_weight,
                            enh_cfg.convex_short_penalty_weight);
            override_if_set(options_.experimental_inventory_target_reversion_weight,
                            enh_cfg.inventory_target_reversion_weight);
            override_if_set(options_.experimental_dynamic_vol_inventory_skew_weight,
                            enh_cfg.dynamic_vol_inventory_skew_weight);
            override_if_set(options_.experimental_toxicity_inventory_skew_weight,
                            enh_cfg.toxicity_inventory_skew_weight);
            if (options_.experimental_inventory_size_exponent != 1.0) {
                enh_cfg.inventory_size_exponent = options_.experimental_inventory_size_exponent;
            }
            return execute_episode_loop(
                episode_cfg,
                strategy_kind,
                split_name,
                scenario_name,
                enh_cfg.gamma,
                enh_cfg.kappa,
                EnhancedAdversarialMarketMaker(enh_cfg));
        }
    }
    throw std::invalid_argument("Unknown StrategyKind");
}

std::vector<AggregatedStrategyMetrics> BenchmarkRunner::build_split_summaries(
    const std::string& split_name,
    const std::vector<EpisodeMetrics>& split_episodes) const {
    std::vector<AggregatedStrategyMetrics> summaries;
    const std::vector<StrategyKind> strategies{
        StrategyKind::FixedSpread,
        StrategyKind::AvellanedaStoikov,
        StrategyKind::EnhancedAdversarial,
    };

    for (const auto& sc : scenarios_) {
        for (StrategyKind kind : strategies) {
            std::vector<EpisodeMetrics> subset;
            for (const auto& ep : split_episodes) {
                if (ep.scenario_name == sc.name && ep.strategy_kind == kind) {
                    subset.push_back(ep);
                }
            }
            if (!subset.empty()) {
                summaries.push_back(aggregate_episodes(
                    split_name, sc.name, kind, std::string(to_string(kind)), subset));
            }
        }
    }

    for (StrategyKind kind : strategies) {
        std::vector<EpisodeMetrics> all_sc_subset;
        for (const auto& ep : split_episodes) {
            if (ep.strategy_kind == kind) {
                all_sc_subset.push_back(ep);
            }
        }
        if (!all_sc_subset.empty()) {
            summaries.push_back(aggregate_episodes(
                split_name, "ALL_SCENARIOS", kind, std::string(to_string(kind)),
                all_sc_subset));
        }
    }

    return summaries;
}

BenchmarkResult BenchmarkRunner::run_all() const {
    const auto bench_start = std::chrono::steady_clock::now();
    BenchmarkResult result;

    const std::vector<StrategyKind> strategies{
        StrategyKind::FixedSpread,
        StrategyKind::AvellanedaStoikov,
        StrategyKind::EnhancedAdversarial,
    };

    auto run_split = [&](const std::string& split_name,
                         const std::vector<std::uint64_t>& seeds) {
        std::vector<EpisodeMetrics> split_episodes;
        split_episodes.reserve(scenarios_.size() * seeds.size() * strategies.size());
        for (const auto& sc : scenarios_) {
            for (std::uint64_t seed : seeds) {
                SystemConfig ep_cfg = sc.config;
                ep_cfg.simulation.seed = seed;
                ep_cfg.simulation.num_steps = base_config_.simulation.num_steps;
                ep_cfg.simulation.flow_impact_coefficient =
                    base_config_.simulation.flow_impact_coefficient;
                ep_cfg.evaluation = base_config_.evaluation;
                ep_cfg.risk = base_config_.risk;
                ep_cfg.accounting = base_config_.accounting;
                ep_cfg.strategy = base_config_.strategy;

                for (StrategyKind kind : strategies) {
                    EpisodeMetrics ep = run_episode(ep_cfg, kind, split_name, sc.name);
                    split_episodes.push_back(ep);
                    result.episodes.push_back(std::move(ep));
                }
            }
        }
        return split_episodes;
    };

    if (options_.run_calibration_split) {
        const auto cal_eps =
            run_split("calibration", base_config_.evaluation.calibration_seeds);
        result.calibration_summaries = build_split_summaries("calibration", cal_eps);
    }

    if (options_.run_evaluation_split) {
        const auto eval_eps =
            run_split("evaluation", base_config_.evaluation.evaluation_seeds);
        result.evaluation_summaries = build_split_summaries("evaluation", eval_eps);
    }

    const auto bench_end = std::chrono::steady_clock::now();
    result.total_wall_time_ms =
        std::chrono::duration<double, std::milli>(bench_end - bench_start).count();

    return result;
}

bool BenchmarkRunner::write_episodes_csv(const std::string& path,
                                         const std::vector<EpisodeMetrics>& episodes,
                                         std::string& error) {
    std::ofstream ofs(path);
    if (!ofs.is_open()) {
        error = "failed to open CSV file for writing: " + path;
        return false;
    }

    ofs << "split,scenario,regime,strategy,seed,num_steps,markout_horizon,"
           "sharpe_interval,fixed_half_spread,base_quote_size,gamma,kappa,"
           "net_pnl_ticks,realized_pnl_ticks,unrealized_pnl_ticks,total_fees_ticks,"
           "max_drawdown_ticks,spread_capture_ticks,final_inventory,"
           "mean_abs_inventory,p95_abs_inventory,p99_abs_inventory,max_abs_inventory,"
           "fill_count,filled_qty,submitted_qty,fill_rate,quote_uptime_pct,"
           "orders_proposed,orders_approved,orders_rejected,rejection_rate_pct,"
           "mean_as_cost_ticks,valid_markout_fills,censored_markout_fills,"
           "markout_validity_pct,return_sample_count,return_volatility_ticks,"
           "sharpe_per_interval,sharpe_per_episode,wall_time_ms,decision_latency_us,"
           "throughput_steps_per_sec,attrib_spread_capture,attrib_other_trading_pnl,"
           "attrib_adverse_selection_cost,attrib_inventory_holding_pnl,attrib_fees_paid,"
           "attrib_liquidation_cost,attrib_net_pnl,attrib_reconciliation_error,"
           "long_inventory_carry_pnl,short_inventory_carry_pnl,directional_inventory_carry_pnl,"
           "counter_directional_inventory_carry_pnl,low_exposure_inventory_carry_pnl,"
           "high_exposure_inventory_carry_pnl,time_at_half_limit_pct,time_at_80pct_limit_pct\n";

    ofs << std::fixed << std::setprecision(6);
    for (const auto& e : episodes) {
        ofs << e.split_name << ','
            << e.scenario_name << ','
            << to_string(e.regime) << ','
            << e.strategy_name << ','
            << e.seed << ','
            << e.num_steps << ','
            << e.markout_horizon_steps << ','
            << e.sharpe_sampling_interval << ','
            << e.fixed_half_spread_ticks << ','
            << e.base_quote_size << ','
            << e.gamma << ','
            << e.kappa << ','
            << e.net_pnl_ticks << ','
            << e.realized_pnl_ticks << ','
            << e.unrealized_pnl_ticks << ','
            << e.total_fees_ticks << ','
            << e.max_drawdown_ticks << ','
            << e.spread_capture_ticks << ','
            << e.final_inventory << ','
            << e.mean_abs_inventory << ','
            << e.p95_abs_inventory << ','
            << e.p99_abs_inventory << ','
            << e.max_abs_inventory << ','
            << e.fill_count << ','
            << e.filled_qty << ','
            << e.submitted_qty << ','
            << e.fill_rate << ','
            << e.quote_uptime_pct << ','
            << e.orders_proposed << ','
            << e.orders_approved << ','
            << e.orders_rejected << ','
            << e.rejection_rate_pct << ','
            << e.mean_as_cost_ticks << ','
            << e.valid_markout_fills << ','
            << e.censored_markout_fills << ','
            << e.markout_validity_pct << ','
            << e.return_sample_count << ','
            << e.return_volatility_ticks << ','
            << e.sharpe_ratio_per_interval << ','
            << e.sharpe_ratio_per_episode << ','
            << e.wall_time_ms << ','
            << e.decision_latency_us << ','
            << e.throughput_steps_per_sec << ','
            << e.pnl_attribution.spread_capture << ','
            << e.pnl_attribution.other_trading_pnl << ','
            << e.pnl_attribution.adverse_selection_cost << ','
            << e.pnl_attribution.inventory_holding_pnl << ','
            << e.pnl_attribution.fees_paid << ','
            << e.pnl_attribution.liquidation_cost << ','
            << e.pnl_attribution.net_pnl() << ','
            << e.pnl_attribution_reconciliation_error << ','
            << e.long_inventory_carry_pnl_ticks << ','
            << e.short_inventory_carry_pnl_ticks << ','
            << e.inventory_carry_with_market_direction_ticks << ','
            << e.inventory_carry_against_market_direction_ticks << ','
            << e.low_exposure_inventory_carry_ticks << ','
            << e.high_exposure_inventory_carry_ticks << ','
            << e.time_at_half_inventory_limit_pct << ','
            << e.time_at_eighty_percent_inventory_limit_pct << '\n';
    }

    if (!ofs.good()) {
        error = "error writing episodes CSV: " + path;
        return false;
    }
    return true;
}

bool BenchmarkRunner::write_summary_csv(
    const std::string& path,
    const std::vector<AggregatedStrategyMetrics>& summaries,
    std::string& error) {
    std::ofstream ofs(path);
    if (!ofs.is_open()) {
        error = "failed to open summary CSV file for writing: " + path;
        return false;
    }

    ofs << "split,scenario,strategy,episode_count,"
           "net_pnl_mean,net_pnl_median,net_pnl_stddev,net_pnl_ci95,"
           "max_dd_mean,max_dd_median,max_dd_stddev,max_dd_ci95,"
           "sharpe_interval_mean,sharpe_interval_median,sharpe_interval_stddev,sharpe_interval_ci95,"
           "sharpe_episode_mean,sharpe_episode_median,sharpe_episode_stddev,sharpe_episode_ci95,"
           "mean_abs_inv_mean,mean_abs_inv_median,mean_abs_inv_stddev,mean_abs_inv_ci95,"
           "p99_abs_inv_mean,p99_abs_inv_median,p99_abs_inv_stddev,p99_abs_inv_ci95,"
           "as_cost_mean,as_cost_median,as_cost_stddev,as_cost_ci95,"
           "markout_valid_pct_mean,markout_valid_pct_median,markout_valid_pct_stddev,markout_valid_pct_ci95,"
           "fill_count_mean,fill_count_median,fill_count_stddev,fill_count_ci95,"
           "uptime_pct_mean,uptime_pct_median,uptime_pct_stddev,uptime_pct_ci95,"
           "rejection_pct_mean,rejection_pct_median,rejection_pct_stddev,rejection_pct_ci95,"
           "latency_us_mean,latency_us_median,latency_us_stddev,latency_us_ci95\n";

    ofs << std::fixed << std::setprecision(6);
    for (const auto& s : summaries) {
        ofs << s.split_name << ','
            << s.scenario_name << ','
            << s.strategy_name << ','
            << s.net_pnl_ticks.count;
        write_summary_csv_columns(ofs, s.net_pnl_ticks);
        write_summary_csv_columns(ofs, s.max_drawdown_ticks);
        write_summary_csv_columns(ofs, s.sharpe_per_interval);
        write_summary_csv_columns(ofs, s.sharpe_per_episode);
        write_summary_csv_columns(ofs, s.mean_abs_inventory);
        write_summary_csv_columns(ofs, s.p99_abs_inventory);
        write_summary_csv_columns(ofs, s.mean_as_cost_ticks);
        write_summary_csv_columns(ofs, s.markout_validity_pct);
        write_summary_csv_columns(ofs, s.fill_count);
        write_summary_csv_columns(ofs, s.quote_uptime_pct);
        write_summary_csv_columns(ofs, s.rejection_rate_pct);
        write_summary_csv_columns(ofs, s.decision_latency_us);
        ofs << '\n';
    }

    if (!ofs.good()) {
        error = "error writing summary CSV: " + path;
        return false;
    }
    return true;
}

std::string BenchmarkRunner::format_terminal_report(const BenchmarkResult& result) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);

    auto print_split = [&](const std::string& title,
                           const std::vector<AggregatedStrategyMetrics>& list) {
        if (list.empty()) {
            return;
        }
        oss << "\n=== " << title << " ===\n";
        std::string last_scenario;
        for (const auto& s : list) {
            if (s.scenario_name != last_scenario) {
                oss << "\nScenario: " << s.scenario_name
                    << " (n=" << s.net_pnl_ticks.count << ")\n";
                last_scenario = s.scenario_name;
            }
            oss << "  [" << std::setw(20) << std::left << s.strategy_name << std::right << "]"
                << " NetPnL=" << std::setw(8) << s.net_pnl_ticks.mean
                << "+/-" << std::setw(6) << s.net_pnl_ticks.ci95_half_width
                << " (med=" << std::setw(8) << s.net_pnl_ticks.median
                << ", sd=" << std::setw(7) << s.net_pnl_ticks.stddev << ")"
                << " | SharpeEp=" << std::setw(5) << s.sharpe_per_episode.mean
                << " | MaxDD=" << std::setw(8) << s.max_drawdown_ticks.mean
                << " | |Inv|=" << std::setw(5) << s.mean_abs_inventory.mean
                << "/p99=" << std::setw(5) << s.p99_abs_inventory.mean
                << " | AS=" << std::setw(5) << s.mean_as_cost_ticks.mean
                << "(" << std::setw(5) << s.markout_validity_pct.mean << "%)"
                << " | Fills=" << std::setw(5) << s.fill_count.mean
                << " | Up=" << std::setw(5) << s.quote_uptime_pct.mean << "%"
                << " | Rej=" << std::setw(5) << s.rejection_rate_pct.mean << "%"
                << " | Lat=" << std::setw(5) << s.decision_latency_us.mean << "us\n";
        }
    };

    print_split("Calibration Split Summary", result.calibration_summaries);
    print_split("Held-Out Evaluation Split Summary", result.evaluation_summaries);

    oss << "\nTotal benchmark runtime: " << (result.total_wall_time_ms / 1000.0)
        << " s (" << result.episodes.size() << " episodes)\n"
        << "Note: SharpeEp = per-interval Sharpe * sqrt(intervals), where interval = "
        << (result.episodes.empty() ? 0 : result.episodes.front().sharpe_sampling_interval)
        << " steps (no arbitrary calendar annualization).\n";

    return oss.str();
}

}  // namespace yubi
