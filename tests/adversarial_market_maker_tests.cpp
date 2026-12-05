#include "strategy/adversarial_market_maker.hpp"
#include "strategy/avellaneda_stoikov.hpp"
#include "strategy/market_maker.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iomanip>
#include <iostream>
#include <stdexcept>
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
                         yubi::Timestamp ts = 10) {
    yubi::TopOfBook tob;
    tob.timestamp = ts;
    tob.sequence = 1;
    tob.has_bid = true;
    tob.has_ask = true;
    tob.best_bid = bid;
    tob.best_ask = ask;
    tob.best_bid_qty = 10;
    tob.best_ask_qty = 10;
    return tob;
}

yubi::MarketSignalSnapshot make_signals(double mid,
                                        double micro,
                                        double vol,
                                        double tox_score,
                                        double stress = 0.0,
                                        double tfi = 0.0,
                                        double norm_mom = 0.0) {
    yubi::MarketSignalSnapshot s;
    s.features.has_valid_book = true;
    s.features.midprice_ticks = mid;
    s.features.microprice_ticks = micro;
    s.features.ewma_volatility_ticks = vol;
    s.features.trade_flow_imbalance = tfi;
    s.features.normalized_momentum = norm_mom;
    s.toxicity.toxicity_score = tox_score;
    s.toxicity.book_stress_toxicity = stress;
    return s;
}

