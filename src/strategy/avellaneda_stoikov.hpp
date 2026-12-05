#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"
#include "execution/ledger.hpp"
#include "order_book/matching_engine.hpp"
#include "order_book/order_book.hpp"
#include "risk/risk_guard.hpp"
#include "simulator/market_simulator.hpp"
#include "strategy/market_maker.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace yubi {

struct AvellanedaStoikovConfig {
    TraderId trader_id = kMarketMakerTraderId;
    Quantity quote_size = 5;
    // Units: gamma [1/tick] (contract count is dimensionless); kappa [1/tick]
    // (fill-intensity slope per price tick);
    // horizon_tau [steps]; volatility [ticks/sqrt(step)].
    double gamma = 0.05;
    double kappa = 1.5;
    double horizon_tau = 1.0;
    double ewma_lambda = 0.94;
    double initial_volatility = 1.5;
    double min_volatility = 0.25;
    double max_volatility = 12.0;
    PriceTick max_half_spread_ticks = 250;
    PriceTick price_deadband_ticks = 1;
    Quantity size_deadband = 2;
    bool passive_only = false;

    static AvellanedaStoikovConfig from_strategy_config(
        const StrategyConfig& strat_cfg,
        TraderId trader_id = kMarketMakerTraderId,
        double initial_vol = 1.5) noexcept {
        AvellanedaStoikovConfig cfg;
        cfg.trader_id = trader_id;
        cfg.quote_size = strat_cfg.base_quote_size;
        cfg.gamma = strat_cfg.gamma;
        cfg.kappa = strat_cfg.kappa;
        cfg.horizon_tau = strat_cfg.horizon_tau;
        cfg.ewma_lambda = strat_cfg.ewma_vol_lambda;
        cfg.initial_volatility = initial_vol;
        cfg.price_deadband_ticks = strat_cfg.deadband_ticks;
        cfg.size_deadband = strat_cfg.size_deadband;
        return cfg;
    }
};

struct AvellanedaStoikovQuote {
    QuoteTarget target{};
    double reservation_price_ticks = 0.0;
    double half_spread_ticks = 0.0;
    double volatility_ticks = 0.0;
};

/// Inventory-aware Avellaneda-Stoikov baseline. Here S/r/delta/sigma use
/// integer price-tick units, q is contracts, sigma^2 is ticks^2 per simulator
/// step and tau is steps. Thus q*gamma*sigma^2*tau is ticks and both terms in
/// delta are ticks. PriceTick conversion is only the final floor/ceil quote.
/// This is the discrete-time simplified A-S approximation, not annualized GBM.
///
/// Uses strictly observable TopOfBook midprices and a causal EWMA volatility
/// estimator over past midprice differences (never accesses latent fair value):
///   r     = mid - inventory * gamma * sigma^2 * tau
///   delta = (1 / gamma) * ln(1 + gamma / kappa) + 0.5 * gamma * sigma^2 * tau
class AvellanedaStoikovMarketMaker {
public:
    explicit AvellanedaStoikovMarketMaker(AvellanedaStoikovConfig config = {});

    /// Resets causal volatility state and tracked orders.
    void reset();

    /// Updates the causal EWMA volatility estimate from an observable TopOfBook.
    void observe_market(const TopOfBook& tob);

    /// Pure quote computation from observable TopOfBook, current inventory, and
    /// current causal volatility estimate.
    AvellanedaStoikovQuote compute_target_quotes(const TopOfBook& tob,
                                                 Quantity inventory) const noexcept;

    /// Synchronizes internal tracked bid/ask state with the authoritative LimitOrderBook.
    void sync_with_book(const LimitOrderBook& book);

    void on_order_resting(const Order& order);
    void on_cancel_acknowledged(OrderId order_id);
    void on_trade(const TradeEvent& trade);

    /// Plans cancellations and new limit order proposals with deadband hysteresis.
    QuoteOrderPlan plan_quote_updates(const TopOfBook& tob,
                                        Quantity inventory,
                                        Timestamp timestamp,
                                        OrderId& next_order_id,
                                        bool kill_switch_active = false) const;

    /// Executes one full decision cycle directly against MatchingEngine, RiskGuard,
    /// and Ledger (without bypassing RiskGuard).
    RiskDecision step_with_engine(const TopOfBook& tob,
                                  Timestamp timestamp,
                                  MatchingEngine& engine,
                                  RiskGuard& guard,
                                  Ledger& ledger,
                                  OrderId& next_order_id,
                                  MarketMakerRunStats* stats = nullptr);

    /// Executes one full decision cycle inside an active MarketSimulator.
    RiskDecision step_with_simulator(MarketSimulator& simulator,
                                     RiskGuard& guard,
                                     Ledger& ledger,
                                     MarketMakerRunStats* stats = nullptr);

    /// Runs an end-to-end simulation loop of `num_steps` steps.
    MarketMakerRunStats run_simulation(MarketSimulator& simulator,
                                       RiskGuard& guard,
                                       Ledger& ledger,
                                       std::int64_t num_steps);

    const AvellanedaStoikovConfig& config() const noexcept { return config_; }
    double current_volatility() const noexcept { return current_volatility_; }
    double current_variance() const noexcept { return ewma_variance_; }
    double remaining_horizon() const noexcept { return remaining_horizon_; }
    void set_remaining_horizon(double tau);

    const std::optional<Order>& active_bid() const noexcept { return active_bid_; }
    const std::optional<Order>& active_ask() const noexcept { return active_ask_; }
    std::vector<Order> active_orders() const;
    bool has_two_sided_quotes() const noexcept {
        return active_bid_.has_value() && active_ask_.has_value();
    }

private:
    static void sync_slot(std::optional<Order>& slot, const LimitOrderBook& book);

    AvellanedaStoikovConfig config_{};
    double remaining_horizon_ = 1.0;
    double ewma_variance_ = 2.25;
    double current_volatility_ = 1.5;
    std::optional<double> last_mid_ticks_{};
    std::size_t vol_observations_ = 0;

    std::optional<Order> active_bid_{};
    std::optional<Order> active_ask_{};
};

}  // namespace yubi
