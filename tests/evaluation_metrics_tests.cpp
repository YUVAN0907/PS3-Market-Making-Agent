#include "evaluation/benchmark.hpp"
#include "evaluation/metrics.hpp"
#include "evaluation/pnl_attribution.hpp"

#include <cmath>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL [line " << line << "]: " << expr << '\n';
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

yubi::TopOfBook make_tob(yubi::PriceTick bid,
                         yubi::PriceTick ask,
                         yubi::Timestamp ts) {
    yubi::TopOfBook tob;
    tob.timestamp = ts;
    tob.has_bid = bid > 0;
    tob.has_ask = ask > 0;
    tob.best_bid = bid;
    tob.best_ask = ask;
    tob.best_bid_qty = bid > 0 ? 10 : 0;
    tob.best_ask_qty = ask > 0 ? 10 : 0;
    return tob;
}

yubi::TradeEvent make_mm_trade(yubi::TradeId id,
                                yubi::Side aggressor,
                                yubi::PriceTick price,
                                yubi::Quantity qty,
                                yubi::Timestamp ts) {
    yubi::TradeEvent t;
    t.trade_id = id;
    t.aggressor_side = aggressor;
    if (aggressor == yubi::Side::Buy) {
        // Counterparty buys from MM (MM sells)
        t.buyer_id = 200;
        t.seller_id = yubi::kMarketMakerTraderId;
        t.buy_order_id = 1000 + id;
        t.sell_order_id = 500 + id;
        t.maker_order_id = t.sell_order_id;
        t.taker_order_id = t.buy_order_id;
    } else {
        // Counterparty sells to MM (MM buys)
        t.buyer_id = yubi::kMarketMakerTraderId;
        t.seller_id = 200;
        t.buy_order_id = 500 + id;
        t.sell_order_id = 1000 + id;
        t.maker_order_id = t.buy_order_id;
        t.taker_order_id = t.sell_order_id;
    }
    t.price = price;
    t.quantity = qty;
    t.timestamp = ts;
    return t;
}

void test_summary_and_zero_trade_edge_cases() {
    const auto empty_sum = yubi::summarize_samples({});
    CHECK(empty_sum.count == 0);
    CHECK(empty_sum.mean == 0.0);
    CHECK(empty_sum.stddev == 0.0);

    const auto single_sum = yubi::summarize_samples({42.0});
    CHECK(single_sum.count == 1);
    CHECK(std::abs(single_sum.mean - 42.0) < 1e-12);
    CHECK(std::abs(single_sum.median - 42.0) < 1e-12);
    CHECK(single_sum.stddev == 0.0);
    CHECK(single_sum.ci95_half_width == 0.0);

    const auto multi_sum = yubi::summarize_samples({10.0, 20.0, 30.0, 40.0});
    CHECK(multi_sum.count == 4);
    CHECK(std::abs(multi_sum.mean - 25.0) < 1e-12);
    CHECK(std::abs(multi_sum.median - 25.0) < 1e-12);
    CHECK(std::abs(multi_sum.stddev - std::sqrt(500.0 / 3.0)) < 1e-10);
    CHECK(multi_sum.ci95_half_width > 0.0);

    // Zero-trade empty episode
    yubi::Ledger ledger(yubi::kMarketMakerTraderId);
    yubi::EpisodeMetricsCollector collector(10, 3, 2, yubi::kMarketMakerTraderId);
    yubi::TopOfBook empty_tob;
    for (int t = 1; t <= 10; ++t) {
        collector.resolve_markouts(t, empty_tob);
        collector.record_step_end(t, empty_tob, ledger);
    }
    yubi::MarketMakerRunStats empty_stats;
    empty_stats.total_steps = 10;
    const auto m = collector.finalize(empty_stats, ledger, empty_tob, 1.0);
    CHECK(m.net_pnl_ticks == 0.0);
    CHECK(m.max_drawdown_ticks == 0.0);
    CHECK(m.fill_count == 0);
    CHECK(m.fill_rate == 0.0);
    CHECK(m.sharpe_ratio_per_interval == 0.0);
    CHECK(m.return_volatility_ticks == 0.0);
    CHECK(m.mean_as_cost_ticks == 0.0);
    CHECK(m.markout_validity_pct == 0.0);
    CHECK(std::isfinite(m.quote_uptime_pct));
}

