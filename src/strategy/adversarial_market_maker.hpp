#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"
#include "execution/ledger.hpp"
#include "order_book/matching_engine.hpp"
#include "order_book/order_book.hpp"
#include "risk/risk_guard.hpp"
#include "signals/market_features.hpp"
#include "signals/toxicity.hpp"
#include "simulator/market_simulator.hpp"
#include "strategy/market_maker.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace yubi {

struct AdversarialStrategyConfig {
    TraderId trader_id = kMarketMakerTraderId;
    Quantity base_quote_size = 5;

    // Avellaneda-Stoikov core parameters
    double gamma = 0.015;
    double kappa = 0.55;
    double horizon_tau = 1.0;

    // Adaptive spread & microprice adjustments
    double microprice_alpha_weight = 0.25;
    double toxicity_spread_multiplier = 2.5;
    double stress_spread_multiplier = 1.5;
    double directional_asymmetry_ticks = 2.0;
    double max_skew_ticks = 6.0;
    // Experimental convex inventory penalty: dimensionless weight multiplying
    // max_skew * sign(q) * (|q|/soft_limit)^2. Zero preserves baseline behavior.
    double convex_inventory_penalty_weight = 0.0;
    double convex_long_penalty_weight = 0.0;
    double convex_short_penalty_weight = 0.0;
    double inventory_target_reversion_weight = 0.0;
    double dynamic_vol_inventory_skew_weight = 0.0;
    double toxicity_inventory_skew_weight = 0.0;
    double inventory_size_exponent = 1.0;
    PriceTick min_half_spread_ticks = 1;
    PriceTick max_half_spread_ticks = 250;

    // Adaptive sizing, inventory management, and withdrawal thresholds
    Quantity soft_long_limit = 40;
    Quantity soft_short_limit = 40;
    double toxicity_size_decay = 0.85;
    double min_size_fraction = 0.20;
    double one_sided_toxicity_threshold = 0.55;
    double toxicity_withdraw_threshold = 0.78;
    double max_volatility_withdraw = 10.0;

    // Quote update deadbands (queue-priority preservation)
    PriceTick price_deadband_ticks = 1;
    Quantity size_deadband = 2;

    MarketFeaturesConfig feature_config{};
    ToxicityConfig toxicity_config{};

    static AdversarialStrategyConfig from_system_config(
        const SystemConfig& cfg,
        TraderId trader_id = kMarketMakerTraderId) noexcept {
        AdversarialStrategyConfig out;
        out.trader_id = trader_id;
        out.base_quote_size = cfg.strategy.base_quote_size;
        out.horizon_tau = cfg.strategy.horizon_tau;
        out.price_deadband_ticks = cfg.strategy.deadband_ticks;
        out.size_deadband = cfg.strategy.size_deadband;
        out.toxicity_spread_multiplier = cfg.strategy.toxicity_spread_multiplier;
        out.toxicity_withdraw_threshold = cfg.strategy.toxicity_withdraw_threshold;
        out.convex_inventory_penalty_weight = cfg.strategy.convex_inventory_penalty_weight;
        out.inventory_target_reversion_weight = cfg.strategy.inventory_target_reversion_weight;
        out.dynamic_vol_inventory_skew_weight = cfg.strategy.dynamic_vol_inventory_skew_weight;
        out.toxicity_inventory_skew_weight = cfg.strategy.toxicity_inventory_skew_weight;
        out.inventory_size_exponent = cfg.strategy.inventory_size_exponent;
        out.soft_long_limit = std::max<Quantity>(1, cfg.risk.max_long_inventory / 2);
        out.soft_short_limit = std::max<Quantity>(1, cfg.risk.max_short_inventory / 2);
        out.feature_config = MarketFeaturesConfig::from_system_config(cfg);
        out.toxicity_config = ToxicityConfig::from_system_config(cfg);
        return out;
    }
};

