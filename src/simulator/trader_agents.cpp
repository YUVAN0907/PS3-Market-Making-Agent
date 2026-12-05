#include "simulator/trader_agents.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace yubi {

PublicFlowImpactModel::PublicFlowImpactModel(double decay, double coefficient,
                                             double bound_ticks)
    : decay_(decay), coefficient_(coefficient), bound_ticks_(bound_ticks) {
    if (!std::isfinite(decay_) || decay_ < 0.0 || decay_ > 1.0 ||
        !std::isfinite(coefficient_) || coefficient_ < 0.0 ||
        !std::isfinite(bound_ticks_) || bound_ticks_ <= 0.0) {
        throw std::invalid_argument("invalid public flow impact parameters");
    }
}

double PublicFlowImpactModel::update(Quantity signed_executed_volume) noexcept {
    last_decayed_value_ = decay_ * value_;
    last_flow_impact_ = coefficient_ * static_cast<double>(signed_executed_volume);
    value_ = std::clamp(last_decayed_value_ + last_flow_impact_,
                        -bound_ticks_, bound_ticks_);
    return value_;
}
namespace sim_rng {

double sample_uniform01(std::mt19937_64& rng) noexcept {
    // 53-bit precision uniform in [0.0, 1.0)
    return static_cast<double>(rng() >> 11) * (1.0 / 9007199254740992.0);
}

double sample_normal(std::mt19937_64& rng) {
    constexpr double kTwoPi = 6.28318530717958647692;
    const double u1 = std::max(sample_uniform01(rng), 1e-12);
    const double u2 = sample_uniform01(rng);
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(kTwoPi * u2);
}

std::int64_t sample_poisson(std::mt19937_64& rng, double lambda) {
    if (lambda <= 0.0) {
        return 0;
    }
    if (lambda < 30.0) {
        const double l = std::exp(-lambda);
        std::int64_t k = 0;
        double p = 1.0;
        do {
            ++k;
            p *= sample_uniform01(rng);
        } while (p > l);
        return k - 1;
    }
    const double approx = std::round(lambda + std::sqrt(lambda) * sample_normal(rng));
    return approx > 0.0 ? static_cast<std::int64_t>(approx) : 0;
}

}  // namespace sim_rng

void NoiseTraderAgent::reset() noexcept {
    active_resting_orders_.clear();
}

TraderActionBatch NoiseTraderAgent::generate_actions(Timestamp timestamp,
                                                     double arrival_rate,
                                                     const TopOfBook& tob,
                                                     double current_vol_ticks,
                                                     double public_impact_ticks,
                                                     const LimitOrderBook& book,
                                                     std::mt19937_64& rng,
                                                     OrderId& next_order_id) {
    TraderActionBatch batch;

    // Prune filled/cancelled orders and cancel aged resting orders deterministically.
    while (!active_resting_orders_.empty()) {
        const TrackedOrder& front = active_resting_orders_.front();
        if (!book.contains_order(front.order_id)) {
            active_resting_orders_.pop_front();
            continue;
        }
        const bool aged_out = (timestamp - front.created_at) >= kMaxRestingAgeSteps;
        const bool over_cap = active_resting_orders_.size() > kMaxTrackedOrders;
        if (aged_out || over_cap) {
            batch.cancellations.push_back(front.order_id);
            active_resting_orders_.pop_front();
            continue;
        }
        break;
    }

    const std::int64_t count = sim_rng::sample_poisson(rng, arrival_rate);
    const PriceTick spread_scale =
        std::max<PriceTick>(1, static_cast<PriceTick>(std::ceil(current_vol_ticks)));

    // Derive an anchor price solely from observable book information.
    const PriceTick anchor = [&]() -> PriceTick {
        if (tob.is_two_sided()) {
        return static_cast<PriceTick>(std::llround(tob.midprice_ticks() + public_impact_ticks));
        }
        if (tob.has_bid) {
            return static_cast<PriceTick>(std::llround(
                static_cast<double>(tob.best_bid + 1) + public_impact_ticks));
        }
        if (tob.has_ask) {
            return std::max<PriceTick>(1, static_cast<PriceTick>(std::llround(
                static_cast<double>(tob.best_ask - 1) + public_impact_ticks)));
        }
        return 10'000;
    }();

    for (std::int64_t i = 0; i < count; ++i) {
        const Side side = !tob.has_bid ? Side::Buy
                           : !tob.has_ask ? Side::Sell
                           : (sim_rng::sample_uniform01(rng) < 0.5) ? Side::Buy : Side::Sell;
        const std::uint64_t band =
            kNoiseTraderIdMax - kNoiseTraderIdMin + 1;
        const TraderId trader_id =
            kNoiseTraderIdMin + (static_cast<TraderId>(rng()) % band);
        const Quantity qty = static_cast<Quantity>(1 + (rng() % 10));

        // Replenish missing side if book is one-sided, otherwise 65% passive / 35% market.
        const bool need_side_liquidity =
            (side == Side::Buy && !tob.has_bid) || (side == Side::Sell && !tob.has_ask);
        const bool is_passive = need_side_liquidity || (sim_rng::sample_uniform01(rng) < 0.65);

        if (is_passive) {
            const PriceTick offset =
                static_cast<PriceTick>(1 + (rng() % static_cast<std::uint64_t>(spread_scale + 3)));
            PriceTick price = (side == Side::Buy)
                                  ? std::max<PriceTick>(1, anchor - offset)
                                  : (anchor + offset);
            const OrderId oid = next_order_id++;
            batch.new_orders.push_back(OrderRequest{
                oid,
                trader_id,
                side,
                OrderType::Limit,
                TimeInForce::GTC,
                price,
                qty,
                timestamp,
            });
            active_resting_orders_.push_back(TrackedOrder{oid, timestamp});
        } else {
            const OrderId oid = next_order_id++;
            batch.new_orders.push_back(OrderRequest{
                oid,
                trader_id,
                side,
                OrderType::Market,
                TimeInForce::IOC,
                kInvalidPriceTick,
                qty,
                timestamp,
            });
        }
    }

    return batch;
}

