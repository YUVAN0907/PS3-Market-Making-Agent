#include "signals/toxicity.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace yubi {
namespace {

double clamp01(double v) noexcept {
    if (!std::isfinite(v)) {
        return 0.0;
    }
    return std::clamp(v, 0.0, 1.0);
}

double sanitize_non_negative(double v) noexcept {
    if (!std::isfinite(v) || v < 0.0) {
        return 0.0;
    }
    return v;
}

double ratio_excess_unit(double value, double baseline) noexcept {
    if (!std::isfinite(value) || value <= 0.0 ||
        !std::isfinite(baseline) || baseline <= 0.0) {
        return 0.0;
    }
    const double ratio = value / baseline;
    if (ratio <= 1.0) {
        return 0.0;
    }
    const double excess = ratio - 1.0;
    return clamp01(excess / (1.0 + excess));
}

}  // namespace

ToxicityEstimator::ToxicityEstimator(ToxicityConfig config)
    : config_(config),
      toxicity_filter_(config.ewma_toxicity_lambda, 0.0, 0.0, 1.0, false),
      markout_filter_(config.ewma_markout_lambda, 0.0, -50.0, 50.0, false) {
    if (!std::isfinite(config_.baseline_volatility_ticks) ||
        config_.baseline_volatility_ticks <= 0.0) {
        throw std::invalid_argument("baseline_volatility_ticks must be finite and > 0");
    }
    if (!std::isfinite(config_.baseline_trade_intensity) ||
        config_.baseline_trade_intensity <= 0.0) {
        throw std::invalid_argument("baseline_trade_intensity must be finite and > 0");
    }
    if (!std::isfinite(config_.baseline_cancel_intensity) ||
        config_.baseline_cancel_intensity <= 0.0) {
        throw std::invalid_argument("baseline_cancel_intensity must be finite and > 0");
    }
    if (config_.min_flow_confidence_volume < 1) {
        throw std::invalid_argument("min_flow_confidence_volume must be >= 1");
    }
    if (config_.markout_horizon_steps < 1) {
        throw std::invalid_argument("markout_horizon_steps must be >= 1");
    }
    const double weight_sum = config_.weight_flow_imbalance + config_.weight_intensity +
                              config_.weight_price_impact + config_.weight_volatility +
                              config_.weight_book_stress;
    if (!std::isfinite(config_.weight_flow_imbalance) || config_.weight_flow_imbalance < 0.0 ||
        !std::isfinite(config_.weight_intensity) || config_.weight_intensity < 0.0 ||
        !std::isfinite(config_.weight_price_impact) || config_.weight_price_impact < 0.0 ||
        !std::isfinite(config_.weight_volatility) || config_.weight_volatility < 0.0 ||
        !std::isfinite(config_.weight_book_stress) || config_.weight_book_stress < 0.0 ||
        weight_sum <= 0.0) {
        throw std::invalid_argument("Toxicity component weights must be non-negative with sum > 0");
    }
    reset();
}

void ToxicityEstimator::reset() {
    toxicity_filter_.reset(0.0);
    markout_filter_.reset(0.0);
    pending_markouts_.clear();
    step_counter_ = 0;
    latest_ = ToxicityEstimate{};
}

