#include "signals/market_features.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace yubi {
namespace {

double clamp_unit_signed(double v) noexcept {
    if (!std::isfinite(v)) {
        return 0.0;
    }
    return std::clamp(v, -1.0, 1.0);
}

}  // namespace

EwmaFilter::EwmaFilter(double lambda,
                       double initial_value,
                       double min_value,
                       double max_value,
                       bool initialize_on_first)
    : lambda_(lambda),
      value_(initial_value),
      min_value_(min_value),
      max_value_(max_value),
      initialize_on_first_(initialize_on_first) {
    if (!std::isfinite(lambda_) || lambda_ <= 0.0 || lambda_ >= 1.0) {
        throw std::invalid_argument("EwmaFilter lambda must be in (0, 1)");
    }
    if (!std::isfinite(min_value_) || !std::isfinite(max_value_) ||
        max_value_ < min_value_) {
        throw std::invalid_argument("Invalid EwmaFilter bounds");
    }
    if (!std::isfinite(value_)) {
        throw std::invalid_argument("EwmaFilter initial_value must be finite");
    }
    value_ = std::clamp(value_, min_value_, max_value_);
}

double EwmaFilter::update(double sample) noexcept {
    if (!std::isfinite(sample)) {
        return value_;
    }
    if (sample_count_ == 0 && initialize_on_first_) {
        value_ = std::clamp(sample, min_value_, max_value_);
    } else {
        const double next = lambda_ * value_ + (1.0 - lambda_) * sample;
        value_ = std::clamp(next, min_value_, max_value_);
    }
    ++sample_count_;
    return value_;
}

void EwmaFilter::reset(double initial_value) noexcept {
    if (std::isfinite(initial_value)) {
        value_ = std::clamp(initial_value, min_value_, max_value_);
    } else {
        value_ = min_value_;
    }
    sample_count_ = 0;
}

EwmaVolatilityEstimator::EwmaVolatilityEstimator(double lambda,
                                                 double initial_volatility,
                                                 double min_volatility,
                                                 double max_volatility)
    : initial_volatility_(initial_volatility),
      min_volatility_(min_volatility),
      max_volatility_(max_volatility),
      variance_filter_(
          lambda,
          std::clamp(initial_volatility, min_volatility, max_volatility) *
              std::clamp(initial_volatility, min_volatility, max_volatility),
          min_volatility * min_volatility,
          max_volatility * max_volatility,
          false) {
    if (!std::isfinite(initial_volatility_) || initial_volatility_ < 0.0 ||
        !std::isfinite(min_volatility_) || min_volatility_ < 0.0 ||
        !std::isfinite(max_volatility_) || max_volatility_ < min_volatility_) {
        throw std::invalid_argument("Invalid EwmaVolatilityEstimator parameters");
    }
    volatility_ = std::sqrt(variance_filter_.value());
}

double EwmaVolatilityEstimator::update_midprice(double midprice_ticks) noexcept {
    if (!std::isfinite(midprice_ticks) || midprice_ticks <= 0.0) {
        return volatility_;
    }
    if (last_mid_ticks_.has_value()) {
        const double diff = midprice_ticks - *last_mid_ticks_;
        const double updated_var = variance_filter_.update(diff * diff);
        volatility_ = std::sqrt(updated_var);
    }
    last_mid_ticks_ = midprice_ticks;
    return volatility_;
}

void EwmaVolatilityEstimator::reset() {
    const double clamped =
        std::clamp(initial_volatility_, min_volatility_, max_volatility_);
    variance_filter_.reset(clamped * clamped);
    volatility_ = clamped;
    last_mid_ticks_.reset();
}

MarketFeatureExtractor::MarketFeatureExtractor(MarketFeaturesConfig config)
    : config_(config),
      vol_estimator_(config.ewma_vol_lambda,
                     config.initial_volatility_ticks,
                     config.min_volatility_ticks,
                     config.max_volatility_ticks) {
    if (config_.obi_depth_levels == 0) {
        throw std::invalid_argument("obi_depth_levels must be >= 1");
    }
    if (config_.flow_window_steps == 0) {
        throw std::invalid_argument("flow_window_steps must be >= 1");
    }
    if (config_.momentum_window_steps < 2) {
        throw std::invalid_argument("momentum_window_steps must be >= 2");
    }
    reset();
}