void test_ledger_reconciliation_drawdown_inventory_and_sharpe() {
    yubi::AccountingConfig acfg;
    acfg.initial_cash_fp = 1000LL * yubi::kMoneyScale;
    acfg.maker_fee_bps = 0;
    acfg.taker_fee_bps = 2;
    yubi::Ledger ledger(yubi::kMarketMakerTraderId, acfg);

    // 4 sampling intervals of 1 step each (interval=1, steps=4)
    // Interval returns designed as: +10, +20, +10, +20
    yubi::EpisodeMetricsCollector collector(4, 2, 1, yubi::kMarketMakerTraderId);
    yubi::MarketMakerRunStats run_stats;
    run_stats.total_steps = 4;
    run_stats.eligible_steps = 4;
    run_stats.two_sided_quoted_steps = 4;

    // Step 1: buy 5@98 when mid=100 (spread capture +2/unit), end mid=100 -> NetPnL = +10
    const auto t1 = make_mm_trade(1, yubi::Side::Sell, 98, 5, 1);
    CHECK(ledger.apply_trade(t1).ok);
    CHECK(ledger.mark_to_market(make_tob(99, 101, 1)));
    collector.record_fill(1, make_tob(99, 101, 1), t1);
    collector.record_submitted_order({1, yubi::kMarketMakerTraderId, yubi::Side::Buy,
                                      yubi::OrderType::Limit, yubi::TimeInForce::GTC, 98, 10, 1});
    collector.record_step_end(1, make_tob(99, 101, 1), ledger);
    run_stats.fill_count += 1;
    run_stats.total_filled_qty += 5;

    // Step 2: mid jumps to 104 (inventory 5 -> unrealized jumps +20 -> NetPnL = +30)
    CHECK(ledger.mark_to_market(make_tob(103, 105, 2)));
    collector.record_step_end(2, make_tob(103, 105, 2), ledger);

    // Step 3: sell 5@106 when mid=104 (realized=+40, NetPnL = +40, interval delta = +10)
    const auto t2 = make_mm_trade(2, yubi::Side::Buy, 106, 5, 3);
    CHECK(ledger.apply_trade(t2).ok);
    CHECK(ledger.mark_to_market(make_tob(103, 105, 3)));
    collector.resolve_markouts(3, make_tob(103, 105, 3));
    collector.record_fill(3, make_tob(103, 105, 3), t2);
    collector.record_step_end(3, make_tob(103, 105, 3), ledger);
    run_stats.fill_count += 1;
    run_stats.total_filled_qty += 5;

    // Step 4: buy 10@104 when mid=106 -> NetPnL = +60 (interval delta = +20)
    const auto t3 = make_mm_trade(3, yubi::Side::Sell, 104, 10, 4);
    CHECK(ledger.apply_trade(t3).ok);
    CHECK(ledger.mark_to_market(make_tob(105, 107, 4)));
    collector.record_step_end(4, make_tob(105, 107, 4), ledger);
    run_stats.fill_count += 1;
    run_stats.total_filled_qty += 10;

    const auto m = collector.finalize(run_stats, ledger, make_tob(105, 107, 4), 4.0);

    // Exact ledger reconciliation
    CHECK(std::abs(m.realized_pnl_ticks - 40.0) < 1e-9);
    CHECK(std::abs(m.unrealized_pnl_ticks - 20.0) < 1e-9);
    CHECK(std::abs(m.net_pnl_ticks - 60.0) < 1e-9);
    CHECK(std::abs(m.spread_capture_ticks - 2.0) < 1e-9);
    CHECK(m.max_drawdown_ticks == 0.0);

    // Inventory stats across steps [5, 5, 0, 10] -> sorted [0, 5, 5, 10]
    CHECK(std::abs(m.mean_abs_inventory - 5.0) < 1e-9);
    CHECK(m.max_abs_inventory == 10);
    CHECK(m.final_inventory == 10);

    // Sharpe across [+10, +20, +10, +20]: mean=15, sd=sqrt(100/3)
    const double expected_sd = std::sqrt(100.0 / 3.0);
    CHECK(m.return_sample_count == 4);
    CHECK(std::abs(m.return_volatility_ticks - expected_sd) < 1e-9);
    CHECK(std::abs(m.sharpe_ratio_per_interval - (15.0 / expected_sd)) < 1e-9);
    CHECK(std::abs(m.sharpe_ratio_per_episode - ((15.0 / expected_sd) * 2.0)) < 1e-9);
    CHECK(std::abs(m.decision_latency_us - 1000.0) < 1e-9);
}

