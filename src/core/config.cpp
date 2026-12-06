#include "core/config.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace yubi {
namespace {

std::string trim(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool parse_i64(const std::string& text, std::int64_t& out) {
    const std::string t = trim(text);
    if (t.empty()) {
        return false;
    }
    try {
        std::size_t idx = 0;
        const long long val = std::stoll(t, &idx, 10);
        if (idx != t.size()) {
            return false;
        }
        out = static_cast<std::int64_t>(val);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool parse_u64(const std::string& text, std::uint64_t& out) {
    const std::string t = trim(text);
    if (t.empty() || t[0] == '-') {
        return false;
    }
    try {
        std::size_t idx = 0;
        const unsigned long long val = std::stoull(t, &idx, 10);
        if (idx != t.size()) {
            return false;
        }
        out = static_cast<std::uint64_t>(val);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool parse_int(const std::string& text, int& out) {
    std::int64_t val = 0;
    if (!parse_i64(text, val)) {
        return false;
    }
    if (val < -2147483648LL || val > 2147483647LL) {
        return false;
    }
    out = static_cast<int>(val);
    return true;
}

bool parse_double(const std::string& text, double& out) {
    const std::string t = trim(text);
    if (t.empty()) {
        return false;
    }
    try {
        std::size_t idx = 0;
        const double val = std::stod(t, &idx);
        if (idx != t.size() || !std::isfinite(val)) {
            return false;
        }
        out = val;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool parse_u64_list(const std::string& text, std::vector<std::uint64_t>& out) {
    out.clear();
    std::stringstream ss(text);
    std::string item;
    while (std::getline(ss, item, ',')) {
        const std::string t = trim(item);
        if (t.empty()) {
            return false;
        }
        std::uint64_t v = 0;
        if (!parse_u64(t, v)) {
            return false;
        }
        out.push_back(v);
    }
    return !out.empty();
}

bool apply_key_value(SystemConfig& cfg,
                     const std::string& section,
                     const std::string& raw_key,
                     const std::string& raw_value,
                     std::string& error) {
    const std::string key = to_lower_ascii(raw_key);
    const std::string full_key =
        (key.find('.') == std::string::npos && !section.empty())
            ? (to_lower_ascii(section) + "." + key)
            : key;
    const std::string val = trim(raw_value);

    // Simulation fields
    if (full_key == "simulation.seed") {
        return parse_u64(val, cfg.simulation.seed) ||
               (error = "invalid simulation.seed: " + val, false);
    }
    if (full_key == "simulation.num_steps") {
        return parse_i64(val, cfg.simulation.num_steps) ||
               (error = "invalid simulation.num_steps: " + val, false);
    }
    if (full_key == "simulation.initial_mid_tick") {
        return parse_i64(val, cfg.simulation.initial_mid_tick) ||
               (error = "invalid simulation.initial_mid_tick: " + val, false);
    }
    if (full_key == "simulation.tick_size") {
        return parse_double(val, cfg.simulation.tick_size) ||
               (error = "invalid simulation.tick_size: " + val, false);
    }
    if (full_key == "simulation.regime") {
        MarketRegime r = MarketRegime::Normal;
        if (!parse_market_regime(val, r)) {
            error = "invalid simulation.regime: " + val;
            return false;
        }
        apply_regime_preset(cfg.simulation, r);
        return true;
    }
    if (full_key == "simulation.base_volatility") {
        return parse_double(val, cfg.simulation.base_volatility) ||
               (error = "invalid simulation.base_volatility: " + val, false);
    }
    if (full_key == "simulation.vol_clustering_alpha") {
        return parse_double(val, cfg.simulation.vol_clustering_alpha) ||
               (error = "invalid simulation.vol_clustering_alpha: " + val, false);
    }
    if (full_key == "simulation.vol_clustering_beta") {
        return parse_double(val, cfg.simulation.vol_clustering_beta) ||
               (error = "invalid simulation.vol_clustering_beta: " + val, false);
    }
    if (full_key == "simulation.jump_probability") {
        return parse_double(val, cfg.simulation.jump_probability) ||
               (error = "invalid simulation.jump_probability: " + val, false);
    }
    if (full_key == "simulation.jump_std_ticks") {
        return parse_double(val, cfg.simulation.jump_std_ticks) ||
               (error = "invalid simulation.jump_std_ticks: " + val, false);
    }
    if (full_key == "simulation.drift_ticks") {
        return parse_double(val, cfg.simulation.drift_ticks) ||
               (error = "invalid simulation.drift_ticks: " + val, false);
    }
    if (full_key == "simulation.flow_impact_coefficient") {
        return parse_double(val, cfg.simulation.flow_impact_coefficient) ||
               (error = "invalid simulation.flow_impact_coefficient: " + val, false);
    }
    if (full_key == "simulation.noise_trader_rate") {
        return parse_double(val, cfg.simulation.noise_trader_rate) ||
               (error = "invalid simulation.noise_trader_rate: " + val, false);
    }
    if (full_key == "simulation.informed_trader_rate") {
        return parse_double(val, cfg.simulation.informed_trader_rate) ||
               (error = "invalid simulation.informed_trader_rate: " + val, false);
    }
    if (full_key == "simulation.momentum_trader_rate") {
        return parse_double(val, cfg.simulation.momentum_trader_rate) ||
               (error = "invalid simulation.momentum_trader_rate: " + val, false);
    }
    if (full_key == "simulation.spoofing_trader_rate") {
        return parse_double(val, cfg.simulation.spoofing_trader_rate) ||
               (error = "invalid simulation.spoofing_trader_rate: " + val, false);
    }

    // Risk fields
    if (full_key == "risk.max_long_inventory") {
        return parse_i64(val, cfg.risk.max_long_inventory) ||
               (error = "invalid risk.max_long_inventory: " + val, false);
    }
    if (full_key == "risk.max_short_inventory") {
        return parse_i64(val, cfg.risk.max_short_inventory) ||
               (error = "invalid risk.max_short_inventory: " + val, false);
    }
    if (full_key == "risk.max_order_quantity") {
        return parse_i64(val, cfg.risk.max_order_quantity) ||
               (error = "invalid risk.max_order_quantity: " + val, false);
    }
    if (full_key == "risk.max_notional_exposure_ticks") {
        std::int64_t ticks = 0;
        if (!parse_i64(val, ticks)) {
            error = "invalid risk.max_notional_exposure_ticks: " + val;
            return false;
        }
        try {
            cfg.risk.max_notional_exposure_fp = detail::checked_mul_i64(ticks, kMoneyScale);
        } catch (const std::overflow_error&) {
            error = "risk.max_notional_exposure_ticks overflows MoneyFp";
            return false;
        }
        return true;
    }
    if (full_key == "risk.max_market_data_staleness") {
        return parse_i64(val, cfg.risk.max_market_data_staleness) ||
               (error = "invalid risk.max_market_data_staleness: " + val, false);
    }
    if (full_key == "risk.max_loss_threshold_ticks") {
        std::int64_t ticks = 0;
        if (!parse_i64(val, ticks)) {
            error = "invalid risk.max_loss_threshold_ticks: " + val;
            return false;
        }
        try {
            cfg.risk.max_loss_threshold_fp = detail::checked_mul_i64(ticks, kMoneyScale);
        } catch (const std::overflow_error&) {
            error = "risk.max_loss_threshold_ticks overflows MoneyFp";
            return false;
        }
        return true;
    }
    if (full_key == "risk.self_trade_policy") {
        return parse_self_trade_policy(val, cfg.risk.self_trade_policy) ||
               (error = "invalid risk.self_trade_policy: " + val, false);
    }

    // Accounting fields
    if (full_key == "accounting.initial_cash_ticks") {
        std::int64_t ticks = 0;
        if (!parse_i64(val, ticks)) {
            error = "invalid accounting.initial_cash_ticks: " + val;
            return false;
        }
        try {
            cfg.accounting.initial_cash_fp = detail::checked_mul_i64(ticks, kMoneyScale);
        } catch (const std::overflow_error&) {
            error = "accounting.initial_cash_ticks overflows MoneyFp";
            return false;
        }
        return true;
    }
    if (full_key == "accounting.maker_fee_bps") {
        return parse_i64(val, cfg.accounting.maker_fee_bps) ||
               (error = "invalid accounting.maker_fee_bps: " + val, false);
    }
    if (full_key == "accounting.taker_fee_bps") {
        return parse_i64(val, cfg.accounting.taker_fee_bps) ||
               (error = "invalid accounting.taker_fee_bps: " + val, false);
    }

    // Strategy fields
    if (full_key == "strategy.kind") {
        return parse_strategy_kind(val, cfg.strategy.kind) ||
               (error = "invalid strategy.kind: " + val, false);
    }
    if (full_key == "strategy.fixed_half_spread_ticks") {
        return parse_i64(val, cfg.strategy.fixed_half_spread_ticks) ||
               (error = "invalid strategy.fixed_half_spread_ticks: " + val, false);
    }
    if (full_key == "strategy.base_quote_size") {
        return parse_i64(val, cfg.strategy.base_quote_size) ||
               (error = "invalid strategy.base_quote_size: " + val, false);
    }
    if (full_key == "strategy.gamma") {
        return parse_double(val, cfg.strategy.gamma) ||
               (error = "invalid strategy.gamma: " + val, false);
    }
    if (full_key == "strategy.kappa") {
        return parse_double(val, cfg.strategy.kappa) ||
               (error = "invalid strategy.kappa: " + val, false);
    }
    if (full_key == "strategy.horizon_tau") {
        return parse_double(val, cfg.strategy.horizon_tau) ||
               (error = "invalid strategy.horizon_tau: " + val, false);
    }
    if (full_key == "strategy.deadband_ticks") {
        return parse_i64(val, cfg.strategy.deadband_ticks) ||
               (error = "invalid strategy.deadband_ticks: " + val, false);
    }
    if (full_key == "strategy.size_deadband") {
        return parse_i64(val, cfg.strategy.size_deadband) ||
               (error = "invalid strategy.size_deadband: " + val, false);
    }
    if (full_key == "strategy.toxicity_spread_multiplier") {
        return parse_double(val, cfg.strategy.toxicity_spread_multiplier) ||
               (error = "invalid strategy.toxicity_spread_multiplier: " + val, false);
    }
    if (full_key == "strategy.toxicity_withdraw_threshold") {
        return parse_double(val, cfg.strategy.toxicity_withdraw_threshold) ||
               (error = "invalid strategy.toxicity_withdraw_threshold: " + val, false);
    }
    if (full_key == "strategy.obi_depth_levels") {
        return parse_int(val, cfg.strategy.obi_depth_levels) ||
               (error = "invalid strategy.obi_depth_levels: " + val, false);
    }
    if (full_key == "strategy.ewma_vol_lambda") {
        return parse_double(val, cfg.strategy.ewma_vol_lambda) ||
               (error = "invalid strategy.ewma_vol_lambda: " + val, false);
    }

    if (full_key == "strategy.convex_inventory_penalty_weight") {
        return parse_double(val, cfg.strategy.convex_inventory_penalty_weight) ||
               (error = "invalid strategy.convex_inventory_penalty_weight: " + val, false);
    }
    if (full_key == "strategy.inventory_target_reversion_weight") {
        return parse_double(val, cfg.strategy.inventory_target_reversion_weight) ||
               (error = "invalid strategy.inventory_target_reversion_weight: " + val, false);
    }
    if (full_key == "strategy.dynamic_vol_inventory_skew_weight") {
        return parse_double(val, cfg.strategy.dynamic_vol_inventory_skew_weight) ||
               (error = "invalid strategy.dynamic_vol_inventory_skew_weight: " + val, false);
    }
    if (full_key == "strategy.toxicity_inventory_skew_weight") {
        return parse_double(val, cfg.strategy.toxicity_inventory_skew_weight) ||
               (error = "invalid strategy.toxicity_inventory_skew_weight: " + val, false);
    }
    if (full_key == "strategy.inventory_size_exponent") {
        return parse_double(val, cfg.strategy.inventory_size_exponent) ||
               (error = "invalid strategy.inventory_size_exponent: " + val, false);
    }

    // Evaluation fields
    if (full_key == "evaluation.calibration_seeds") {
        return parse_u64_list(val, cfg.evaluation.calibration_seeds) ||
               (error = "invalid evaluation.calibration_seeds: " + val, false);
    }
    if (full_key == "evaluation.evaluation_seeds") {
        return parse_u64_list(val, cfg.evaluation.evaluation_seeds) ||
               (error = "invalid evaluation.evaluation_seeds: " + val, false);
    }
    if (full_key == "evaluation.markout_horizon_steps") {
        return parse_i64(val, cfg.evaluation.markout_horizon_steps) ||
               (error = "invalid evaluation.markout_horizon_steps: " + val, false);
    }
    if (full_key == "evaluation.sharpe_sampling_interval") {
        return parse_i64(val, cfg.evaluation.sharpe_sampling_interval) ||
               (error = "invalid evaluation.sharpe_sampling_interval: " + val, false);
    }
    if (full_key == "evaluation.output_dir") {
        if (val.empty()) {
            error = "evaluation.output_dir cannot be empty";
            return false;
        }
        cfg.evaluation.output_dir = val;
        return true;
    }

    error = "unknown configuration key: " + full_key;
    return false;
}

std::string strip_comment(const std::string& line) {
    const std::size_t hash_pos = line.find('#');
    const std::size_t semi_pos = line.find(';');
    const std::size_t cut = std::min(hash_pos, semi_pos);
    return cut == std::string::npos ? line : line.substr(0, cut);
}

}  // namespace

ValidationResult validate_config(const SystemConfig& cfg) {
    ValidationResult res;

    // Simulation checks
    if (cfg.simulation.num_steps <= 0) {
        res.add_error("simulation.num_steps must be > 0");
    }
    if (cfg.simulation.initial_mid_tick <= 0) {
        res.add_error("simulation.initial_mid_tick must be > 0");
    }
    if (!std::isfinite(cfg.simulation.tick_size) || cfg.simulation.tick_size <= 0.0) {
        res.add_error("simulation.tick_size must be finite and > 0");
    }
    if (!std::isfinite(cfg.simulation.base_volatility) || cfg.simulation.base_volatility < 0.0) {
        res.add_error("simulation.base_volatility must be finite and >= 0");
    }
    if (!std::isfinite(cfg.simulation.vol_clustering_alpha) ||
        cfg.simulation.vol_clustering_alpha < 0.0) {
        res.add_error("simulation.vol_clustering_alpha must be finite and >= 0");
    }
    if (!std::isfinite(cfg.simulation.vol_clustering_beta) ||
        cfg.simulation.vol_clustering_beta < 0.0) {
        res.add_error("simulation.vol_clustering_beta must be finite and >= 0");
    }
    if (cfg.simulation.vol_clustering_alpha + cfg.simulation.vol_clustering_beta >= 1.0) {
        res.add_error("simulation.vol_clustering_alpha + vol_clustering_beta must be < 1.0");
    }
    if (!std::isfinite(cfg.simulation.jump_probability) ||
        cfg.simulation.jump_probability < 0.0 || cfg.simulation.jump_probability > 1.0) {
        res.add_error("simulation.jump_probability must be within [0.0, 1.0]");
    }
    if (!std::isfinite(cfg.simulation.jump_std_ticks) || cfg.simulation.jump_std_ticks < 0.0) {
        res.add_error("simulation.jump_std_ticks must be finite and >= 0");
    }
    if (!std::isfinite(cfg.simulation.drift_ticks)) {
        res.add_error("simulation.drift_ticks must be finite");
    }
    if (!std::isfinite(cfg.simulation.flow_impact_coefficient) ||
        cfg.simulation.flow_impact_coefficient < 0.0 ||
        cfg.simulation.flow_impact_coefficient > 10.0) {
        res.add_error("simulation.flow_impact_coefficient must be within [0, 10]");
    }
    if (!std::isfinite(cfg.simulation.noise_trader_rate) ||
        cfg.simulation.noise_trader_rate < 0.0) {
        res.add_error("simulation.noise_trader_rate must be >= 0");
    }
    if (!std::isfinite(cfg.simulation.informed_trader_rate) ||
        cfg.simulation.informed_trader_rate < 0.0) {
        res.add_error("simulation.informed_trader_rate must be >= 0");
    }
    if (!std::isfinite(cfg.simulation.momentum_trader_rate) ||
        cfg.simulation.momentum_trader_rate < 0.0) {
        res.add_error("simulation.momentum_trader_rate must be >= 0");
    }
    if (!std::isfinite(cfg.simulation.spoofing_trader_rate) ||
        cfg.simulation.spoofing_trader_rate < 0.0) {
        res.add_error("simulation.spoofing_trader_rate must be >= 0");
    }

    // Risk checks
    if (cfg.risk.max_long_inventory <= 0) {
        res.add_error("risk.max_long_inventory must be > 0");
    }
    if (cfg.risk.max_short_inventory <= 0) {
        res.add_error("risk.max_short_inventory must be > 0");
    }
    if (cfg.risk.max_order_quantity <= 0) {
        res.add_error("risk.max_order_quantity must be > 0");
    }
    if (cfg.risk.max_order_quantity > cfg.risk.max_long_inventory ||
        cfg.risk.max_order_quantity > cfg.risk.max_short_inventory) {
        res.add_error("risk.max_order_quantity must not exceed long/short inventory limits");
    }
    if (cfg.risk.max_notional_exposure_fp <= 0) {
        res.add_error("risk.max_notional_exposure_fp must be > 0");
    }
    if (cfg.risk.max_market_data_staleness < 0) {
        res.add_error("risk.max_market_data_staleness must be >= 0");
    }
    if (cfg.risk.max_loss_threshold_fp <= 0) {
        res.add_error("risk.max_loss_threshold_fp must be > 0");
    }

    // Strategy checks
    if (cfg.strategy.fixed_half_spread_ticks < 1) {
        res.add_error("strategy.fixed_half_spread_ticks must be >= 1");
    }
    if (cfg.strategy.base_quote_size <= 0) {
        res.add_error("strategy.base_quote_size must be > 0");
    }
    if (cfg.strategy.base_quote_size > cfg.risk.max_order_quantity) {
        res.add_error("strategy.base_quote_size must not exceed risk.max_order_quantity");
    }
    if (!std::isfinite(cfg.strategy.gamma) || cfg.strategy.gamma <= 0.0) {
        res.add_error("strategy.gamma must be finite and > 0");
    }
    if (!std::isfinite(cfg.strategy.kappa) || cfg.strategy.kappa <= 0.0) {
        res.add_error("strategy.kappa must be finite and > 0");
    }
    if (!std::isfinite(cfg.strategy.horizon_tau) || cfg.strategy.horizon_tau <= 0.0) {
        res.add_error("strategy.horizon_tau must be finite and > 0");
    }
    if (cfg.strategy.deadband_ticks < 0) {
        res.add_error("strategy.deadband_ticks must be >= 0");
    }
    if (cfg.strategy.size_deadband < 0) {
        res.add_error("strategy.size_deadband must be >= 0");
    }
    if (!std::isfinite(cfg.strategy.toxicity_spread_multiplier) ||
        cfg.strategy.toxicity_spread_multiplier < 0.0) {
        res.add_error("strategy.toxicity_spread_multiplier must be finite and >= 0");
    }
    if (!std::isfinite(cfg.strategy.toxicity_withdraw_threshold) ||
        cfg.strategy.toxicity_withdraw_threshold <= 0.0) {
        res.add_error("strategy.toxicity_withdraw_threshold must be finite and > 0");
    }
    if (cfg.strategy.obi_depth_levels < 1) {
        res.add_error("strategy.obi_depth_levels must be >= 1");
    }
    if (!std::isfinite(cfg.strategy.ewma_vol_lambda) ||
        cfg.strategy.ewma_vol_lambda <= 0.0 || cfg.strategy.ewma_vol_lambda >= 1.0) {
        res.add_error("strategy.ewma_vol_lambda must be strictly within (0.0, 1.0)");
    }

    for (const double w : {cfg.strategy.convex_inventory_penalty_weight,
                           cfg.strategy.inventory_target_reversion_weight,
                           cfg.strategy.dynamic_vol_inventory_skew_weight,
                           cfg.strategy.toxicity_inventory_skew_weight}) {
        if (!std::isfinite(w) || w < 0.0 || w > 10.0) {
            res.add_error("strategy inventory-control weights must be within [0, 10]");
        }
    }
    if (!std::isfinite(cfg.strategy.inventory_size_exponent) ||
        cfg.strategy.inventory_size_exponent < 1.0 || cfg.strategy.inventory_size_exponent > 4.0) {
        res.add_error("strategy.inventory_size_exponent must be within [1, 4]");
    }

    // Evaluation checks
    if (cfg.evaluation.calibration_seeds.empty()) {
        res.add_error("evaluation.calibration_seeds must not be empty");
    }
    if (cfg.evaluation.evaluation_seeds.empty()) {
        res.add_error("evaluation.evaluation_seeds must not be empty");
    }
    if (cfg.evaluation.markout_horizon_steps < 1) {
        res.add_error("evaluation.markout_horizon_steps must be >= 1");
    }
    if (cfg.evaluation.sharpe_sampling_interval < 1) {
        res.add_error("evaluation.sharpe_sampling_interval must be >= 1");
    }
    if (cfg.evaluation.output_dir.empty()) {
        res.add_error("evaluation.output_dir must not be empty");
    }

    return res;
}

void apply_regime_preset(SimulationConfig& sim_cfg, MarketRegime regime) {
    sim_cfg.regime = regime;
    switch (regime) {
        case MarketRegime::Normal:
            sim_cfg.base_volatility = 1.5;
            sim_cfg.jump_probability = 0.001;
            sim_cfg.jump_std_ticks = 8.0;
            sim_cfg.drift_ticks = 0.0;
            sim_cfg.noise_trader_rate = 1.2;
            sim_cfg.informed_trader_rate = 0.20;
            sim_cfg.momentum_trader_rate = 0.20;
            sim_cfg.spoofing_trader_rate = 0.05;
            break;
        case MarketRegime::HighVolatility:
            sim_cfg.base_volatility = 4.5;
            sim_cfg.jump_probability = 0.005;
            sim_cfg.jump_std_ticks = 14.0;
            sim_cfg.drift_ticks = 0.0;
            sim_cfg.noise_trader_rate = 1.8;
            sim_cfg.informed_trader_rate = 0.30;
            sim_cfg.momentum_trader_rate = 0.45;
            sim_cfg.spoofing_trader_rate = 0.15;
            break;
        case MarketRegime::PriceJump:
            sim_cfg.base_volatility = 1.8;
            sim_cfg.jump_probability = 0.025;
            sim_cfg.jump_std_ticks = 30.0;
            sim_cfg.drift_ticks = 0.0;
            sim_cfg.noise_trader_rate = 1.1;
            sim_cfg.informed_trader_rate = 0.50;
            sim_cfg.momentum_trader_rate = 0.35;
            sim_cfg.spoofing_trader_rate = 0.10;
            break;
        case MarketRegime::HighToxicity:
            sim_cfg.base_volatility = 2.0;
            sim_cfg.jump_probability = 0.005;
            sim_cfg.jump_std_ticks = 12.0;
            sim_cfg.drift_ticks = 0.0;
            sim_cfg.noise_trader_rate = 0.7;
            sim_cfg.informed_trader_rate = 1.10;
            sim_cfg.momentum_trader_rate = 0.30;
            sim_cfg.spoofing_trader_rate = 0.15;
            break;
        case MarketRegime::SpoofingHeavy:
            sim_cfg.base_volatility = 1.8;
            sim_cfg.jump_probability = 0.002;
            sim_cfg.jump_std_ticks = 10.0;
            sim_cfg.drift_ticks = 0.0;
            sim_cfg.noise_trader_rate = 1.0;
            sim_cfg.informed_trader_rate = 0.25;
            sim_cfg.momentum_trader_rate = 0.35;
            sim_cfg.spoofing_trader_rate = 1.20;
            break;
        case MarketRegime::StrongUptrend:
            sim_cfg.base_volatility = 2.0;
            sim_cfg.jump_probability = 0.003;
            sim_cfg.jump_std_ticks = 10.0;
            sim_cfg.drift_ticks = 0.25;
            sim_cfg.noise_trader_rate = 1.0;
            sim_cfg.informed_trader_rate = 0.40;
            sim_cfg.momentum_trader_rate = 0.80;
            sim_cfg.spoofing_trader_rate = 0.10;
            break;
        case MarketRegime::StrongDowntrend:
            sim_cfg.base_volatility = 2.0;
            sim_cfg.jump_probability = 0.003;
            sim_cfg.jump_std_ticks = 10.0;
            sim_cfg.drift_ticks = -0.25;
            sim_cfg.noise_trader_rate = 1.0;
            sim_cfg.informed_trader_rate = 0.40;
            sim_cfg.momentum_trader_rate = 0.80;
            sim_cfg.spoofing_trader_rate = 0.10;
            break;
        case MarketRegime::CombinedAdversarial:
            sim_cfg.base_volatility = 3.8;
            sim_cfg.jump_probability = 0.015;
            sim_cfg.jump_std_ticks = 22.0;
            sim_cfg.drift_ticks = 0.05;
            sim_cfg.noise_trader_rate = 0.8;
            sim_cfg.informed_trader_rate = 1.00;
            sim_cfg.momentum_trader_rate = 0.65;
            sim_cfg.spoofing_trader_rate = 1.00;
            break;
    }
}

bool parse_market_regime(const std::string& text, MarketRegime& out) {
    const std::string k = to_lower_ascii(trim(text));
    if (k == "normal") {
        out = MarketRegime::Normal;
        return true;
    }
    if (k == "high_volatility" || k == "highvolatility") {
        out = MarketRegime::HighVolatility;
        return true;
    }
    if (k == "price_jump" || k == "pricejump" || k == "sudden_price_jumps") {
        out = MarketRegime::PriceJump;
        return true;
    }
    if (k == "high_toxicity" || k == "hightoxicity" || k == "informed_heavy") {
        out = MarketRegime::HighToxicity;
        return true;
    }
    if (k == "spoofing_heavy" || k == "spoofingheavy") {
        out = MarketRegime::SpoofingHeavy;
        return true;
    }
    if (k == "strong_uptrend" || k == "stronguptrend") {
        out = MarketRegime::StrongUptrend;
        return true;
    }
    if (k == "strong_downtrend" || k == "strongdowntrend") {
        out = MarketRegime::StrongDowntrend;
        return true;
    }
    if (k == "combined_adversarial" || k == "combinedadversarial") {
        out = MarketRegime::CombinedAdversarial;
        return true;
    }
    return false;
}

bool parse_strategy_kind(const std::string& text, StrategyKind& out) {
    const std::string k = to_lower_ascii(trim(text));
    if (k == "fixed_spread" || k == "fixedspread") {
        out = StrategyKind::FixedSpread;
        return true;
    }
    if (k == "avellaneda_stoikov" || k == "avellanedastoikov") {
        out = StrategyKind::AvellanedaStoikov;
        return true;
    }
    if (k == "enhanced_adversarial" || k == "enhancedadversarial" || k == "enhanced") {
        out = StrategyKind::EnhancedAdversarial;
        return true;
    }
    return false;
}

bool parse_self_trade_policy(const std::string& text, SelfTradePolicy& out) {
    const std::string k = to_lower_ascii(trim(text));
    if (k == "cancel_newest" || k == "cancelnewest") {
        out = SelfTradePolicy::CancelNewest;
        return true;
    }
    if (k == "cancel_oldest" || k == "canceloldest") {
        out = SelfTradePolicy::CancelOldest;
        return true;
    }
    if (k == "reject_incoming" || k == "rejectincoming") {
        out = SelfTradePolicy::RejectIncoming;
        return true;
    }
    return false;
}

bool load_config_file(const std::string& path, SystemConfig& cfg, std::string& error) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        error = "failed to open config file: " + path;
        return false;
    }

    SystemConfig loaded = cfg;
    std::string section;
    std::string raw_line;
    std::size_t line_no = 0;

    while (std::getline(ifs, raw_line)) {
        ++line_no;
        const std::string line = trim(strip_comment(raw_line));
        if (line.empty()) {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            section = trim(line.substr(1, line.size() - 2));
            continue;
        }
        const std::size_t eq_pos = line.find('=');
        if (eq_pos == std::string::npos) {
            error = path + ":" + std::to_string(line_no) + ": expected key = value";
            return false;
        }
        const std::string key = trim(line.substr(0, eq_pos));
        const std::string value = trim(line.substr(eq_pos + 1));
        if (key.empty()) {
            error = path + ":" + std::to_string(line_no) + ": empty key";
            return false;
        }
        std::string kv_err;
        if (!apply_key_value(loaded, section, key, value, kv_err)) {
            error = path + ":" + std::to_string(line_no) + ": " + kv_err;
            return false;
        }
    }

    const ValidationResult validation = validate_config(loaded);
    if (!validation.ok) {
        error = path + ": validation failed: " + validation.errors.front();
        return false;
    }

    cfg = std::move(loaded);
    return true;
}

bool load_scenarios_file(const std::string& path,
                         const SystemConfig& base_cfg,
                         std::vector<NamedScenarioConfig>& out_scenarios,
                         std::string& error) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        error = "failed to open scenarios file: " + path;
        return false;
    }

    out_scenarios.clear();
    bool in_scenario = false;
    NamedScenarioConfig current{};
    std::string raw_line;
    std::size_t line_no = 0;

    auto flush_current = [&]() -> bool {
        if (!in_scenario) {
            return true;
        }
        const ValidationResult validation = validate_config(current.config);
        if (!validation.ok) {
            error = path + ": scenario [" + current.name + "] invalid: " +
                    validation.errors.front();
            return false;
        }
        out_scenarios.push_back(std::move(current));
        return true;
    };

    while (std::getline(ifs, raw_line)) {
        ++line_no;
        const std::string line = trim(strip_comment(raw_line));
        if (line.empty()) {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            if (!flush_current()) {
                return false;
            }
            const std::string name = trim(line.substr(1, line.size() - 2));
            if (name.empty()) {
                error = path + ":" + std::to_string(line_no) + ": empty scenario header";
                return false;
            }
            current = NamedScenarioConfig{name, base_cfg};
            in_scenario = true;
            continue;
        }
        if (!in_scenario) {
            error = path + ":" + std::to_string(line_no) +
                    ": key=value outside [scenario] section";
            return false;
        }
        const std::size_t eq_pos = line.find('=');
        if (eq_pos == std::string::npos) {
            error = path + ":" + std::to_string(line_no) + ": expected key = value";
            return false;
        }
        const std::string key = trim(line.substr(0, eq_pos));
        const std::string value = trim(line.substr(eq_pos + 1));
        std::string kv_err;
        if (!apply_key_value(current.config, "", key, value, kv_err)) {
            error = path + ":" + std::to_string(line_no) + ": " + kv_err;
            return false;
        }
    }

    if (!flush_current()) {
        return false;
    }
    if (out_scenarios.empty()) {
        error = path + ": no scenarios defined";
        return false;
    }
    return true;
}

}  // namespace yubi