void MarketFeatureExtractor::reset() {
    vol_estimator_.reset();
    flow_window_.clear();
    mid_window_.clear();
    window_buy_vol_ = 0;
    window_sell_vol_ = 0;
    window_trade_count_ = 0;
    window_cancelled_qty_ = 0;
    latest_ = MarketFeatures{};
    latest_.ewma_volatility_ticks = vol_estimator_.volatility();
}

MarketFeatures MarketFeatureExtractor::update(const ObservableMarketView& view) {
    return compute_internal(view.timestamp, view.top_of_book, view.depth,
                            view.recent_trades, view.recent_cancellations);
}

MarketFeatures MarketFeatureExtractor::update_from_book(
    Timestamp timestamp,
    const LimitOrderBook& book,
    const std::vector<TradeEvent>& step_trades,
    const std::vector<CancelAcknowledgedEvent>& step_cancels,
    TraderId excluded_trader_id) {
    if (excluded_trader_id == kInvalidTraderId) {
        return compute_internal(
            timestamp,
            book.top_of_book(timestamp),
            book.depth(config_.obi_depth_levels),
            step_trades,
            step_cancels);
    }

    auto extract_external_side = [&](Side side) -> std::vector<DepthLevel> {
        const auto raw_levels =
            (side == Side::Buy) ? book.bid_depth() : book.ask_depth();
        std::vector<DepthLevel> external;
        external.reserve(std::min(config_.obi_depth_levels, raw_levels.size()));

        for (const DepthLevel& lvl : raw_levels) {
            if (external.size() >= config_.obi_depth_levels) {
                break;
            }
            Quantity ext_qty = 0;
            std::size_t ext_count = 0;
            const auto orders = book.orders_at_level(side, lvl.price);
            for (const Order& o : orders) {
                if (o.trader_id != excluded_trader_id && o.remaining_quantity > 0) {
                    ext_qty += o.remaining_quantity;
                    ++ext_count;
                }
            }
            if (ext_qty > 0) {
                external.push_back(DepthLevel{lvl.price, ext_qty, ext_count});
            }
        }
        return external;
    };

    BookDepth ext_depth;
    ext_depth.bids = extract_external_side(Side::Buy);
    ext_depth.asks = extract_external_side(Side::Sell);

    TopOfBook ext_tob;
    ext_tob.timestamp = timestamp;
    if (!ext_depth.bids.empty()) {
        ext_tob.has_bid = true;
        ext_tob.best_bid = ext_depth.bids.front().price;
        ext_tob.best_bid_qty = ext_depth.bids.front().total_quantity;
    }
    if (!ext_depth.asks.empty()) {
        ext_tob.has_ask = true;
        ext_tob.best_ask = ext_depth.asks.front().price;
        ext_tob.best_ask_qty = ext_depth.asks.front().total_quantity;
    }

    return compute_internal(timestamp, ext_tob, ext_depth, step_trades, step_cancels);
}