void test_hand_calculated_pnl_attribution() {
    using namespace yubi;
    const auto mid = [](PriceTick p) { return p * kMoneyScale; };
    // Existing inventory earns 2*2=4 carry. Partial buys 2@99 and 1@101
    // plus sell 1@103 produce spread edge 2-1+3=4. Post-fill movement is
    // +4,+2,-2 => favorable 6 and adverse cost 2. One tick fee leaves 12.
    const std::vector<PnlAttributionFill> fills{
        {Side::Buy, 99, 2}, {Side::Buy, 101, 1}, {Side::Sell, 103, 1}};
    const auto a = attribute_pnl_interval(kMarketMakerTraderId, 2,
        mid(100), mid(102), fills, kMoneyScale);
    CHECK(std::abs(a.spread_capture - 4.0) < 1e-12);
    CHECK(std::abs(a.inventory_holding_pnl - 4.0) < 1e-12);
    CHECK(std::abs(a.other_trading_pnl - 6.0) < 1e-12);
    CHECK(std::abs(a.adverse_selection_cost - 2.0) < 1e-12);
    CHECK(std::abs(a.fees_paid - 1.0) < 1e-12);
    CHECK(a.liquidation_cost == 0.0);
    CHECK(std::abs(a.net_pnl() - 11.0) < 1e-12);

    // Zero inventory and zero fills: only rebates contribute; negative fee
    // means a rebate and therefore increases net P&L.
    const auto rebate = attribute_pnl_interval(kMarketMakerTraderId, 0,
        mid(100), mid(110), {}, -2 * kMoneyScale);
    CHECK(rebate.spread_capture == 0.0);
    CHECK(rebate.inventory_holding_pnl == 0.0);
    CHECK(rebate.other_trading_pnl == 0.0);
    CHECK(rebate.adverse_selection_cost == 0.0);
    CHECK(rebate.net_pnl() == 2.0);
}

