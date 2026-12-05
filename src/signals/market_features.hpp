#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"
#include "order_book/order_book.hpp"
#include "simulator/market_simulator.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace yubi {

/// Reusable causal Exponentially Weighted Moving Average filter:
///   state_t = lambda * state_{t-1} + (1 - lambda) * sample_t
class EwmaFilter {
public:
    EwmaFilter(double lambda,
               double initial_value,
               double min_value,
               double max_value,
               bool initialize_on_first = false);

    double update(double sample) noexcept;
    void reset(double initial_value) noexcept;

    double value() const noexcept { return value_; }
    double lambda() const noexcept { return lambda_; }
    std::size_t sample_count() const noexcept { return sample_count_; }

private:
    double lambda_ = 0.94;
    double value_ = 0.0;
    double min_value_ = 0.0;
    double max_value_ = 1.0;
    bool initialize_on_first_ = false;
    std::size_t sample_count_ = 0;
};

/// Causal EWMA volatility estimator built atop EwmaFilter over squared
/// consecutive observable midprice differences (ticks / sqrt(step)).
class EwmaVolatilityEstimator {
public:
    EwmaVolatilityEstimator(double lambda = 0.94,
                            double initial_volatility = 1.5,
                            double min_volatility = 0.25,
                            double max_volatility = 12.0);

    double update_midprice(double midprice_ticks) noexcept;
    void reset();

    double volatility() const noexcept { return volatility_; }
    double variance() const noexcept { return variance_filter_.value(); }
    std::size_t observation_count() const noexcept { return variance_filter_.sample_count(); }

private:
    double initial_volatility_ = 1.5;
    double min_volatility_ = 0.25;
    double max_volatility_ = 12.0;
    EwmaFilter variance_filter_;
    double volatility_ = 1.5;
    std::optional<double> last_mid_ticks_{};
};

struct MarketFeaturesConfig {
    std::size_t obi_depth_levels = 5;
    std::size_t flow_window_steps = 20;
    std::size_t momentum_window_steps = 10;
    double ewma_vol_lambda = 0.94;
    double initial_volatility_ticks = 1.5;
    double min_volatility_ticks = 0.25;
    double max_volatility_ticks = 12.0;

    static MarketFeaturesConfig from_system_config(const SystemConfig& cfg) noexcept {
        MarketFeaturesConfig out;
        out.obi_depth_levels = static_cast<std::size_t>(
            cfg.strategy.obi_depth_levels > 0 ? cfg.strategy.obi_depth_levels : 1);
        out.ewma_vol_lambda = cfg.strategy.ewma_vol_lambda;
        out.initial_volatility_ticks = cfg.simulation.base_volatility;
        return out;
    }
};

struct MarketFeatures {
    Timestamp timestamp = 0;
    bool has_valid_book = false;

    double midprice_ticks = 0.0;
    double microprice_ticks = 0.0;
    PriceTick spread_ticks = 0;

    Quantity best_bid_qty = 0;
    Quantity best_ask_qty = 0;
    Quantity total_bid_depth = 0;
    Quantity total_ask_depth = 0;

    double top_obi = 0.0;               // [-1.0, 1.0]
    double order_book_imbalance = 0.0;  // [-1.0, 1.0] over configured depth levels

    double ewma_volatility_ticks = 0.0;

    Quantity step_buy_volume = 0;
    Quantity step_sell_volume = 0;
    Quantity step_signed_flow = 0;

    Quantity rolling_buy_volume = 0;
    Quantity rolling_sell_volume = 0;
    Quantity rolling_signed_flow = 0;
    double trade_flow_imbalance = 0.0;  // [-1.0, 1.0]
    double trade_intensity = 0.0;       // trades per step over flow window
    double volume_intensity = 0.0;      // volume per step over flow window

    double short_term_momentum_ticks = 0.0;
    double normalized_momentum = 0.0;

    Quantity step_cancelled_qty = 0;
    double rolling_cancel_intensity = 0.0;
};

/// Computes causal observable market features from public order-book and trade
/// data (never accesses latent simulator fair value).
class MarketFeatureExtractor {
public:
    explicit MarketFeatureExtractor(MarketFeaturesConfig config = {});

    void reset();

    /// Updates features from an ObservableMarketView (already public/isolated).
    MarketFeatures update(const ObservableMarketView& view);

    /// Updates features directly from LimitOrderBook while excluding resting orders
    /// belonging to `excluded_trader_id` (so own quotes do not bias OBI/microprice).
    MarketFeatures update_from_book(
        Timestamp timestamp,
        const LimitOrderBook& book,
        const std::vector<TradeEvent>& step_trades,
        const std::vector<CancelAcknowledgedEvent>& step_cancels,
        TraderId excluded_trader_id = kInvalidTraderId);

    const MarketFeaturesConfig& config() const noexcept { return config_; }
    const MarketFeatures& latest() const noexcept { return latest_; }

private:
    struct StepFlowBucket {
        Quantity buy_vol = 0;
        Quantity sell_vol = 0;
        std::size_t trade_count = 0;
        Quantity cancelled_qty = 0;
    };

    MarketFeatures compute_internal(Timestamp timestamp,
                                    const TopOfBook& tob,
                                    const BookDepth& depth,
                                    const std::vector<TradeEvent>& step_trades,
                                    const std::vector<CancelAcknowledgedEvent>& step_cancels);

    MarketFeaturesConfig config_{};
    EwmaVolatilityEstimator vol_estimator_;
    std::deque<StepFlowBucket> flow_window_;
    std::deque<double> mid_window_;
    Quantity window_buy_vol_ = 0;
    Quantity window_sell_vol_ = 0;
    std::size_t window_trade_count_ = 0;
    Quantity window_cancelled_qty_ = 0;
    MarketFeatures latest_{};
};

}  // namespace yubi
