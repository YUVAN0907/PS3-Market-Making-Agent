#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"
#include "signals/market_features.hpp"

#include <cstdint>
#include <deque>
#include <vector>

namespace yubi {

struct ToxicityConfig {
    double baseline_volatility_ticks = 1.5;
    double baseline_trade_intensity = 0.5;
    double baseline_cancel_intensity = 4.0;
    Quantity min_flow_confidence_volume = 10;
    std::int64_t markout_horizon_steps = 5;

    double ewma_toxicity_lambda = 0.75;
    double ewma_markout_lambda = 0.80;

    // Interpretable non-negative component weights (normalized internally)
    double weight_flow_imbalance = 0.25;
    double weight_intensity = 0.15;
    double weight_price_impact = 0.25;
    double weight_volatility = 0.20;
    double weight_book_stress = 0.15;

    static ToxicityConfig from_system_config(const SystemConfig& cfg) noexcept {
        ToxicityConfig out;
        out.baseline_volatility_ticks =
            cfg.simulation.base_volatility > 0.0 ? cfg.simulation.base_volatility : 1.5;
        return out;
    }
};

struct ToxicityEstimate {
    Timestamp timestamp = 0;
    double toxicity_score = 0.0;          // Smoothed normalized score in [0.0, 1.0]
    double raw_toxicity_score = 0.0;      // Instantaneous weighted score in [0.0, 1.0]

    // Interpretable sub-scores in [0.0, 1.0]
    double flow_toxicity = 0.0;
    double intensity_toxicity = 0.0;
    double price_impact_toxicity = 0.0;
    double volatility_toxicity = 0.0;
    double book_stress_toxicity = 0.0;

    double causal_ewma_markout_ticks = 0.0;
};

/// Interpretable rule-based toxicity estimator built exclusively from observable
/// market features and causal post-trade markouts. Output is strictly in [0, 1].
class ToxicityEstimator {
public:
    explicit ToxicityEstimator(ToxicityConfig config = {});

    void reset();

    /// Updates toxicity estimate from current observable `features` and `step_trades`.
    ToxicityEstimate update(const MarketFeatures& features,
                            const std::vector<TradeEvent>& step_trades = {});

    const ToxicityConfig& config() const noexcept { return config_; }
    const ToxicityEstimate& latest() const noexcept { return latest_; }

private:
    struct PendingCausalMarkout {
        Timestamp evaluate_at = 0;
        int trade_sign = 0;
        double trade_mid_ticks = 0.0;
        Quantity quantity = 0;
    };

    ToxicityConfig config_{};
    EwmaFilter toxicity_filter_;
    EwmaFilter markout_filter_;
    std::deque<PendingCausalMarkout> pending_markouts_;
    std::int64_t step_counter_ = 0;
    ToxicityEstimate latest_{};
};

/// Combined observable signal bundle exposed for downstream strategy consumption.
struct MarketSignalSnapshot {
    MarketFeatures features{};
    ToxicityEstimate toxicity{};
};

/// Unified observable signal engine combining MarketFeatureExtractor and ToxicityEstimator.
class SignalEngine {
public:
    explicit SignalEngine(MarketFeaturesConfig feature_cfg = {},
                          ToxicityConfig toxicity_cfg = {});

    void reset();

    MarketSignalSnapshot update(const ObservableMarketView& view);

    MarketSignalSnapshot update_from_book(
        Timestamp timestamp,
        const LimitOrderBook& book,
        const std::vector<TradeEvent>& step_trades,
        const std::vector<CancelAcknowledgedEvent>& step_cancels,
        TraderId excluded_trader_id = kInvalidTraderId);

    const MarketSignalSnapshot& latest() const noexcept { return latest_; }
    const MarketFeatureExtractor& feature_extractor() const noexcept { return feature_extractor_; }
    const ToxicityEstimator& toxicity_estimator() const noexcept { return toxicity_estimator_; }

private:
    MarketFeatureExtractor feature_extractor_;
    ToxicityEstimator toxicity_estimator_;
    MarketSignalSnapshot latest_{};
};

}  // namespace yubi