struct AdaptiveQuoteDecision {
    bool quote_bid = false;
    PriceTick bid_price = kInvalidPriceTick;
    Quantity bid_size = 0;

    bool quote_ask = false;
    PriceTick ask_price = kInvalidPriceTick;
    Quantity ask_size = 0;

    double midprice_ticks = 0.0;
    double reservation_price_ticks = 0.0;
    double bid_half_spread_ticks = 0.0;
    double ask_half_spread_ticks = 0.0;
    double toxicity_score = 0.0;
    bool withdrawn_due_to_toxicity = false;
};

/// Adaptive adversarial market-making strategy combining Avellaneda-Stoikov
/// inventory control with Step 9 Market Intelligence and Toxicity signals.
class EnhancedAdversarialMarketMaker {
public:
    explicit EnhancedAdversarialMarketMaker(AdversarialStrategyConfig config = {});

    void reset();

    /// Pure quote computation from observable TopOfBook, current inventory,
    /// and a pre-computed MarketSignalSnapshot.
    AdaptiveQuoteDecision compute_target_quotes(
        const TopOfBook& tob,
        Quantity inventory,
        const MarketSignalSnapshot& signals) const noexcept;

    /// Synchronizes tracked resting orders with the authoritative LimitOrderBook.
    void sync_with_book(const LimitOrderBook& book);

    void on_order_resting(const Order& order);
    void on_cancel_acknowledged(OrderId order_id);
    void on_trade(const TradeEvent& trade);

    /// Plans cancellations and new limit orders (including one-sided quoting and
    /// full withdrawal) while preserving valid quotes within deadbands.
    QuoteOrderPlan plan_quote_updates(const TopOfBook& tob,
                                        Quantity inventory,
                                        const MarketSignalSnapshot& signals,
                                        Timestamp timestamp,
                                        OrderId& next_order_id,
                                        bool kill_switch_active = false) const;

    /// Executes one full decision cycle against MatchingEngine, RiskGuard, and Ledger.
    RiskDecision step_with_engine(const TopOfBook& tob,
                                  Timestamp timestamp,
                                  MatchingEngine& engine,
                                  RiskGuard& guard,
                                  Ledger& ledger,
                                  OrderId& next_order_id,
                                  const std::vector<TradeEvent>& step_trades = {},
                                  const std::vector<CancelAcknowledgedEvent>& step_cancels = {},
                                  MarketMakerRunStats* stats = nullptr);

    /// Executes one full decision cycle inside an active MarketSimulator.
    RiskDecision step_with_simulator(MarketSimulator& simulator,
                                     RiskGuard& guard,
                                     Ledger& ledger,
                                     const std::vector<TradeEvent>& step_trades = {},
                                     const std::vector<CancelAcknowledgedEvent>& step_cancels = {},
                                     MarketMakerRunStats* stats = nullptr);

    /// Runs an end-to-end simulation loop of `num_steps` steps.
    MarketMakerRunStats run_simulation(MarketSimulator& simulator,
                                       RiskGuard& guard,
                                       Ledger& ledger,
                                       std::int64_t num_steps);

    const AdversarialStrategyConfig& config() const noexcept { return config_; }
    const MarketSignalSnapshot& latest_signals() const noexcept {
        return signal_engine_.latest();
    }
    const std::optional<Order>& active_bid() const noexcept { return active_bid_; }
    const std::optional<Order>& active_ask() const noexcept { return active_ask_; }
    std::vector<Order> active_orders() const;
    bool has_two_sided_quotes() const noexcept {
        return active_bid_.has_value() && active_ask_.has_value();
    }

private:
    static void sync_slot(std::optional<Order>& slot, const LimitOrderBook& book);

    AdversarialStrategyConfig config_{};
    SignalEngine signal_engine_;
    std::optional<Order> active_bid_{};
    std::optional<Order> active_ask_{};
};

}  // namespace yubi
