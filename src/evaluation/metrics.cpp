#include "evaluation/metrics.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace yubi {
namespace {

double safe_ledger_net_pnl_ticks(const Ledger& ledger, const TopOfBook& tob) noexcept {
    if (tob.is_two_sided()) {
        const auto net = ledger.try_net_pnl_fp(tob.midprice_fp());
        if (net.has_value()) {
            return money_fp_to_tick_units(*net);
        }
    }
    if (ledger.last_mark_midprice_fp().has_value()) {
        const auto net = ledger.try_net_pnl_fp(*ledger.last_mark_midprice_fp());
        if (net.has_value()) {
            return money_fp_to_tick_units(*net);
        }
    }
    return money_fp_to_tick_units(ledger.net_realized_pnl_fp());
}

}  // namespace

MetricSummary summarize_samples(const std::vector<double>& samples) {
    MetricSummary s;
    std::vector<double> valid;
    valid.reserve(samples.size());
    for (double v : samples) {
        if (std::isfinite(v)) {
            valid.push_back(v);
        }
    }
    if (valid.empty()) {
        return s;
    }

    s.count = valid.size();
    double sum = 0.0;
    for (double v : valid) {
        sum += v;
    }
    s.mean = sum / static_cast<double>(s.count);

    std::sort(valid.begin(), valid.end());
    s.min_value = valid.front();
    s.max_value = valid.back();
    if (s.count % 2 == 1) {
        s.median = valid[s.count / 2];
    } else {
        s.median = 0.5 * (valid[s.count / 2 - 1] + valid[s.count / 2]);
    }

    if (s.count >= 2) {
        double sq_diff = 0.0;
        for (double v : valid) {
            const double d = v - s.mean;
            sq_diff += d * d;
        }
        s.stddev = std::sqrt(sq_diff / static_cast<double>(s.count - 1));
        s.ci95_half_width = 1.96 * s.stddev / std::sqrt(static_cast<double>(s.count));
    }

    return s;
}

AggregatedStrategyMetrics aggregate_episodes(
    const std::string& split_name,
    const std::string& scenario_name,
    StrategyKind strategy_kind,
    const std::string& strategy_name,
    const std::vector<EpisodeMetrics>& episodes) {
    AggregatedStrategyMetrics out;
    out.split_name = split_name;
    out.scenario_name = scenario_name;
    out.strategy_kind = strategy_kind;
    out.strategy_name = strategy_name;

    if (episodes.empty()) {
        return out;
    }

    auto collect = [&](auto getter) {
        std::vector<double> vals;
        vals.reserve(episodes.size());
        for (const auto& ep : episodes) {
            vals.push_back(getter(ep));
        }
        return summarize_samples(vals);
    };

    out.net_pnl_ticks = collect([](const EpisodeMetrics& e) { return e.net_pnl_ticks; });
    out.max_drawdown_ticks =
        collect([](const EpisodeMetrics& e) { return e.max_drawdown_ticks; });
    out.sharpe_per_interval =
        collect([](const EpisodeMetrics& e) { return e.sharpe_ratio_per_interval; });
    out.sharpe_per_episode =
        collect([](const EpisodeMetrics& e) { return e.sharpe_ratio_per_episode; });
    out.return_volatility_ticks =
        collect([](const EpisodeMetrics& e) { return e.return_volatility_ticks; });
    out.mean_abs_inventory =
        collect([](const EpisodeMetrics& e) { return e.mean_abs_inventory; });
    out.p95_abs_inventory = collect(
        [](const EpisodeMetrics& e) { return static_cast<double>(e.p95_abs_inventory); });
    out.p99_abs_inventory = collect(
        [](const EpisodeMetrics& e) { return static_cast<double>(e.p99_abs_inventory); });
    out.max_abs_inventory = collect(
        [](const EpisodeMetrics& e) { return static_cast<double>(e.max_abs_inventory); });
    out.mean_as_cost_ticks =
        collect([](const EpisodeMetrics& e) { return e.mean_as_cost_ticks; });
    out.markout_validity_pct =
        collect([](const EpisodeMetrics& e) { return e.markout_validity_pct; });
    out.spread_capture_ticks =
        collect([](const EpisodeMetrics& e) { return e.spread_capture_ticks; });
    out.fill_count =
        collect([](const EpisodeMetrics& e) { return static_cast<double>(e.fill_count); });
    out.fill_rate = collect([](const EpisodeMetrics& e) { return e.fill_rate; });
    out.quote_uptime_pct =
        collect([](const EpisodeMetrics& e) { return e.quote_uptime_pct; });
    out.rejection_rate_pct =
        collect([](const EpisodeMetrics& e) { return e.rejection_rate_pct; });
    out.decision_latency_us =
        collect([](const EpisodeMetrics& e) { return e.decision_latency_us; });

    return out;
}

