#pragma once

#include "core/config.hpp"
#include "core/types.hpp"
#include "order_book/order_book.hpp"

#include <cstdint>
#include <deque>
#include <random>
#include <vector>

namespace yubi {

class PublicFlowImpactModel {
public:
    PublicFlowImpactModel(double decay = 0.98, double coefficient = 0.10,
                          double bound_ticks = 10.0);
    double update(Quantity signed_executed_volume) noexcept;
    double value() const noexcept { return value_; }
    double last_decayed_value() const noexcept { return last_decayed_value_; }
    double last_flow_impact() const noexcept { return last_flow_impact_; }
private:
    double decay_ = 0.98;
    double coefficient_ = 0.10;
    double bound_ticks_ = 10.0;
    double value_ = 0.0;
    double last_decayed_value_ = 0.0;
    double last_flow_impact_ = 0.0;
};

/// Deterministic simulator-private trader ID bands (kept strictly distinct from
/// kMarketMakerTraderId = 1 so market-maker self-trade checks never collide).
inline constexpr TraderId kNoiseTraderIdMin = 100;
inline constexpr TraderId kNoiseTraderIdMax = 103;
inline constexpr TraderId kInformedTraderId = 200;
inline constexpr TraderId kMomentumTraderId = 300;
inline constexpr TraderId kSpoofingTraderId = 400;

struct TraderActionBatch {
    std::vector<OrderRequest> new_orders;
    std::vector<OrderId> cancellations;
};

/// Deterministic PRNG helpers using std::mt19937_64 without std::*_distribution
/// implementation-defined state differences across standard libraries.
namespace sim_rng {

double sample_uniform01(std::mt19937_64& rng) noexcept;
double sample_normal(std::mt19937_64& rng);
std::int64_t sample_poisson(std::mt19937_64& rng, double lambda);

}  // namespace sim_rng

/// Noise traders provide ordinary two-sided liquidity and random liquidity-taking
/// order flow using only observable book state (never latent fair value).
class NoiseTraderAgent {
public:
    void reset() noexcept;

    void on_resting_order_submitted(OrderId id, Timestamp timestamp) {
        active_resting_orders_.push_back({id, timestamp});
    }

    TraderActionBatch generate_actions(Timestamp timestamp,
                                       double arrival_rate,
                                       const TopOfBook& tob,
                                       double current_vol_ticks,
                                       double public_impact_ticks,
                                       const LimitOrderBook& book,
                                       std::mt19937_64& rng,
                                       OrderId& next_order_id);

private:
    struct TrackedOrder {
        OrderId order_id = kInvalidOrderId;
        Timestamp created_at = 0;
    };

    std::deque<TrackedOrder> active_resting_orders_;
    static constexpr Timestamp kMaxRestingAgeSteps = 40;
    static constexpr std::size_t kMaxTrackedOrders = 120;
};

/// Informed traders observe the simulator's latent fair value and trade aggressively
/// when displayed quotes diverge from latent fair value beyond a minimum edge.
class InformedTraderAgent {
public:
    explicit InformedTraderAgent(double edge_threshold_ticks = 0.75) noexcept
        : edge_threshold_ticks_(edge_threshold_ticks) {}

    TraderActionBatch generate_actions(Timestamp timestamp,
                                       double arrival_rate,
                                       const TopOfBook& tob,
                                       double latent_fair_ticks,
                                       std::mt19937_64& rng,
                                       OrderId& next_order_id) const;

private:
    double edge_threshold_ticks_ = 0.75;
};

/// Momentum traders observe strictly historical observable midprices (no latent
/// value and no future leakage) and trade in the direction of strong trends.
class MomentumTraderAgent {
public:
    explicit MomentumTraderAgent(std::size_t lookback_window = 12,
                                 double trend_threshold_ticks = 2.0) noexcept
        : lookback_window_(lookback_window),
          trend_threshold_ticks_(trend_threshold_ticks) {}

    void reset() noexcept { mid_history_.clear(); }

    void observe_midprice(double midprice_ticks);

    TraderActionBatch generate_actions(Timestamp timestamp,
                                       double arrival_rate,
                                       const TopOfBook& tob,
                                       std::mt19937_64& rng,
                                       OrderId& next_order_id) const;

private:
    std::size_t lookback_window_ = 12;
    double trend_threshold_ticks_ = 2.0;
    std::deque<double> mid_history_;
};

/// Spoofing / deceptive traders post large displayed orders near top-of-book and
/// rapidly cancel them to distort displayed order-book imbalance.
class SpoofingTraderAgent {
public:
    void reset() noexcept { active_spoofs_.clear(); }

    TraderActionBatch generate_actions(Timestamp timestamp,
                                       double arrival_rate,
                                       const TopOfBook& tob,
                                       const LimitOrderBook& book,
                                       std::mt19937_64& rng,
                                       OrderId& next_order_id);

private:
    struct SpoofOrder {
        OrderId order_id = kInvalidOrderId;
        Side side = Side::Buy;
        PriceTick price = kInvalidPriceTick;
        Timestamp cancel_at = 0;
    };

    std::deque<SpoofOrder> active_spoofs_;
};

}  // namespace yubi