void test_exact_markout_vs_censored_markouts() {
    yubi::Ledger ledger(yubi::kMarketMakerTraderId);
    yubi::EpisodeMetricsCollector collector(10, 3, 5, yubi::kMarketMakerTraderId);
    yubi::MarketMakerRunStats stats;
    stats.total_steps = 10;

    // Step 2: seller-initiated fill at mid=100 (target_step = 5)
    collector.record_fill(2, make_tob(99, 101, 2), make_mm_trade(1, yubi::Side::Sell, 99, 4, 2));
    // Step 3: buyer-initiated fill at mid=100 (target_step = 6)
    collector.record_fill(3, make_tob(99, 101, 3), make_mm_trade(2, yubi::Side::Buy, 101, 4, 3));
    // Step 9: fill whose target_step = 12 > 10 (censored at end)
    collector.record_fill(9, make_tob(99, 101, 9), make_mm_trade(3, yubi::Side::Buy, 101, 4, 9));

    // Step 5 (exact target for fill 1): two-sided mid=97 -> AS = (-1)*(97 - 100) = +3.0
    collector.resolve_markouts(5, make_tob(96, 98, 5));

    // Step 6 (exact target for fill 2): ONE-SIDED book -> MUST be censored, NOT deferred to step 7!
    collector.resolve_markouts(6, make_tob(120, 0, 6));

    // Step 7: returns to two-sided at 200 -> fill 2 must already be popped & censored!
    collector.resolve_markouts(7, make_tob(199, 201, 7));

    const auto m = collector.finalize(stats, ledger, make_tob(199, 201, 10), 1.0);
    CHECK(m.valid_markout_fills == 1);
    CHECK(m.censored_markout_fills == 2);
    CHECK(std::abs(m.mean_as_cost_ticks - 3.0) < 1e-9);
    CHECK(std::abs(m.markout_validity_pct - (100.0 / 3.0)) < 1e-6);
}

void test_benchmark_runner_reproducibility_and_csv() {
    yubi::SystemConfig base_cfg;
    std::string err;
#ifdef YUBI_SOURCE_DIR
    const std::string base_dir = YUBI_SOURCE_DIR;
#else
    const std::string base_dir = ".";
#endif
    CHECK(yubi::load_config_file(base_dir + "/config/default.conf", base_cfg, err));
    base_cfg.simulation.num_steps = 400;
    base_cfg.evaluation.calibration_seeds = {42, 101};
    base_cfg.evaluation.evaluation_seeds = {1001, 2002};

    std::vector<yubi::NamedScenarioConfig> scenarios;
    yubi::NamedScenarioConfig s_norm{"normal", base_cfg};
    yubi::apply_regime_preset(s_norm.config.simulation, yubi::MarketRegime::Normal);
    yubi::NamedScenarioConfig s_tox{"high_toxicity", base_cfg};
    yubi::apply_regime_preset(s_tox.config.simulation, yubi::MarketRegime::HighToxicity);
    scenarios.push_back(s_norm);
    scenarios.push_back(s_tox);

    yubi::BenchmarkRunner runner(base_cfg, scenarios);
    const auto res1 = runner.run_all();
    const auto res2 = runner.run_all();

    // 2 splits * 2 scenarios * 2 seeds * 3 strategies = 24 episodes
    CHECK(res1.episodes.size() == 24);
    CHECK(res1.episodes.size() == res2.episodes.size());
    for (std::size_t i = 0; i < res1.episodes.size(); ++i) {
        CHECK(res1.episodes[i].strategy_name == res2.episodes[i].strategy_name);
        CHECK(res1.episodes[i].seed == res2.episodes[i].seed);
        CHECK(res1.episodes[i].net_pnl_ticks == res2.episodes[i].net_pnl_ticks);
        CHECK(res1.episodes[i].fill_count == res2.episodes[i].fill_count);
        CHECK(res1.episodes[i].mean_as_cost_ticks == res2.episodes[i].mean_as_cost_ticks);
        CHECK(res1.episodes[i].sharpe_ratio_per_interval ==
              res2.episodes[i].sharpe_ratio_per_interval);
        CHECK(std::abs(res1.episodes[i].pnl_attribution_reconciliation_error) < 0.01);
        CHECK(std::abs(res1.episodes[i].pnl_attribution.net_pnl() -
                       res1.episodes[i].net_pnl_ticks) < 0.01);
    }

    // Calibration-only mode must not execute or include held-out seeds.
    yubi::BenchmarkOptions calibration_only;
    calibration_only.run_calibration_split = true;
    calibration_only.run_evaluation_split = false;
    yubi::BenchmarkRunner cal_runner(base_cfg, scenarios, calibration_only);
    const auto cal_result = cal_runner.run_all();
    CHECK(cal_result.episodes.size() ==
          scenarios.size() * base_cfg.evaluation.calibration_seeds.size() * 3);
    CHECK(cal_result.evaluation_summaries.empty());
    for (const auto& episode : cal_result.episodes) {
        CHECK(episode.split_name == "calibration");
        CHECK(std::find(base_cfg.evaluation.calibration_seeds.begin(),
                         base_cfg.evaluation.calibration_seeds.end(), episode.seed) !=
              base_cfg.evaluation.calibration_seeds.end());
        CHECK(std::find(base_cfg.evaluation.evaluation_seeds.begin(),
                         base_cfg.evaluation.evaluation_seeds.end(), episode.seed) ==
              base_cfg.evaluation.evaluation_seeds.end());
    }

    // Verify CSV generation to temp path
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / "yubi_eval_test";
    std::filesystem::create_directories(tmp_dir);
    const std::string ep_csv = (tmp_dir / "episodes.csv").string();
    const std::string sum_csv = (tmp_dir / "summary.csv").string();
    CHECK(yubi::BenchmarkRunner::write_episodes_csv(ep_csv, res1.episodes, err));

    std::vector<yubi::AggregatedStrategyMetrics> all_sum = res1.calibration_summaries;
    all_sum.insert(all_sum.end(),
                   res1.evaluation_summaries.begin(),
                   res1.evaluation_summaries.end());
    CHECK(yubi::BenchmarkRunner::write_summary_csv(sum_csv, all_sum, err));
    CHECK(std::filesystem::exists(ep_csv));
    CHECK(std::filesystem::exists(sum_csv));
    std::filesystem::remove_all(tmp_dir);
}

}  // namespace