EpisodeMetricsCollector::EpisodeMetricsCollector(std::int64_t num_steps,
                                                 std::int64_t markout_horizon_steps,
                                                 std::int64_t sharpe_sampling_interval,
                                                 TraderId maker_trader_id,
                                                 Quantity max_long_inventory,
                                                 Quantity max_short_inventory)
    : num_steps_(num_steps),
      markout_horizon_steps_(markout_horizon_steps),
      sharpe_sampling_interval_(sharpe_sampling_interval),
      maker_trader_id_(maker_trader_id),
      max_long_inventory_(std::max<Quantity>(1, max_long_inventory)),
      max_short_inventory_(std::max<Quantity>(1, max_short_inventory)) {
    if (num_steps_ < 0) {
        throw std::invalid_argument("num_steps must be >= 0");
    }
    if (markout_horizon_steps_ < 1) {
        throw std::invalid_argument("markout_horizon_steps must be >= 1");
    }
    if (sharpe_sampling_interval_ < 1) {
        throw std::invalid_argument("sharpe_sampling_interval must be >= 1");
    }
    if (num_steps_ > 0) {
        abs_inv_history_.reserve(static_cast<std::size_t>(num_steps_));
    }
}

void EpisodeMetricsCollector::resolve_markouts(std::int64_t step_index,
                                               const TopOfBook& current_tob) {
    const bool valid_book = current_tob.is_two_sided() && !current_tob.is_crossed();
    const double cur_mid = valid_book ? current_tob.midprice_ticks() : 0.0;

    while (!pending_markouts_.empty() &&
           pending_markouts_.front().target_step <= step_index) {
        const PendingMarkout pm = pending_markouts_.front();
        pending_markouts_.pop_front();
        if (pm.target_step == step_index && valid_book) {
            const double as_cost =
                static_cast<double>(pm.trade_sign) * (cur_mid - pm.fill_mid_ticks);
            weighted_as_sum_ += as_cost * static_cast<double>(pm.quantity);
            valid_as_qty_ += pm.quantity;
            ++valid_markout_fills_;
        } else {
            ++censored_markout_fills_;
        }
    }
}

void EpisodeMetricsCollector::record_fill(std::int64_t step_index,
                                          const TopOfBook& pre_fill_tob,
                                          const TradeEvent& trade) {
    if (trade.quantity <= 0) {
        return;
    }
    if (trade.buyer_id != maker_trader_id_ && trade.seller_id != maker_trader_id_) {
        return;
    }

    if (pre_fill_tob.is_two_sided() && !pre_fill_tob.is_crossed()) {
        const double fill_mid = pre_fill_tob.midprice_ticks();
        const double fill_px = static_cast<double>(trade.price);
        const double capture =
            (trade.buyer_id == maker_trader_id_) ? (fill_mid - fill_px)
                                                 : (fill_px - fill_mid);
        weighted_spread_capture_sum_ += capture * static_cast<double>(trade.quantity);
        spread_capture_qty_ += trade.quantity;

        const int sign = (trade.aggressor_side == Side::Buy) ? 1 : -1;
        pending_markouts_.push_back(PendingMarkout{
            step_index + markout_horizon_steps_,
            sign,
            fill_mid,
            trade.quantity,
        });
        attribution_fills_.push_back(PnlAttributionFill{
            trade.buyer_id == maker_trader_id_ ? Side::Buy : Side::Sell,
            trade.price, trade.quantity});
    } else {
        ++censored_markout_fills_;
    }
}

void EpisodeMetricsCollector::initialize_pnl_attribution(const TopOfBook& initial_tob,
                                                          const Ledger& ledger) {
    if (!initial_tob.is_two_sided() || initial_tob.is_crossed()) return;
    previous_attribution_mid_ticks_ = initial_tob.midprice_ticks();
    previous_attribution_inventory_ = ledger.inventory();
    previous_attribution_fees_fp_ = ledger.total_fees_fp();
    previous_attribution_net_pnl_ticks_ = money_fp_to_tick_units(
        ledger.try_net_pnl_fp(initial_tob.midprice_fp()).value_or(0));
}

void EpisodeMetricsCollector::record_submitted_order(const OrderRequest& approved_order) {
    if (approved_order.quantity > 0) {
        submitted_qty_ += approved_order.quantity;
    }
}

