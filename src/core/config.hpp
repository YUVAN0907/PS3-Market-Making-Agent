#pragma once

#include "core/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace yubi {

struct SimulationConfig {
    std::uint64_t seed = 42;
    std::int64_t num_steps = 10'000;
    PriceTick initial_mid_tick = 10'000;
    double tick_size = 0.01;
    MarketRegime regime = MarketRegime::Normal;

    // Latent price process parameters (expressed in ticks per step)
    double base_volatility = 1.5;
    double vol_clustering_alpha = 0.10;
    double vol_clustering_beta = 0.85;
    double jump_probability = 0.002;
    double jump_std_ticks = 12.0;
    double drift_ticks = 0.0;
    // Public signed executed volume impact coefficient (ticks per unit).
    double flow_impact_coefficient = 0.10;

    // Trader category arrival intensities / weights (orders per step)
    double noise_trader_rate = 1.2;
    double informed_trader_rate = 0.25;
    double momentum_trader_rate = 0.25;
    double spoofing_trader_rate = 0.10;
};

struct RiskConfig {
    Quantity max_long_inventory = 100;
    Quantity max_short_inventory = 100;
    Quantity max_order_quantity = 20;
    MoneyFp max_notional_exposure_fp = 5'000'000LL * kMoneyScale;
    Timestamp max_market_data_staleness = 50;
    MoneyFp max_loss_threshold_fp = 50'000LL * kMoneyScale;
    SelfTradePolicy self_trade_policy = SelfTradePolicy::CancelNewest;
};

struct AccountingConfig {
    MoneyFp initial_cash_fp = 0;
    std::int64_t maker_fee_bps = 0;  // Negative = rebate, positive = fee
    std::int64_t taker_fee_bps = 2;
};

struct StrategyConfig {
    StrategyKind kind = StrategyKind::EnhancedAdversarial;
    PriceTick fixed_half_spread_ticks = 2;
    Quantity base_quote_size = 5;

    // Avellaneda-Stoikov baseline parameters
    double gamma = 0.05;
    double kappa = 1.5;
    double horizon_tau = 1.0;

    // Enhanced adversarial market-maker parameters
    PriceTick deadband_ticks = 1;
    Quantity size_deadband = 2;
    double toxicity_spread_multiplier = 2.0;
    double toxicity_withdraw_threshold = 0.85;
    int obi_depth_levels = 5;
    double ewma_vol_lambda = 0.94;

    // Inventory-control extensions (0 / 1.0 reproduces the baseline behaviour)
    double convex_inventory_penalty_weight = 0.0;
    double inventory_target_reversion_weight = 0.0;
    double dynamic_vol_inventory_skew_weight = 0.0;
    double toxicity_inventory_skew_weight = 0.0;
    double inventory_size_exponent = 1.0;
};

struct EvaluationConfig {
    std::vector<std::uint64_t> calibration_seeds{42, 101, 202};
    std::vector<std::uint64_t> evaluation_seeds{1001, 2002, 3003, 4004, 5005};
    std::int64_t markout_horizon_steps = 10;
    std::int64_t sharpe_sampling_interval = 50;
    std::string output_dir = "results";
};

struct SystemConfig {
    SimulationConfig simulation{};
    RiskConfig risk{};
    AccountingConfig accounting{};
    StrategyConfig strategy{};
    EvaluationConfig evaluation{};
};

struct ValidationResult {
    bool ok = true;
    std::vector<std::string> errors;

    void add_error(std::string msg) {
        ok = false;
        errors.push_back(std::move(msg));
    }
};

/// Validates all numeric bounds, stability conditions, and cross-field invariants.
ValidationResult validate_config(const SystemConfig& cfg);

/// Applies documented parameter defaults for a named market regime.
void apply_regime_preset(SimulationConfig& sim_cfg, MarketRegime regime);

/// Parses a MarketRegime from string (case-insensitive snake_case or PascalCase).
bool parse_market_regime(const std::string& text, MarketRegime& out);

/// Parses a StrategyKind from string.
bool parse_strategy_kind(const std::string& text, StrategyKind& out);

/// Parses a SelfTradePolicy from string.
bool parse_self_trade_policy(const std::string& text, SelfTradePolicy& out);

/// Loads key=value configuration overrides into `cfg`. Returns false with `error`
/// if the file cannot be opened, has syntax errors, unknown keys, or invalid values.
bool load_config_file(const std::string& path, SystemConfig& cfg, std::string& error);

/// Loads scenario overrides (one `[scenario_name]` section per scenario) built atop
/// `base_cfg`. Validates every loaded scenario configuration before returning.
struct NamedScenarioConfig {
    std::string name;
    SystemConfig config;
};

bool load_scenarios_file(const std::string& path,
                         const SystemConfig& base_cfg,
                         std::vector<NamedScenarioConfig>& out_scenarios,
                         std::string& error);

}  // namespace yubi