TraderActionBatch InformedTraderAgent::generate_actions(Timestamp timestamp,
                                                        double arrival_rate,
                                                        const TopOfBook& tob,
                                                        double latent_fair_ticks,
                                                        std::mt19937_64& rng,
                                                        OrderId& next_order_id) const {
    TraderActionBatch batch;
    const std::int64_t count = sim_rng::sample_poisson(rng, arrival_rate);
    if (count <= 0) {
        return batch;
    }

    for (std::int64_t i = 0; i < count; ++i) {
        const double buy_edge =
            tob.has_ask ? (latent_fair_ticks - static_cast<double>(tob.best_ask)) : -1.0;
        const double sell_edge =
            tob.has_bid ? (static_cast<double>(tob.best_bid) - latent_fair_ticks) : -1.0;

        if (buy_edge < edge_threshold_ticks_ && sell_edge < edge_threshold_ticks_) {
            continue;
        }

        const Side side = (buy_edge >= sell_edge) ? Side::Buy : Side::Sell;
        const double edge = (side == Side::Buy) ? buy_edge : sell_edge;
        const Quantity extra = static_cast<Quantity>(std::min(10.0, std::floor(edge)));
        const Quantity qty = static_cast<Quantity>(2 + (rng() % 4)) + extra;

        batch.new_orders.push_back(OrderRequest{
            next_order_id++,
            kInformedTraderId,
            side,
            OrderType::Market,
            TimeInForce::IOC,
            kInvalidPriceTick,
            qty,
            timestamp,
        });
    }

    return batch;
}

void MomentumTraderAgent::observe_midprice(double midprice_ticks) {
    if (midprice_ticks <= 0.0) {
        return;
    }
    mid_history_.push_back(midprice_ticks);
    while (mid_history_.size() > lookback_window_) {
        mid_history_.pop_front();
    }
}

TraderActionBatch MomentumTraderAgent::generate_actions(Timestamp timestamp,
                                                        double arrival_rate,
                                                        const TopOfBook& tob,
                                                        std::mt19937_64& rng,
                                                        OrderId& next_order_id) const {
    TraderActionBatch batch;
    if (mid_history_.size() < lookback_window_) {
        return batch;
    }

    const double momentum = mid_history_.back() - mid_history_.front();
    if (std::abs(momentum) < trend_threshold_ticks_) {
        return batch;
    }

    const std::int64_t count = sim_rng::sample_poisson(rng, arrival_rate);
    const Side side = (momentum > 0.0) ? Side::Buy : Side::Sell;
    if ((side == Side::Buy && !tob.has_ask) || (side == Side::Sell && !tob.has_bid)) {
        return batch;
    }

    for (std::int64_t i = 0; i < count; ++i) {
        const Quantity qty = static_cast<Quantity>(2 + (rng() % 6));
        batch.new_orders.push_back(OrderRequest{
            next_order_id++,
            kMomentumTraderId,
            side,
            OrderType::Market,
            TimeInForce::IOC,
            kInvalidPriceTick,
            qty,
            timestamp,
        });
    }

    return batch;
}

TraderActionBatch SpoofingTraderAgent::generate_actions(Timestamp timestamp,
                                                        double arrival_rate,
                                                        const TopOfBook& tob,
                                                        const LimitOrderBook& book,
                                                        std::mt19937_64& rng,
                                                        OrderId& next_order_id) {
    TraderActionBatch batch;

    // Cancel spoofs that expired, no longer exist, or are too close to execution.
    std::deque<SpoofOrder> remaining;
    for (const SpoofOrder& sp : active_spoofs_) {
        if (!book.contains_order(sp.order_id)) {
            continue;
        }
        bool near_touch = false;
        if (sp.side == Side::Buy && tob.has_ask && (tob.best_ask - sp.price) <= 1) {
            near_touch = true;
        } else if (sp.side == Side::Sell && tob.has_bid && (sp.price - tob.best_bid) <= 1) {
            near_touch = true;
        }
        if (timestamp >= sp.cancel_at || near_touch) {
            batch.cancellations.push_back(sp.order_id);
        } else {
            remaining.push_back(sp);
        }
    }
    active_spoofs_ = std::move(remaining);

    if (!tob.is_two_sided()) {
        return batch;
    }

    const std::int64_t count = sim_rng::sample_poisson(rng, arrival_rate);
    for (std::int64_t i = 0; i < count; ++i) {
        const Side side = (sim_rng::sample_uniform01(rng) < 0.5) ? Side::Buy : Side::Sell;
        const PriceTick offset = static_cast<PriceTick>(1 + (rng() % 3));
        const PriceTick price = (side == Side::Buy)
                                    ? std::max<PriceTick>(1, tob.best_bid - offset)
                                    : (tob.best_ask + offset);
        const Quantity large_qty = static_cast<Quantity>(25 + (rng() % 36));
        const Timestamp lifetime = static_cast<Timestamp>(2 + (rng() % 4));
        const OrderId oid = next_order_id++;

        batch.new_orders.push_back(OrderRequest{
            oid,
            kSpoofingTraderId,
            side,
            OrderType::Limit,
            TimeInForce::GTC,
            price,
            large_qty,
            timestamp,
        });
        active_spoofs_.push_back(SpoofOrder{oid, side, price, timestamp + lifetime});
    }

    return batch;
}

}  // namespace yubi