void EpisodeMetricsCollector::record_step_end(std::int64_t step_index,
                                              const TopOfBook& current_tob,
                                              const Ledger& ledger) {
    abs_inv_history_.push_back(std::abs(ledger.inventory()));
    const Quantity inv_for_limit = ledger.inventory();
    const double limit_fraction = inv_for_limit >= 0
        ? static_cast<double>(inv_for_limit) / static_cast<double>(max_long_inventory_)
        : static_cast<double>(-inv_for_limit) / static_cast<double>(max_short_inventory_);
    if (limit_fraction >= 0.5) ++half_limit_steps_;
    if (limit_fraction >= 0.8) ++eighty_limit_steps_;
    const double current_mid = (current_tob.is_two_sided() && !current_tob.is_crossed())
                                   ? current_tob.midprice_ticks()
                                   : previous_attribution_mid_ticks_;
    if (previous_attribution_mid_ticks_ > 0.0 && current_mid > 0.0) {
        const MoneyFp current_mid_fp = static_cast<MoneyFp>(std::llround(
            current_mid * static_cast<double>(kMoneyScale)));
        const MoneyFp previous_mid_fp = static_cast<MoneyFp>(std::llround(
            previous_attribution_mid_ticks_ * static_cast<double>(kMoneyScale)));
        const auto interval = attribute_pnl_interval(
            maker_trader_id_, previous_attribution_inventory_, previous_mid_fp,
            current_mid_fp, attribution_fills_,
            ledger.total_fees_fp() - previous_attribution_fees_fp_);
        if (previous_attribution_inventory_ > 0) {
            long_carry_pnl_ += interval.inventory_holding_pnl;
        } else if (previous_attribution_inventory_ < 0) {
            short_carry_pnl_ += interval.inventory_holding_pnl;
        }
        const double mark_delta = current_mid - previous_attribution_mid_ticks_;
        if (previous_attribution_inventory_ != 0 && mark_delta != 0.0 &&
            ((previous_attribution_inventory_ > 0) == (mark_delta > 0.0))) {
            directional_carry_pnl_ += interval.inventory_holding_pnl;
        } else if (previous_attribution_inventory_ != 0 && mark_delta != 0.0) {
            counter_directional_carry_pnl_ += interval.inventory_holding_pnl;
        }
        const double previous_limit_fraction = previous_attribution_inventory_ >= 0
            ? static_cast<double>(previous_attribution_inventory_) / max_long_inventory_
            : static_cast<double>(-previous_attribution_inventory_) / max_short_inventory_;
        if (previous_limit_fraction >= 0.5) high_exposure_carry_pnl_ += interval.inventory_holding_pnl;
        else low_exposure_carry_pnl_ += interval.inventory_holding_pnl;
        pnl_attribution_.spread_capture += interval.spread_capture;
        pnl_attribution_.other_trading_pnl += interval.other_trading_pnl;
        pnl_attribution_.adverse_selection_cost += interval.adverse_selection_cost;
        pnl_attribution_.inventory_holding_pnl += interval.inventory_holding_pnl;
        pnl_attribution_.fees_paid += interval.fees_paid;
        previous_attribution_mid_ticks_ = current_mid;
        previous_attribution_inventory_ = ledger.inventory();
        previous_attribution_fees_fp_ = ledger.total_fees_fp();
        const double net_now = money_fp_to_tick_units(
            ledger.try_net_pnl_fp(current_mid_fp).value_or(ledger.net_realized_pnl_fp()));
        reconciliation_error_ += net_now - previous_attribution_net_pnl_ticks_ - interval.net_pnl();
        previous_attribution_net_pnl_ticks_ = net_now;
    }
    attribution_fills_.clear();
    if (step_index > 0 && (step_index % sharpe_sampling_interval_ == 0)) {
        const double cur_pnl = safe_ledger_net_pnl_ticks(ledger, current_tob);
        interval_pnl_returns_.push_back(cur_pnl - prev_sampled_pnl_ticks_);
        prev_sampled_pnl_ticks_ = cur_pnl;
    }
}