void test_config_inventory_controls_reach_strategy() {
    // Regression test: [strategy] inventory-control weights must change the
    // enhanced strategy's behaviour (they were once silently overridden by
    // zero-valued BenchmarkOptions, so config changes had no effect).
    using namespace yubi;
    SystemConfig base;
    base.simulation.num_steps = 3000;
    base.simulation.seed = 77;
    base.strategy.kind = StrategyKind::EnhancedAdversarial;

    SystemConfig tuned = base;
    tuned.strategy.convex_inventory_penalty_weight = 1.0;
    tuned.strategy.inventory_target_reversion_weight = 0.25;
    tuned.strategy.dynamic_vol_inventory_skew_weight = 0.25;
    tuned.strategy.toxicity_inventory_skew_weight = 0.5;
    tuned.strategy.inventory_size_exponent = 2.0;

    const NamedScenarioConfig sc{"normal", base};
    const BenchmarkRunner plain_runner(base, {sc});
    const BenchmarkRunner tuned_runner(tuned, {NamedScenarioConfig{"normal", tuned}});
    const EpisodeMetrics a = plain_runner.run_episode(
        base, StrategyKind::EnhancedAdversarial, "test", "normal");
    const EpisodeMetrics b = tuned_runner.run_episode(
        tuned, StrategyKind::EnhancedAdversarial, "test", "normal");
    CHECK(a.net_pnl_ticks != b.net_pnl_ticks || a.mean_abs_inventory != b.mean_abs_inventory);

    // Same config twice must be bit-identical (determinism).
    const EpisodeMetrics b2 = tuned_runner.run_episode(
        tuned, StrategyKind::EnhancedAdversarial, "test", "normal");
    CHECK(b.net_pnl_ticks == b2.net_pnl_ticks);
}

int main() {
    test_summary_and_zero_trade_edge_cases();
    test_ledger_reconciliation_drawdown_inventory_and_sharpe();
    test_hand_calculated_pnl_attribution();
    test_exact_markout_vs_censored_markouts();
    test_benchmark_runner_reproducibility_and_csv();
    test_config_inventory_controls_reach_strategy();

    if (g_failures == 0) {
        std::cout << "All evaluation_metrics_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
