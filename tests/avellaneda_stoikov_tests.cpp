#include "strategy/avellaneda_stoikov.hpp"
#include "strategy/market_maker.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iomanip>
#include <iostream>
#include <limits>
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

void test_reservation_price_and_spread_equations() {
    yubi::AvellanedaStoikovConfig cfg;
    cfg.gamma = 0.1;
    cfg.kappa = 1.0;
    cfg.horizon_tau = 1.0;
    cfg.initial_volatility = 2.0;
    cfg.ewma_lambda = 0.94;
    cfg.quote_size = 5;

    yubi::AvellanedaStoikovMarketMaker mm(cfg);
    const auto tob = make_tob(9999, 10001);  // mid = 10000.0

    // Expected delta = (1/0.1)*ln(1 + 0.1/1.0) + 0.5 * 0.1 * 4.0 * 1.0
    const double expected_delta =
        (1.0 / 0.1) * std::log(1.0 + 0.1 / 1.0) + 0.5 * 0.1 * 4.0 * 1.0;

    // 1. Zero inventory: symmetric around midprice
    const auto q0 = mm.compute_target_quotes(tob, 0);
    CHECK(q0.target.valid);
    CHECK(std::abs(q0.reservation_price_ticks - 10000.0) < 1e-12);
    CHECK(std::abs(q0.half_spread_ticks - expected_delta) < 1e-12);
    CHECK(q0.target.bid_price == yubi::floor_to_tick(10000.0 - expected_delta));
    CHECK(q0.target.ask_price == yubi::ceil_to_tick(10000.0 + expected_delta));
    CHECK(q0.target.bid_price < q0.target.ask_price);

    // 2. Positive inventory (q = +10): r shifts DOWN by 10 * 0.1 * 4.0 * 1.0 = 4.0
    const auto q_long = mm.compute_target_quotes(tob, 10);
    CHECK(q_long.target.valid);
    CHECK(std::abs(q_long.reservation_price_ticks - 9996.0) < 1e-12);
    CHECK(q_long.target.bid_price < q0.target.bid_price);
    CHECK(q_long.target.ask_price < q0.target.ask_price);
    CHECK(q_long.target.bid_price < q_long.target.ask_price);

    // 3. Negative inventory (q = -10): r shifts UP by +4.0
    const auto q_short = mm.compute_target_quotes(tob, -10);
    CHECK(q_short.target.valid);
    CHECK(std::abs(q_short.reservation_price_ticks - 10004.0) < 1e-12);
    CHECK(q_short.target.bid_price > q0.target.bid_price);
    CHECK(q_short.target.ask_price > q0.target.ask_price);
    CHECK(q_short.target.bid_price < q_short.target.ask_price);

    // 4. passive_only prevents crossing opposing BBO even under heavy inventory skew
    auto passive_cfg = cfg;
    passive_cfg.passive_only = true;
    yubi::AvellanedaStoikovMarketMaker mm_passive(passive_cfg);
    const auto q_passive_skew = mm_passive.compute_target_quotes(tob, 50);
    CHECK(q_passive_skew.target.valid);
    CHECK(q_passive_skew.target.bid_price < tob.best_ask);
    CHECK(q_passive_skew.target.ask_price > tob.best_bid);
    CHECK(q_passive_skew.target.bid_price < q_passive_skew.target.ask_price);
}