EpisodeMetrics EpisodeMetricsCollector::finalize(const MarketMakerRunStats& run_stats,
                                                 const Ledger& ledger,
                                                 const TopOfBook& final_tob,
                                                 double wall_time_ms) const {
    EpisodeMetrics m;
    m.num_steps = num_steps_;
    m.markout_horizon_steps = markout_horizon_steps_;
    m.sharpe_sampling_interval = sharpe_sampling_interval_;

    MoneyFp mark_fp = 0;
    if (final_tob.is_two_sided() && !final_tob.is_crossed()) {
        mark_fp = final_tob.midprice_fp();
    } else if (ledger.last_mark_midprice_fp().has_value()) {
        mark_fp = *ledger.last_mark_midprice_fp();
    }

    m.realized_pnl_ticks = money_fp_to_tick_units(ledger.realized_pnl_fp());
    m.total_fees_ticks = money_fp_to_tick_units(ledger.total_fees_fp());
    m.unrealized_pnl_ticks =
        (mark_fp > 0) ? money_fp_to_tick_units(
                            ledger.try_unrealized_pnl_fp(mark_fp).value_or(0))
                      : 0.0;
    m.net_pnl_ticks =
        (mark_fp > 0)
            ? money_fp_to_tick_units(
                  ledger.try_net_pnl_fp(mark_fp).value_or(ledger.net_realized_pnl_fp()))
            : money_fp_to_tick_units(ledger.net_realized_pnl_fp());
    m.max_drawdown_ticks = money_fp_to_tick_units(ledger.max_drawdown_fp());

    m.spread_capture_ticks =
        (spread_capture_qty_ > 0)
            ? (weighted_spread_capture_sum_ / static_cast<double>(spread_capture_qty_))
            : 0.0;
    m.pnl_attribution = pnl_attribution_;
    m.pnl_attribution_reconciliation_error = reconciliation_error_;
    m.long_inventory_carry_pnl_ticks = long_carry_pnl_;
    m.short_inventory_carry_pnl_ticks = short_carry_pnl_;
    m.inventory_carry_with_market_direction_ticks = directional_carry_pnl_;
    m.inventory_carry_against_market_direction_ticks = counter_directional_carry_pnl_;
    m.low_exposure_inventory_carry_ticks = low_exposure_carry_pnl_;
    m.high_exposure_inventory_carry_ticks = high_exposure_carry_pnl_;
    if (num_steps_ > 0) {
        m.time_at_half_inventory_limit_pct = 100.0 * half_limit_steps_ / num_steps_;
        m.time_at_eighty_percent_inventory_limit_pct = 100.0 * eighty_limit_steps_ / num_steps_;
    }

    m.final_inventory = ledger.inventory();
    if (!abs_inv_history_.empty()) {
        std::vector<Quantity> sorted_inv = abs_inv_history_;
        double sum_inv = 0.0;
        for (Quantity q : sorted_inv) {
            sum_inv += static_cast<double>(q);
        }
        std::sort(sorted_inv.begin(), sorted_inv.end());
        m.mean_abs_inventory = sum_inv / static_cast<double>(sorted_inv.size());
        const std::size_t idx_95 = ((sorted_inv.size() - 1) * 95) / 100;
        const std::size_t idx_99 = ((sorted_inv.size() - 1) * 99) / 100;
        m.p95_abs_inventory = sorted_inv[idx_95];
        m.p99_abs_inventory = sorted_inv[idx_99];
        m.max_abs_inventory = sorted_inv.back();
    }

    m.fill_count = run_stats.fill_count;
    m.filled_qty = run_stats.total_filled_qty;
    m.submitted_qty = submitted_qty_;
    m.fill_rate =
        (submitted_qty_ > 0)
            ? std::min(1.0, static_cast<double>(m.filled_qty) /
                                static_cast<double>(submitted_qty_))
            : 0.0;
    m.quote_uptime_pct = run_stats.quote_uptime_pct();
    m.orders_proposed = run_stats.orders_proposed;
    m.orders_approved = run_stats.orders_approved;
    m.orders_rejected = run_stats.orders_rejected;
    m.rejection_rate_pct =
        (run_stats.orders_proposed > 0)
            ? (100.0 * static_cast<double>(run_stats.orders_rejected) /
               static_cast<double>(run_stats.orders_proposed))
            : 0.0;

    m.valid_markout_fills = valid_markout_fills_;
    m.censored_markout_fills =
        censored_markout_fills_ + static_cast<std::uint64_t>(pending_markouts_.size());
    const std::uint64_t total_markouts = m.valid_markout_fills + m.censored_markout_fills;
    m.markout_validity_pct =
        (total_markouts > 0)
            ? (100.0 * static_cast<double>(m.valid_markout_fills) /
               static_cast<double>(total_markouts))
            : 0.0;
    m.mean_as_cost_ticks =
        (valid_as_qty_ > 0) ? (weighted_as_sum_ / static_cast<double>(valid_as_qty_)) : 0.0;

    const MetricSummary ret_stats = summarize_samples(interval_pnl_returns_);
    m.return_sample_count = ret_stats.count;
    m.return_volatility_ticks = ret_stats.stddev;
    if (ret_stats.count >= 2 && ret_stats.stddev > 1e-12) {
        m.sharpe_ratio_per_interval = ret_stats.mean / ret_stats.stddev;
        m.sharpe_ratio_per_episode =
            m.sharpe_ratio_per_interval * std::sqrt(static_cast<double>(ret_stats.count));
    }

    m.wall_time_ms = std::max(0.0, wall_time_ms);
    if (num_steps_ > 0 && m.wall_time_ms > 0.0) {
        m.decision_latency_us =
            (m.wall_time_ms * 1000.0) / static_cast<double>(num_steps_);
        m.throughput_steps_per_sec =
            static_cast<double>(num_steps_) / (m.wall_time_ms / 1000.0);
    }

    return m;
}

}  // namespace yubi