ToxicityEstimate ToxicityEstimator::update(const MarketFeatures& features,
                                           const std::vector<TradeEvent>& step_trades) {
    ++step_counter_;

    // Update causal post-trade adverse markout strictly after horizon steps elapse.
    if (features.has_valid_book && std::isfinite(features.midprice_ticks) &&
        features.midprice_ticks > 0.0) {
        while (!pending_markouts_.empty() &&
               pending_markouts_.front().evaluate_at <= step_counter_) {
            const PendingCausalMarkout& pm = pending_markouts_.front();
            const double adverse =
                static_cast<double>(pm.trade_sign) *
                (features.midprice_ticks - pm.trade_mid_ticks);
            (void)markout_filter_.update(adverse);
            pending_markouts_.pop_front();
        }

        for (const TradeEvent& trade : step_trades) {
            if (trade.quantity <= 0) {
                continue;
            }
            const int sign = (trade.aggressor_side == Side::Buy) ? 1 : -1;
            pending_markouts_.push_back(PendingCausalMarkout{
                step_counter_ + config_.markout_horizon_steps,
                sign,
                features.midprice_ticks,
                trade.quantity,
            });
        }
    }

    // 1. Signed trade-flow imbalance scaled by volume confidence
    const Quantity flow_vol =
        std::max<Quantity>(0, features.rolling_buy_volume) +
        std::max<Quantity>(0, features.rolling_sell_volume);
    const double confidence = std::min(
        1.0,
        static_cast<double>(flow_vol) /
            static_cast<double>(config_.min_flow_confidence_volume));
    const double tfi_abs =
        std::isfinite(features.trade_flow_imbalance)
            ? std::min(1.0, std::abs(features.trade_flow_imbalance))
            : 0.0;
    const double flow_tox = clamp01(tfi_abs * confidence);

    // 2. Excess trade intensity above baseline
    const double intensity_tox = ratio_excess_unit(
        sanitize_non_negative(features.trade_intensity),
        config_.baseline_trade_intensity);

    // 3. Price-impact alignment + causal realized adverse markout
    const double flow_dir =
        std::isfinite(features.trade_flow_imbalance)
            ? std::clamp(features.trade_flow_imbalance, -1.0, 1.0)
            : 0.0;
    const double norm_mom =
        std::isfinite(features.normalized_momentum)
            ? std::clamp(features.normalized_momentum, -5.0, 5.0)
            : 0.0;
    const double aligned_mom = clamp01(std::max(0.0, flow_dir * norm_mom) / 3.0);
    const double markout_norm = clamp01(
        std::max(0.0, markout_filter_.value()) /
        (2.0 * config_.baseline_volatility_ticks));
    const double impact_tox = clamp01(0.5 * aligned_mom + 0.5 * markout_norm);

    // 4. Excess EWMA volatility above baseline
    const double vol_tox = ratio_excess_unit(
        sanitize_non_negative(features.ewma_volatility_ticks),
        config_.baseline_volatility_ticks);

    // 5. Book stress from cancellation churn and extreme displayed imbalance
    const double cancel_stress = ratio_excess_unit(
        sanitize_non_negative(features.rolling_cancel_intensity),
        config_.baseline_cancel_intensity);
    const double obi_abs =
        std::isfinite(features.order_book_imbalance)
            ? std::min(1.0, std::abs(features.order_book_imbalance))
            : 0.0;
    const double book_stress_tox = clamp01(0.6 * cancel_stress + 0.4 * obi_abs);

    const double weight_sum = config_.weight_flow_imbalance + config_.weight_intensity +
                              config_.weight_price_impact + config_.weight_volatility +
                              config_.weight_book_stress;
    const double raw_score = clamp01(
        (config_.weight_flow_imbalance * flow_tox +
         config_.weight_intensity * intensity_tox +
         config_.weight_price_impact * impact_tox +
         config_.weight_volatility * vol_tox +
         config_.weight_book_stress * book_stress_tox) /
        weight_sum);

    const double smoothed = clamp01(toxicity_filter_.update(raw_score));

    ToxicityEstimate est;
    est.timestamp = features.timestamp;
    est.toxicity_score = smoothed;
    est.raw_toxicity_score = raw_score;
    est.flow_toxicity = flow_tox;
    est.intensity_toxicity = intensity_tox;
    est.price_impact_toxicity = impact_tox;
    est.volatility_toxicity = vol_tox;
    est.book_stress_toxicity = book_stress_tox;
    est.causal_ewma_markout_ticks = markout_filter_.value();

    latest_ = est;
    return est;
}

SignalEngine::SignalEngine(MarketFeaturesConfig feature_cfg,
                           ToxicityConfig toxicity_cfg)
    : feature_extractor_(feature_cfg),
      toxicity_estimator_(toxicity_cfg) {}

void SignalEngine::reset() {
    feature_extractor_.reset();
    toxicity_estimator_.reset();
    latest_ = MarketSignalSnapshot{};
}

MarketSignalSnapshot SignalEngine::update(const ObservableMarketView& view) {
    latest_.features = feature_extractor_.update(view);
    latest_.toxicity = toxicity_estimator_.update(latest_.features, view.recent_trades);
    return latest_;
}

MarketSignalSnapshot SignalEngine::update_from_book(
    Timestamp timestamp,
    const LimitOrderBook& book,
    const std::vector<TradeEvent>& step_trades,
    const std::vector<CancelAcknowledgedEvent>& step_cancels,
    TraderId excluded_trader_id) {
    latest_.features = feature_extractor_.update_from_book(
        timestamp, book, step_trades, step_cancels, excluded_trader_id);
    latest_.toxicity = toxicity_estimator_.update(latest_.features, step_trades);
    return latest_;
}

}  // namespace yubi