MarketFeatures MarketFeatureExtractor::compute_internal(
    Timestamp timestamp,
    const TopOfBook& tob,
    const BookDepth& depth,
    const std::vector<TradeEvent>& step_trades,
    const std::vector<CancelAcknowledgedEvent>& step_cancels) {
    MarketFeatures f;
    f.timestamp = timestamp;
    f.has_valid_book = tob.is_two_sided() && !tob.is_crossed();

    if (f.has_valid_book) {
        f.midprice_ticks = tob.midprice_ticks();
        f.spread_ticks = tob.spread_ticks();
        f.best_bid_qty = std::max<Quantity>(0, tob.best_bid_qty);
        f.best_ask_qty = std::max<Quantity>(0, tob.best_ask_qty);

        const Quantity top_total = f.best_bid_qty + f.best_ask_qty;
        if (top_total > 0) {
            const double qb = static_cast<double>(f.best_bid_qty);
            const double qa = static_cast<double>(f.best_ask_qty);
            const double pb = static_cast<double>(tob.best_bid);
            const double pa = static_cast<double>(tob.best_ask);
            f.microprice_ticks = (pb * qa + pa * qb) / static_cast<double>(top_total);
            f.top_obi = clamp_unit_signed((qb - qa) / static_cast<double>(top_total));
        } else {
            f.microprice_ticks = f.midprice_ticks;
            f.top_obi = 0.0;
        }

        (void)vol_estimator_.update_midprice(f.midprice_ticks);
        mid_window_.push_back(f.midprice_ticks);
        while (mid_window_.size() > config_.momentum_window_steps) {
            mid_window_.pop_front();
        }
    } else if (mid_window_.size() >= 1) {
        // Preserve last valid midprice scale for reporting without polluting EWMA returns.
        f.midprice_ticks = 0.0;
        f.microprice_ticks = 0.0;
    }

    f.ewma_volatility_ticks = vol_estimator_.volatility();

    if (f.has_valid_book && mid_window_.size() >= 2) {
        f.short_term_momentum_ticks = mid_window_.back() - mid_window_.front();
        const double horizon_steps = static_cast<double>(mid_window_.size() - 1);
        const double norm_denom = f.ewma_volatility_ticks * std::sqrt(horizon_steps);
        if (norm_denom > 1e-12 && std::isfinite(f.short_term_momentum_ticks)) {
            f.normalized_momentum = f.short_term_momentum_ticks / norm_denom;
        }
    }

    const std::size_t bid_levels = std::min(config_.obi_depth_levels, depth.bids.size());
    for (std::size_t i = 0; i < bid_levels; ++i) {
        if (depth.bids[i].total_quantity > 0) {
            f.total_bid_depth += depth.bids[i].total_quantity;
        }
    }
    const std::size_t ask_levels = std::min(config_.obi_depth_levels, depth.asks.size());
    for (std::size_t i = 0; i < ask_levels; ++i) {
        if (depth.asks[i].total_quantity > 0) {
            f.total_ask_depth += depth.asks[i].total_quantity;
        }
    }

    const Quantity depth_total = f.total_bid_depth + f.total_ask_depth;
    if (depth_total > 0) {
        f.order_book_imbalance = clamp_unit_signed(
            static_cast<double>(f.total_bid_depth - f.total_ask_depth) /
            static_cast<double>(depth_total));
    }

    StepFlowBucket bucket;
    for (const TradeEvent& trade : step_trades) {
        if (trade.quantity <= 0) {
            continue;
        }
        ++bucket.trade_count;
        if (trade.aggressor_side == Side::Buy) {
            bucket.buy_vol += trade.quantity;
        } else {
            bucket.sell_vol += trade.quantity;
        }
    }
    for (const CancelAcknowledgedEvent& cancel : step_cancels) {
        if (cancel.cancelled_qty > 0) {
            bucket.cancelled_qty += cancel.cancelled_qty;
        }
    }

    f.step_buy_volume = bucket.buy_vol;
    f.step_sell_volume = bucket.sell_vol;
    f.step_signed_flow = bucket.buy_vol - bucket.sell_vol;
    f.step_cancelled_qty = bucket.cancelled_qty;

    flow_window_.push_back(bucket);
    window_buy_vol_ += bucket.buy_vol;
    window_sell_vol_ += bucket.sell_vol;
    window_trade_count_ += bucket.trade_count;
    window_cancelled_qty_ += bucket.cancelled_qty;

    while (flow_window_.size() > config_.flow_window_steps) {
        const StepFlowBucket& old = flow_window_.front();
        window_buy_vol_ -= old.buy_vol;
        window_sell_vol_ -= old.sell_vol;
        window_trade_count_ -= old.trade_count;
        window_cancelled_qty_ -= old.cancelled_qty;
        flow_window_.pop_front();
    }

    f.rolling_buy_volume = window_buy_vol_;
    f.rolling_sell_volume = window_sell_vol_;
    f.rolling_signed_flow = window_buy_vol_ - window_sell_vol_;

    const Quantity rolling_total_vol = window_buy_vol_ + window_sell_vol_;
    if (rolling_total_vol > 0) {
        f.trade_flow_imbalance = clamp_unit_signed(
            static_cast<double>(f.rolling_signed_flow) /
            static_cast<double>(rolling_total_vol));
    }

    const double denom_steps = static_cast<double>(flow_window_.size());
    f.trade_intensity = static_cast<double>(window_trade_count_) / denom_steps;
    f.volume_intensity = static_cast<double>(rolling_total_vol) / denom_steps;
    f.rolling_cancel_intensity = static_cast<double>(window_cancelled_qty_) / denom_steps;

    latest_ = f;
    return f;
}

}  // namespace yubi