void test_ewma_volatility_and_safety_boundaries() {
    yubi::AvellanedaStoikovConfig cfg;
    cfg.gamma = 0.05;
    cfg.kappa = 1.5;
    cfg.horizon_tau = 1.0;
    cfg.ewma_lambda = 0.80;
    cfg.initial_volatility = 1.0;
    cfg.min_volatility = 0.25;
    cfg.max_volatility = 20.0;
    cfg.max_half_spread_ticks = 50;

    yubi::AvellanedaStoikovMarketMaker mm(cfg);
    CHECK(std::abs(mm.current_volatility() - 1.0) < 1e-12);

    // First observation sets anchor without changing variance yet
    mm.observe_market(make_tob(9999, 10001, 1));  // mid = 10000
    CHECK(std::abs(mm.current_volatility() - 1.0) < 1e-12);

    // Invalid/crossed observations are ignored safely
    yubi::TopOfBook empty_tob;
    mm.observe_market(empty_tob);
    mm.observe_market(make_tob(10005, 10005, 2));
    CHECK(std::abs(mm.current_volatility() - 1.0) < 1e-12);

    // Midprice jumps by +10 ticks -> ewma_var = 0.8 * 1 + 0.2 * 100 = 20.8
    mm.observe_market(make_tob(10009, 10011, 3));  // mid = 10010
    const double expected_var = 0.80 * 1.0 + 0.20 * 100.0;
    CHECK(std::abs(mm.current_variance() - expected_var) < 1e-12);

    const auto q_high_vol = mm.compute_target_quotes(make_tob(10009, 10011, 3), 0);
    CHECK(q_high_vol.half_spread_ticks > 1.0);

    // Extreme move clamps volatility cleanly at max_volatility without NaN/Inf
    mm.observe_market(make_tob(50000, 50002, 4));
    CHECK(std::isfinite(mm.current_volatility()));
    CHECK(mm.current_volatility() <= cfg.max_volatility + 1e-12);

    const auto q_extreme = mm.compute_target_quotes(make_tob(50000, 50002, 4), 1000);
    CHECK(q_extreme.target.valid);
    CHECK(q_extreme.target.bid_price >= 1);
    CHECK(q_extreme.target.bid_price < q_extreme.target.ask_price);

    // Empty / one-sided / crossed book produces invalid quote target
    CHECK(!mm.compute_target_quotes(empty_tob, 0).target.valid);
    CHECK(!mm.compute_target_quotes(make_tob(1000, 1000), 0).target.valid);

    // Invalid parameters throw std::invalid_argument
    bool threw = false;
    try {
        yubi::AvellanedaStoikovConfig bad = cfg;
        bad.ewma_lambda = 1.0;
        yubi::AvellanedaStoikovMarketMaker bad_mm(bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        yubi::AvellanedaStoikovConfig bad = cfg;
        bad.gamma = 0.0;
        yubi::AvellanedaStoikovMarketMaker bad_mm(bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_zero_volatility_horizon_and_extreme_inventory_examples() {
    yubi::AvellanedaStoikovConfig cfg;
    cfg.gamma = 0.2;
    cfg.kappa = 2.0;
    cfg.horizon_tau = 3.0;
    cfg.initial_volatility = 0.0;
    cfg.min_volatility = 0.0;
    cfg.max_volatility = 5.0;
    cfg.max_half_spread_ticks = 100;
    yubi::AvellanedaStoikovMarketMaker mm(cfg);
    const auto tob = make_tob(999, 1001);  // S=1000 ticks
    const double zero_vol_delta = std::log1p(0.2 / 2.0) / 0.2;
    const auto flat = mm.compute_target_quotes(tob, 0);
    CHECK(std::abs(flat.reservation_price_ticks - 1000.0) < 1e-12);
    CHECK(std::abs(flat.half_spread_ticks - zero_vol_delta) < 1e-12);
    CHECK(std::abs(flat.volatility_ticks) < 1e-12);

    // With sigma=2 ticks/sqrt(step), q=+3, gamma=.2/tick, tau=3 steps:
    // r=1000 - 3*.2*4*3 = 992.8 ticks. Doubling tau doubles the skew.
    cfg.initial_volatility = 2.0;
    yubi::AvellanedaStoikovMarketMaker with_vol(cfg);
    const auto long_q = with_vol.compute_target_quotes(tob, 3);
    CHECK(std::abs(long_q.reservation_price_ticks - 992.8) < 1e-12);
    with_vol.set_remaining_horizon(6.0);
    const auto longer = with_vol.compute_target_quotes(tob, 3);
    CHECK(std::abs(longer.reservation_price_ticks - 985.6) < 1e-12);
    const auto short_q = with_vol.compute_target_quotes(tob, -3);
    CHECK(std::abs(short_q.reservation_price_ticks - 1014.4) < 1e-12);

    // Extreme volatility is bounded by configured sigma_max before squaring.
    with_vol.observe_market(make_tob(999, 1001, 1));
    with_vol.observe_market(make_tob(10999, 11001, 2));
    CHECK(std::abs(with_vol.current_volatility() - cfg.max_volatility) < 1e-12);
}

void test_risk_integration_and_determinism() {
    yubi::SystemConfig cfg;
    cfg.simulation.seed = 12345;
    cfg.simulation.num_steps = 500;
    cfg.strategy.gamma = 0.05;
    cfg.strategy.kappa = 1.5;
    cfg.strategy.horizon_tau = 1.0;

    auto run_once = [&]() {
        yubi::MarketSimulator sim(cfg, false);
        yubi::RiskGuard guard(cfg.risk, yubi::kMarketMakerTraderId);
        yubi::Ledger ledger(yubi::kMarketMakerTraderId, cfg.accounting);
        yubi::AvellanedaStoikovMarketMaker mm(
            yubi::AvellanedaStoikovConfig::from_strategy_config(cfg.strategy));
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
}

struct PendingMarkout {
    std::int64_t target_step = 0;
    int trade_sign = 0;  // +1 buyer-initiated, -1 seller-initiated
    double fill_mid = 0.0;
    yubi::Quantity qty = 0;
};

struct BenchmarkMetrics {
    std::string strategy_name;
    double net_pnl_ticks = 0.0;
    double realized_pnl_ticks = 0.0;
    double unrealized_pnl_ticks = 0.0;
    double max_drawdown_ticks = 0.0;
    std::uint64_t fill_count = 0;
    double mean_abs_inventory = 0.0;
    yubi::Quantity p99_abs_inventory = 0;
    yubi::Quantity max_abs_inventory = 0;
    double mean_as_cost_ticks = 0.0;
    double quote_uptime_pct = 0.0;
};

template <typename StrategyT>
BenchmarkMetrics run_benchmark_episode(const yubi::SystemConfig& base_cfg,
                                       yubi::MarketRegime regime,
                                       std::uint64_t seed,
                                       std::int64_t num_steps,
                                       const std::string& label,
                                       StrategyT strategy) {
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

    std::deque<PendingMarkout> pending_markouts;
    double weighted_as_sum = 0.0;
    yubi::Quantity as_total_qty = 0;
    const std::int64_t markout_horizon = cfg.evaluation.markout_horizon_steps;

    for (std::int64_t t = 1; t <= num_steps; ++t) {
        const yubi::TopOfBook pre_tob = sim.observable_top_of_book();
        const yubi::StepResult step_res = sim.step();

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
                        pending_markouts.push_back(PendingMarkout{
                            t + markout_horizon,
                            sign,
                            pre_tob.midprice_ticks(),
                            trade.quantity,
                        });
                    }
                }
            }
        }
        for (const auto& ack : step_res.cancellations) {
            if (ack.trader_id == yubi::kMarketMakerTraderId) {
                strategy.on_cancel_acknowledged(ack.order_id);
            }
        }
        if (step_res.top_of_book.is_two_sided()) {
            (void)ledger.mark_to_market(step_res.top_of_book);

            const double cur_mid = step_res.top_of_book.midprice_ticks();
            while (!pending_markouts.empty() &&
                   pending_markouts.front().target_step <= t) {
                const PendingMarkout& pm = pending_markouts.front();
                const double as_cost =
                    static_cast<double>(pm.trade_sign) * (cur_mid - pm.fill_mid);
                weighted_as_sum += as_cost * static_cast<double>(pm.qty);
                as_total_qty += pm.qty;
                pending_markouts.pop_front();
            }
        }

        (void)strategy.step_with_simulator(sim, guard, ledger, &run_stats);
        abs_inv_history.push_back(std::abs(ledger.inventory()));
    }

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

    BenchmarkMetrics m;
    m.strategy_name = label;
    m.realized_pnl_ticks = yubi::money_fp_to_tick_units(ledger.realized_pnl_fp());
    m.unrealized_pnl_ticks =
        (mark_fp > 0) ? yubi::money_fp_to_tick_units(
                            ledger.try_unrealized_pnl_fp(mark_fp).value_or(0))
                      : 0.0;
    m.net_pnl_ticks =
        (mark_fp > 0)
            ? yubi::money_fp_to_tick_units(
                  ledger.try_net_pnl_fp(mark_fp).value_or(ledger.net_realized_pnl_fp()))
            : yubi::money_fp_to_tick_units(ledger.net_realized_pnl_fp());
    m.max_drawdown_ticks = yubi::money_fp_to_tick_units(ledger.max_drawdown_fp());
    m.fill_count = run_stats.fill_count;
    m.mean_abs_inventory =
        abs_inv_history.empty() ? 0.0
                                : sum_abs_inv / static_cast<double>(abs_inv_history.size());
    m.p99_abs_inventory = abs_inv_history.empty() ? 0 : abs_inv_history[p99_idx];
    m.max_abs_inventory = max_abs_inv;
    m.mean_as_cost_ticks =
        (as_total_qty > 0) ? (weighted_as_sum / static_cast<double>(as_total_qty)) : 0.0;
    m.quote_uptime_pct = run_stats.quote_uptime_pct();
    return m;
}

void test_benchmark_fixed_vs_avellaneda_stoikov() {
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

    constexpr std::uint64_t kSeed = 1001;
    constexpr std::int64_t kSteps = 3000;

    std::cout << std::fixed << std::setprecision(2);
    std::cout << "\n=== Step 8 Benchmark: FixedSpread vs AvellanedaStoikov (seed="
              << kSeed << ", steps=" << kSteps << ") ===\n";

    for (yubi::MarketRegime regime : regimes) {
        const auto fs_metrics = run_benchmark_episode(
            base_cfg, regime, kSeed, kSteps, "FixedSpread",
            yubi::FixedSpreadMarketMaker(
                yubi::FixedSpreadConfig::from_strategy_config(base_cfg.strategy)));

        auto as_cfg = yubi::AvellanedaStoikovConfig::from_strategy_config(
            base_cfg.strategy, yubi::kMarketMakerTraderId,
            base_cfg.simulation.base_volatility);
        as_cfg.gamma = 0.015;
        as_cfg.kappa = 0.55;
        as_cfg.passive_only = true;

        const auto as_metrics = run_benchmark_episode(
            base_cfg, regime, kSeed, kSteps, "AvellanedaStoikov",
            yubi::AvellanedaStoikovMarketMaker(as_cfg));

        CHECK(fs_metrics.max_abs_inventory <= base_cfg.risk.max_long_inventory);
        CHECK(as_metrics.max_abs_inventory <= base_cfg.risk.max_long_inventory);
        CHECK(as_metrics.fill_count > 0);
        CHECK(as_metrics.quote_uptime_pct > 0.0);

        std::cout << "\nScenario: " << yubi::to_string(regime) << '\n';
        for (const auto& m : {fs_metrics, as_metrics}) {
            std::cout << "  [" << std::setw(17) << std::left << m.strategy_name << std::right
                      << "] NetPnL=" << std::setw(9) << m.net_pnl_ticks
                      << " (Real=" << std::setw(8) << m.realized_pnl_ticks
                      << ", Unreal=" << std::setw(7) << m.unrealized_pnl_ticks << ")"
                      << " | MaxDD=" << std::setw(8) << m.max_drawdown_ticks
                      << " | Fills=" << std::setw(4) << m.fill_count
                      << " | |Inv|(mean/p99/max)=" << m.mean_abs_inventory << "/"
                      << m.p99_abs_inventory << "/" << m.max_abs_inventory
                      << " | AS_cost=" << std::setw(6) << m.mean_as_cost_ticks
                      << " | Uptime=" << m.quote_uptime_pct << "%\n";
        }
    }
}

}  // namespace

int main() {
    test_reservation_price_and_spread_equations();
    test_ewma_volatility_and_safety_boundaries();
    test_zero_volatility_horizon_and_extreme_inventory_examples();
    test_risk_integration_and_determinism();
    test_benchmark_fixed_vs_avellaneda_stoikov();

    if (g_failures == 0) {
        std::cout << "\nAll avellaneda_stoikov_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