void test_adaptive_quoting_sizing_and_withdrawal() {
    yubi::AdversarialStrategyConfig cfg;
    cfg.base_quote_size = 10;
    cfg.gamma = 0.015;
    cfg.kappa = 0.55;
    cfg.toxicity_spread_multiplier = 2.5;
    cfg.stress_spread_multiplier = 1.5;
    cfg.directional_asymmetry_ticks = 2.0;
    cfg.soft_long_limit = 40;
    cfg.soft_short_limit = 40;
    cfg.one_sided_toxicity_threshold = 0.55;
    cfg.toxicity_withdraw_threshold = 0.78;
    cfg.max_volatility_withdraw = 10.0;

    yubi::EnhancedAdversarialMarketMaker mm(cfg);
    const auto tob = make_tob(9995, 10005);

    // 1. Calm zero-inventory baseline
    const auto q_calm = mm.compute_target_quotes(
        tob, 0, make_signals(10000.0, 10000.0, 1.5, 0.05));
    CHECK(q_calm.quote_bid && q_calm.quote_ask);
    CHECK(q_calm.bid_price < q_calm.ask_price);
    CHECK(q_calm.bid_price < tob.best_ask && q_calm.ask_price > tob.best_bid);
    CHECK(q_calm.bid_size >= 8 && q_calm.ask_size >= 8);

    // Optional convex inventory penalty is neutral at q=0 and pushes reservation
    // price farther against large inventory; zero weight preserves baseline.
    auto convex_cfg = cfg;
    convex_cfg.convex_inventory_penalty_weight = 1.0;
    yubi::EnhancedAdversarialMarketMaker convex_mm(convex_cfg);
    const auto base_long = mm.compute_target_quotes(
        tob, 30, make_signals(10000.0, 10000.0, 1.5, 0.05));
    const auto convex_long = convex_mm.compute_target_quotes(
        tob, 30, make_signals(10000.0, 10000.0, 1.5, 0.05));
    const auto convex_zero = convex_mm.compute_target_quotes(
        tob, 0, make_signals(10000.0, 10000.0, 1.5, 0.05));
    CHECK(convex_long.reservation_price_ticks < base_long.reservation_price_ticks);
    CHECK(std::abs(convex_zero.reservation_price_ticks - q_calm.reservation_price_ticks) < 1e-12);
    const auto convex_short = convex_mm.compute_target_quotes(
        tob, -30, make_signals(10000.0, 10000.0, 1.5, 0.05));
    CHECK(convex_short.reservation_price_ticks > q_calm.reservation_price_ticks);

    // Isolated option checks for the remaining inventory-control candidates.
    const auto long_normal = make_signals(10000.0, 10000.0, 2.0, 0.1);
    auto target_cfg = cfg;
    target_cfg.inventory_target_reversion_weight = 0.5;
    yubi::EnhancedAdversarialMarketMaker target_mm(target_cfg);
    const auto no_target_long = mm.compute_target_quotes(tob, 20, long_normal);
    const auto flow_target_long = target_mm.compute_target_quotes(
        tob, 20, make_signals(10000.0, 10002.0, 2.0, 0.1, 0.0, 0.5));
    CHECK(flow_target_long.reservation_price_ticks > no_target_long.reservation_price_ticks);

    auto vol_cfg = cfg;
    vol_cfg.dynamic_vol_inventory_skew_weight = 0.5;
    yubi::EnhancedAdversarialMarketMaker vol_mm(vol_cfg);
    const auto normal_vol_long = mm.compute_target_quotes(tob, 20, long_normal);
    const auto dynamic_vol_long = vol_mm.compute_target_quotes(
        tob, 20, make_signals(10000.0, 10000.0, 4.0, 0.1));
    CHECK(dynamic_vol_long.reservation_price_ticks < normal_vol_long.reservation_price_ticks);

    auto toxicity_cfg = cfg;
    toxicity_cfg.toxicity_inventory_skew_weight = 1.0;
    yubi::EnhancedAdversarialMarketMaker toxicity_mm(toxicity_cfg);
    const auto toxic_long = toxicity_mm.compute_target_quotes(
        tob, 20, make_signals(10000.0, 10000.0, 2.0, 0.6));
    const auto calm_long = mm.compute_target_quotes(
        tob, 20, make_signals(10000.0, 10000.0, 2.0, 0.1));
    CHECK(toxic_long.reservation_price_ticks < calm_long.reservation_price_ticks);

    auto size_cfg = cfg;
    size_cfg.inventory_size_exponent = 2.0;
    yubi::EnhancedAdversarialMarketMaker size_mm(size_cfg);
    const auto linear_size = mm.compute_target_quotes(tob, 20, long_normal);
    const auto convex_size = size_mm.compute_target_quotes(tob, 20, long_normal);
    CHECK(convex_size.bid_size < linear_size.bid_size);

    auto asymmetric_cfg = cfg;
    asymmetric_cfg.convex_long_penalty_weight = 1.0;
    yubi::EnhancedAdversarialMarketMaker asymmetric_mm(asymmetric_cfg);
    const auto asym_long = asymmetric_mm.compute_target_quotes(tob, 20, long_normal);
    const auto asym_short = asymmetric_mm.compute_target_quotes(tob, -20, long_normal);
    CHECK(asym_long.reservation_price_ticks < calm_long.reservation_price_ticks);
    CHECK(std::abs(asym_short.reservation_price_ticks -
                   mm.compute_target_quotes(tob, -20, long_normal).reservation_price_ticks) < 1e-12);

    // 2. High toxicity widens spread, shrinks size, and asymmetrically widens exposed side
    const auto q_tox_buy = mm.compute_target_quotes(
        tob, 0, make_signals(10000.0, 10000.0, 1.5, 0.50, 0.40, 0.80, 0.50));
    CHECK(q_tox_buy.quote_bid && q_tox_buy.quote_ask);
    CHECK(q_tox_buy.bid_half_spread_ticks > q_calm.bid_half_spread_ticks);
    CHECK(q_tox_buy.ask_half_spread_ticks > q_tox_buy.bid_half_spread_ticks);
    CHECK(q_tox_buy.bid_size < q_calm.bid_size);
    CHECK(q_tox_buy.ask_size < q_calm.ask_size);

    // 3. Elevated volatility widens spread
    const auto q_hvol = mm.compute_target_quotes(
        tob, 0, make_signals(10000.0, 10000.0, 4.5, 0.10));
    CHECK(q_hvol.bid_half_spread_ticks > q_calm.bid_half_spread_ticks);

    // 4. Inventory taper and one-sided quoting at soft limit (never aggressively crossing spread)
    const auto q_long_taper = mm.compute_target_quotes(
        tob, 30, make_signals(10000.0, 10000.0, 1.5, 0.05));
    CHECK(q_long_taper.quote_bid && q_long_taper.quote_ask);
    CHECK(q_long_taper.bid_size < q_long_taper.ask_size);
    CHECK(q_long_taper.ask_price > tob.best_bid);

    const auto q_long_stop = mm.compute_target_quotes(
        tob, 40, make_signals(10000.0, 10000.0, 1.5, 0.05));
    CHECK(!q_long_stop.quote_bid && q_long_stop.quote_ask);
    CHECK(q_long_stop.ask_price > tob.best_bid);

    const auto q_short_stop = mm.compute_target_quotes(
        tob, -40, make_signals(10000.0, 10000.0, 1.5, 0.05));
    CHECK(q_short_stop.quote_bid && !q_short_stop.quote_ask);
    CHECK(q_short_stop.bid_price < tob.best_ask);

    // 5. Directional toxic surge withdraws exposed Ask side
    const auto q_one_sided_tox = mm.compute_target_quotes(
        tob, 0, make_signals(10000.0, 10000.0, 2.0, 0.65, 0.2, 0.85, 1.5));
    CHECK(q_one_sided_tox.quote_bid && !q_one_sided_tox.quote_ask);

    // 6. Extreme toxicity or extreme volatility withdraws both quotes
    const auto q_withdraw_tox = mm.compute_target_quotes(
        tob, 0, make_signals(10000.0, 10000.0, 1.5, 0.80));
    CHECK(!q_withdraw_tox.quote_bid && !q_withdraw_tox.quote_ask);
    CHECK(q_withdraw_tox.withdrawn_due_to_toxicity);

    const auto q_withdraw_vol = mm.compute_target_quotes(
        tob, 0, make_signals(10000.0, 10000.0, 10.5, 0.10));
    CHECK(!q_withdraw_vol.quote_bid && !q_withdraw_vol.quote_ask);
    CHECK(q_withdraw_vol.withdrawn_due_to_toxicity);

    // 7. Invalid config throws std::invalid_argument
    bool threw = false;
    try {
        auto bad = cfg;
        bad.soft_long_limit = 0;
        yubi::EnhancedAdversarialMarketMaker bad_mm(bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_order_management_and_determinism() {
    yubi::SystemConfig cfg;
    cfg.simulation.seed = 42;
    cfg.simulation.num_steps = 400;

    auto run_once = [&]() {
        yubi::MarketSimulator sim(cfg, false);
        yubi::RiskGuard guard(cfg.risk, yubi::kMarketMakerTraderId);
        yubi::Ledger ledger(yubi::kMarketMakerTraderId, cfg.accounting);
        auto acfg = yubi::AdversarialStrategyConfig::from_system_config(cfg);
        yubi::EnhancedAdversarialMarketMaker mm(acfg);
        const auto stats = mm.run_simulation(sim, guard, ledger, cfg.simulation.num_steps);
        CHECK(sim.book().check_invariants());
        CHECK(std::abs(ledger.inventory()) <= cfg.risk.max_long_inventory);
        return stats;
    };

    const auto s1 = run_once();
    const auto s2 = run_once();
    CHECK(s1.fill_count == s2.fill_count);
    CHECK(s1.total_filled_qty == s2.total_filled_qty);
    CHECK(s1.net_pnl_fp == s2.net_pnl_fp);
    CHECK(s1.final_inventory == s2.final_inventory);
    CHECK(s1.two_sided_quoted_steps == s2.two_sided_quoted_steps);
    CHECK(s1.orders_rejected == 0);
}

struct PendingExactMarkout {
    std::int64_t target_step = 0;
    int trade_sign = 0;
    double fill_mid = 0.0;
    yubi::Quantity qty = 0;
};

struct EpisodeMetrics {
    double net_pnl_ticks = 0.0;
    double max_drawdown_ticks = 0.0;
    double mean_abs_inv = 0.0;
    double p99_abs_inv = 0.0;
    double max_abs_inv = 0.0;
    double mean_as_cost_ticks = 0.0;
    double valid_markout_pct = 0.0;
    std::uint64_t fill_count = 0;
    std::uint64_t valid_markouts = 0;
    std::uint64_t censored_markouts = 0;
    double quote_uptime_pct = 0.0;
    double rejection_rate_pct = 0.0;
};

template <typename StepFn>
EpisodeMetrics run_exact_markout_episode(const yubi::SystemConfig& base_cfg,
                                         yubi::MarketRegime regime,
                                         std::uint64_t seed,
                                         std::int64_t num_steps,
                                         StepFn&& step_fn) {
    yubi::SystemConfig cfg = base_cfg;
    cfg.simulation.seed = seed;
    cfg.simulation.num_steps = num_steps;
    yubi::apply_regime_preset(cfg.simulation, regime);

    yubi::MarketSimulator sim(cfg, false);
    yubi::RiskGuard guard(cfg.risk, yubi::kMarketMakerTraderId);
    yubi::Ledger ledger(yubi::kMarketMakerTraderId, cfg.accounting);

    yubi::MarketMakerRunStats run_stats;
    std::vector<yubi::Quantity> abs_inv_history;
    abs_inv_history.reserve(static_cast<std::size_t>(num_steps));

    std::deque<PendingExactMarkout> pending_markouts;
    double weighted_as_sum = 0.0;
    yubi::Quantity valid_as_qty = 0;
    std::uint64_t valid_markouts = 0;
    std::uint64_t censored_markouts = 0;
    const std::int64_t horizon = cfg.evaluation.markout_horizon_steps;

    for (std::int64_t t = 1; t <= num_steps; ++t) {
        const yubi::TopOfBook pre_tob = sim.observable_top_of_book();
        const yubi::StepResult step_res = sim.step();

        // Exact fixed-horizon markout resolution: resolve ONLY at exact t == target_step
        // when book is two-sided; otherwise mark as censored and pop immediately.
        while (!pending_markouts.empty() && pending_markouts.front().target_step <= t) {
            const PendingExactMarkout pm = pending_markouts.front();
            pending_markouts.pop_front();
            if (pm.target_step == t && step_res.top_of_book.is_two_sided()) {
                const double cur_mid = step_res.top_of_book.midprice_ticks();
                const double as_cost =
                    static_cast<double>(pm.trade_sign) * (cur_mid - pm.fill_mid);
                weighted_as_sum += as_cost * static_cast<double>(pm.qty);
                valid_as_qty += pm.qty;
                ++valid_markouts;
            } else {
                ++censored_markouts;
            }
        }

        step_fn(sim, guard, ledger, pre_tob, step_res, t, horizon,
                pending_markouts, run_stats, censored_markouts);

        if (step_res.top_of_book.is_two_sided()) {
            (void)ledger.mark_to_market(step_res.top_of_book);
        }
        abs_inv_history.push_back(std::abs(ledger.inventory()));
    }

    // Fills whose t + horizon exceeds num_steps are censored by end of horizon
    censored_markouts += pending_markouts.size();

    CHECK(sim.book().check_invariants());
    const yubi::TopOfBook final_tob = sim.observable_top_of_book();
    yubi::MoneyFp mark_fp = 0;
    if (final_tob.is_two_sided()) {
        mark_fp = final_tob.midprice_fp();
        CHECK(ledger.check_invariants(mark_fp));
    } else if (ledger.last_mark_midprice_fp().has_value()) {
        mark_fp = *ledger.last_mark_midprice_fp();
        CHECK(ledger.check_invariants(mark_fp));
    }

    double sum_abs_inv = 0.0;
    yubi::Quantity max_abs_inv = 0;
    for (yubi::Quantity q : abs_inv_history) {
        sum_abs_inv += static_cast<double>(q);
        if (q > max_abs_inv) {
            max_abs_inv = q;
        }
    }
    std::sort(abs_inv_history.begin(), abs_inv_history.end());
    const std::size_t p99_idx =
        abs_inv_history.empty() ? 0 : ((abs_inv_history.size() - 1) * 99) / 100;

    EpisodeMetrics m;
    m.net_pnl_ticks =
        (mark_fp > 0)
            ? yubi::money_fp_to_tick_units(
                  ledger.try_net_pnl_fp(mark_fp).value_or(ledger.net_realized_pnl_fp()))
            : yubi::money_fp_to_tick_units(ledger.net_realized_pnl_fp());
    m.max_drawdown_ticks = yubi::money_fp_to_tick_units(ledger.max_drawdown_fp());
    m.mean_abs_inv =
        abs_inv_history.empty() ? 0.0
                                : sum_abs_inv / static_cast<double>(abs_inv_history.size());
    m.p99_abs_inv = abs_inv_history.empty() ? 0.0 : static_cast<double>(abs_inv_history[p99_idx]);
    m.max_abs_inv = static_cast<double>(max_abs_inv);
    m.mean_as_cost_ticks =
        (valid_as_qty > 0) ? (weighted_as_sum / static_cast<double>(valid_as_qty)) : 0.0;
    m.fill_count = run_stats.fill_count;
    m.valid_markouts = valid_markouts;
    m.censored_markouts = censored_markouts;
    const std::uint64_t total_markouts = valid_markouts + censored_markouts;
    m.valid_markout_pct =
        (total_markouts > 0)
            ? (100.0 * static_cast<double>(valid_markouts) / static_cast<double>(total_markouts))
            : 0.0;
    m.quote_uptime_pct = run_stats.quote_uptime_pct();
    m.rejection_rate_pct =
        (run_stats.orders_proposed > 0)
            ? (100.0 * static_cast<double>(run_stats.orders_rejected) /
               static_cast<double>(run_stats.orders_proposed))
            : 0.0;
    return m;
}

template <typename StrategyT>
EpisodeMetrics eval_strategy(const yubi::SystemConfig& base_cfg,
                             yubi::MarketRegime regime,
                             std::uint64_t seed,
                             std::int64_t num_steps,
                             StrategyT strategy) {
    return run_exact_markout_episode(
        base_cfg, regime, seed, num_steps,
        [&](yubi::MarketSimulator& sim,
            yubi::RiskGuard& guard,
            yubi::Ledger& ledger,
            const yubi::TopOfBook& pre_tob,
            const yubi::StepResult& step_res,
            std::int64_t t,
            std::int64_t horizon,
            std::deque<PendingExactMarkout>& pending_markouts,
            yubi::MarketMakerRunStats& run_stats,
            std::uint64_t& censored_markouts) {
            for (const yubi::TradeEvent& trade : step_res.trades) {
                if (trade.buyer_id == yubi::kMarketMakerTraderId ||
                    trade.seller_id == yubi::kMarketMakerTraderId) {
                    if (ledger.apply_trade(trade).ok) {
                        strategy.on_trade(trade);
                        ++run_stats.fill_count;
                        run_stats.total_filled_qty += trade.quantity;
                        if (pre_tob.is_two_sided()) {
                            const int sign =
                                (trade.aggressor_side == yubi::Side::Buy) ? 1 : -1;
                            pending_markouts.push_back(PendingExactMarkout{
                                t + horizon, sign, pre_tob.midprice_ticks(), trade.quantity});
                        } else {
                            ++censored_markouts;
                        }
                    }
                }
            }
            for (const auto& ack : step_res.cancellations) {
                if (ack.trader_id == yubi::kMarketMakerTraderId) {
                    strategy.on_cancel_acknowledged(ack.order_id);
                }
            }
            if constexpr (std::is_same_v<StrategyT, yubi::EnhancedAdversarialMarketMaker>) {
                (void)strategy.step_with_simulator(
                    sim, guard, ledger, step_res.trades, step_res.cancellations, &run_stats);
            } else {
                (void)strategy.step_with_simulator(sim, guard, ledger, &run_stats);
            }
        });
}

EpisodeMetrics average_metrics(const std::vector<EpisodeMetrics>& list) {
    EpisodeMetrics avg;
    if (list.empty()) {
        return avg;
    }
    const double n = static_cast<double>(list.size());
    for (const auto& m : list) {
        avg.net_pnl_ticks += m.net_pnl_ticks / n;
        avg.max_drawdown_ticks += m.max_drawdown_ticks / n;
        avg.mean_abs_inv += m.mean_abs_inv / n;
        avg.p99_abs_inv += m.p99_abs_inv / n;
        avg.max_abs_inv += m.max_abs_inv / n;
        avg.mean_as_cost_ticks += m.mean_as_cost_ticks / n;
        avg.valid_markout_pct += m.valid_markout_pct / n;
        avg.fill_count += m.fill_count;
        avg.valid_markouts += m.valid_markouts;
        avg.censored_markouts += m.censored_markouts;
        avg.quote_uptime_pct += m.quote_uptime_pct / n;
        avg.rejection_rate_pct += m.rejection_rate_pct / n;
    }
    avg.fill_count = static_cast<std::uint64_t>(std::llround(static_cast<double>(avg.fill_count) / n));
    return avg;
}

void print_row(const std::string& name, const EpisodeMetrics& m) {
    std::cout << "  [" << std::setw(19) << std::left << name << std::right << "]"
              << " NetPnL=" << std::setw(8) << m.net_pnl_ticks
              << " | MaxDD=" << std::setw(8) << m.max_drawdown_ticks
              << " | |Inv|(m/p99/x)=" << std::setw(5) << m.mean_abs_inv << "/"
              << std::setw(5) << m.p99_abs_inv << "/" << std::setw(5) << m.max_abs_inv
              << " | AS=" << std::setw(6) << m.mean_as_cost_ticks
              << " (" << std::setw(5) << m.valid_markout_pct << "%)"
              << " | Fills=" << std::setw(4) << m.fill_count
              << " | Up=" << std::setw(5) << m.quote_uptime_pct << "%"
              << " | Rej=" << std::setw(5) << m.rejection_rate_pct << "%\n";
}

void test_three_strategy_benchmark() {
    yubi::SystemConfig base_cfg;
    std::string err;
#ifdef YUBI_SOURCE_DIR
    const std::string base_dir = YUBI_SOURCE_DIR;
#else
    const std::string base_dir = ".";
#endif
    CHECK(yubi::load_config_file(base_dir + "/config/default.conf", base_cfg, err));

    const std::vector<yubi::MarketRegime> regimes{
        yubi::MarketRegime::Normal,
        yubi::MarketRegime::HighVolatility,
        yubi::MarketRegime::HighToxicity,
        yubi::MarketRegime::CombinedAdversarial,
    };
    constexpr std::int64_t kSteps = 3000;

    auto run_seed_set = [&](const std::string& label,
                            const std::vector<std::uint64_t>& seeds) {
        std::cout << "\n=== " << label << " (seeds=" << seeds.size()
                  << ", steps=" << kSteps << ", exact_markout_H="
                  << base_cfg.evaluation.markout_horizon_steps << ") ===\n";

        for (yubi::MarketRegime regime : regimes) {
            std::vector<EpisodeMetrics> fs_list, as_list, enh_list;
            for (std::uint64_t seed : seeds) {
                fs_list.push_back(eval_strategy(
                    base_cfg, regime, seed, kSteps,
                    yubi::FixedSpreadMarketMaker(
                        yubi::FixedSpreadConfig::from_strategy_config(base_cfg.strategy))));

                auto as_cfg = yubi::AvellanedaStoikovConfig::from_strategy_config(
                    base_cfg.strategy, yubi::kMarketMakerTraderId,
                    base_cfg.simulation.base_volatility);
                as_cfg.gamma = 0.015;
                as_cfg.kappa = 0.55;
                as_cfg.passive_only = true;
                as_list.push_back(eval_strategy(
                    base_cfg, regime, seed, kSteps,
                    yubi::AvellanedaStoikovMarketMaker(as_cfg)));

                auto enh_cfg = yubi::AdversarialStrategyConfig::from_system_config(base_cfg);
                enh_list.push_back(eval_strategy(
                    base_cfg, regime, seed, kSteps,
                    yubi::EnhancedAdversarialMarketMaker(enh_cfg)));
            }

            const auto fs_avg = average_metrics(fs_list);
            const auto as_avg = average_metrics(as_list);
            const auto enh_avg = average_metrics(enh_list);

            CHECK(enh_avg.max_abs_inv <= static_cast<double>(base_cfg.risk.max_long_inventory));
            CHECK(enh_avg.rejection_rate_pct < 5.0);

            std::cout << "\nScenario: " << yubi::to_string(regime) << '\n';
            print_row("FixedSpread", fs_avg);
            print_row("AvellanedaStoikov", as_avg);
            print_row("EnhancedAdversarial", enh_avg);
        }
    };

    std::cout << std::fixed << std::setprecision(2);
    run_seed_set("Training/Calibration Seeds", base_cfg.evaluation.calibration_seeds);
    run_seed_set("Held-Out Evaluation Seeds", base_cfg.evaluation.evaluation_seeds);
}

}  // namespace

int main() {
    test_adaptive_quoting_sizing_and_withdrawal();
    test_order_management_and_determinism();
    test_three_strategy_benchmark();

    if (g_failures == 0) {
        std::cout << "\nAll adversarial_market_maker_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
