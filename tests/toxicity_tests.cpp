#include "signals/toxicity.hpp"


#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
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

void test_bounds_and_extreme_inputs() {
    yubi::ToxicityEstimator estimator;

    // Default / empty features -> bounded in [0, 1]
    yubi::MarketFeatures empty;
    auto est = estimator.update(empty);
    CHECK(est.toxicity_score >= 0.0 && est.toxicity_score <= 1.0);
    CHECK(est.raw_toxicity_score >= 0.0 && est.raw_toxicity_score <= 1.0);

    // Extreme / NaN / Inf values must remain finite and strictly inside [0, 1]
    yubi::MarketFeatures extreme;
    extreme.timestamp = 10;
    extreme.has_valid_book = true;
    extreme.midprice_ticks = 10'000.0;
    extreme.ewma_volatility_ticks = std::numeric_limits<double>::infinity();
    extreme.trade_flow_imbalance = std::numeric_limits<double>::quiet_NaN();
    extreme.order_book_imbalance = 999.0;
    extreme.trade_intensity = 1e12;
    extreme.normalized_momentum = 1e9;
    extreme.rolling_buy_volume = 1'000'000;
    extreme.rolling_sell_volume = 0;
    extreme.rolling_cancel_intensity = 1e9;

    est = estimator.update(extreme);
    CHECK(std::isfinite(est.toxicity_score));
    CHECK(est.toxicity_score >= 0.0 && est.toxicity_score <= 1.0);
    CHECK(std::isfinite(est.raw_toxicity_score));
    CHECK(est.raw_toxicity_score >= 0.0 && est.raw_toxicity_score <= 1.0);
    CHECK(est.flow_toxicity >= 0.0 && est.flow_toxicity <= 1.0);
    CHECK(est.intensity_toxicity >= 0.0 && est.intensity_toxicity <= 1.0);
    CHECK(est.price_impact_toxicity >= 0.0 && est.price_impact_toxicity <= 1.0);
    CHECK(est.volatility_toxicity >= 0.0 && est.volatility_toxicity <= 1.0);
    CHECK(est.book_stress_toxicity >= 0.0 && est.book_stress_toxicity <= 1.0);

    // Invalid config throws std::invalid_argument
    bool threw = false;
    try {
        yubi::ToxicityConfig bad;
        bad.baseline_volatility_ticks = 0.0;
        yubi::ToxicityEstimator bad_est(bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_normal_vs_toxic_and_spoof_patterns() {
    yubi::ToxicityConfig tcfg;
    tcfg.baseline_volatility_ticks = 1.5;
    tcfg.baseline_trade_intensity = 1.0;
    tcfg.baseline_cancel_intensity = 3.0;
    tcfg.markout_horizon_steps = 2;

    // 1. Calm balanced flow -> low toxicity
    yubi::ToxicityEstimator calm_est(tcfg);
    yubi::MarketFeatures calm;
    calm.has_valid_book = true;
    calm.midprice_ticks = 10'000.0;
    calm.ewma_volatility_ticks = 1.2;
    calm.rolling_buy_volume = 20;
    calm.rolling_sell_volume = 20;
    calm.trade_flow_imbalance = 0.0;
    calm.order_book_imbalance = 0.05;
    calm.trade_intensity = 0.8;
    calm.normalized_momentum = 0.0;
    calm.rolling_cancel_intensity = 1.0;

    yubi::ToxicityEstimate calm_res;
    for (int t = 1; t <= 10; ++t) {
        calm.timestamp = t;
        calm_res = calm_est.update(calm);
    }
    CHECK(calm_res.toxicity_score < 0.10);

    // 2. Informed toxic wave: one-sided buys + rising mid + adverse causal markout
    yubi::ToxicityEstimator toxic_est(tcfg);
    yubi::MarketFeatures toxic;
    toxic.has_valid_book = true;
    toxic.ewma_volatility_ticks = 4.5;
    toxic.rolling_buy_volume = 50;
    toxic.rolling_sell_volume = 2;
    toxic.trade_flow_imbalance = 48.0 / 52.0;
    toxic.order_book_imbalance = 0.70;
    toxic.trade_intensity = 4.0;
    toxic.normalized_momentum = 2.8;
    toxic.rolling_cancel_intensity = 6.0;

    yubi::TradeEvent buy_burst;
    buy_burst.trade_id = 1;
    buy_burst.buyer_id = 200;
    buy_burst.seller_id = 1;
    buy_burst.aggressor_side = yubi::Side::Buy;
    buy_burst.price = 10'005;
    buy_burst.quantity = 10;

    yubi::ToxicityEstimate toxic_res;
    for (int t = 1; t <= 10; ++t) {
        toxic.timestamp = t;
        toxic.midprice_ticks = 10'000.0 + static_cast<double>(t) * 2.0;
        buy_burst.trade_id = static_cast<yubi::TradeId>(t);
        toxic_res = toxic_est.update(toxic, {buy_burst});
    }
    CHECK(toxic_res.toxicity_score > 0.60);
    CHECK(toxic_res.causal_ewma_markout_ticks > 0.0);
    CHECK(toxic_res.toxicity_score > calm_res.toxicity_score + 0.50);

    // 3. Spoofing-heavy book stress increases book_stress_toxicity even with zero trade flow
    yubi::ToxicityEstimator spoof_est(tcfg);
    yubi::MarketFeatures spoof = calm;
    spoof.order_book_imbalance = 0.90;
    spoof.rolling_cancel_intensity = 25.0;
    const auto spoof_res = spoof_est.update(spoof);
    CHECK(spoof_res.book_stress_toxicity > 0.75);
}

void test_signal_engine_across_regimes_and_determinism() {
    yubi::SystemConfig cfg;
    cfg.simulation.seed = 42;
    cfg.simulation.num_steps = 600;

    auto measure_regime = [&](yubi::MarketRegime regime) {
        yubi::SystemConfig rcfg = cfg;
        yubi::apply_regime_preset(rcfg.simulation, regime);
        yubi::MarketSimulator sim(rcfg, false);

        // Keep fixed baseline from normal regime so toxicity compares against normal baseline
        yubi::SignalEngine engine(
            yubi::MarketFeaturesConfig::from_system_config(cfg),
            yubi::ToxicityConfig::from_system_config(cfg));

        double sum_tox = 0.0;
        double max_tox = 0.0;
        for (int t = 0; t < 600; ++t) {
            const auto sr = sim.step();
            const auto snap = engine.update(sim.observable_market_view());
            CHECK(snap.toxicity.toxicity_score >= 0.0 && snap.toxicity.toxicity_score <= 1.0);
            CHECK(snap.features.order_book_imbalance >= -1.0 &&
                  snap.features.order_book_imbalance <= 1.0);
            CHECK(snap.features.trade_flow_imbalance >= -1.0 &&
                  snap.features.trade_flow_imbalance <= 1.0);
            sum_tox += snap.toxicity.toxicity_score;
            max_tox = std::max(max_tox, snap.toxicity.toxicity_score);
            (void)sr;
        }
        return std::make_pair(sum_tox / 600.0, max_tox);
    };

    const auto norm_a = measure_regime(yubi::MarketRegime::Normal);
    const auto norm_b = measure_regime(yubi::MarketRegime::Normal);
    const auto adv = measure_regime(yubi::MarketRegime::CombinedAdversarial);

    // Exact determinism
    CHECK(norm_a.first == norm_b.first);
    CHECK(norm_a.second == norm_b.second);

    // Combined adversarial regime produces markedly higher mean toxicity than normal
    CHECK(adv.first > norm_a.first);
    std::cout << "[SignalEngine Check] Normal mean/max toxicity = " << norm_a.first
              << " / " << norm_a.second
              << " | CombinedAdversarial mean/max toxicity = " << adv.first
              << " / " << adv.second << '\n';
}

}  // namespace

int main() {
    test_bounds_and_extreme_inputs();
    test_normal_vs_toxic_and_spoof_patterns();
    test_signal_engine_across_regimes_and_determinism();

    if (g_failures == 0) {
        std::cout << "All toxicity_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
