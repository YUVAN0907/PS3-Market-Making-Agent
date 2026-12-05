#pragma once

#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"
#include "execution/ledger.hpp"
#include "order_book/matching_engine.hpp"
#include "order_book/order_book.hpp"
#include "risk/risk_guard.hpp"
#include "simulator/trader_agents.hpp"

#include <cstdint>
#include <optional>
#include <random>
#include <vector>

namespace yubi {

/// Publicly observable market state exposed to market-making strategies and
/// signal engines. Never contains the simulator's latent fair value.
struct ObservableMarketView {
    Timestamp timestamp = 0;
    TopOfBook top_of_book{};
    BookDepth depth{};
    std::vector<TradeEvent> recent_trades;
    std::vector<CancelAcknowledgedEvent> recent_cancellations;
};

struct StepResult {
    Timestamp timestamp = 0;
    std::int64_t step_index = 0;
    TopOfBook top_of_book{};
    std::vector<TradeEvent> trades;
    std::vector<CancelAcknowledgedEvent> cancellations;
    std::vector<Event> events;
};

struct SimulatorStats {
    std::int64_t steps_executed = 0;
    std::uint64_t orders_submitted = 0;
    std::uint64_t orders_rejected = 0;
    std::uint64_t cancellations_requested = 0;
    std::uint64_t cancellations_acked = 0;
    std::uint64_t trades_executed = 0;
    Quantity total_traded_volume = 0;
    std::uint64_t latent_jumps = 0;
};

/// Deterministic, single-threaded event-driven market simulator connecting
/// LimitOrderBook, MatchingEngine, RiskGuard, and Ledger.
class MarketSimulator {
public:
    explicit MarketSimulator(SystemConfig config = {},
                             bool record_event_history = false);

    /// Resets the simulator back to step 0 with its configured seed.
    void reset();

    /// Advances the simulation by one deterministic step.
    StepResult step();

    /// Runs `num_steps` simulation steps deterministically.
    void run(std::int64_t num_steps);

    /// Runs `config_.simulation.num_steps` steps.
    void run_all();

    /// Allocates a unique monotonic OrderId for an external agent order.
    OrderId allocate_order_id() noexcept { return next_order_id_++; }

    /// Evaluates external agent proposals independently through `guard`, submits
    /// only approved orders to `MatchingEngine`, and optionally applies fills to `ledger`.
    RiskDecision submit_agent_orders(
        RiskGuard& guard,
        const std::vector<OrderRequest>& proposals,
        const RiskContext& risk_context,
        Ledger* ledger = nullptr,
        std::vector<MatchResult>* out_match_results = nullptr);

    /// Cancels a resting external agent order via the MatchingEngine.
    CancelOrderResult cancel_agent_order(OrderId order_id);

    /// Observable market state (strictly isolated from latent fair value).
    TopOfBook observable_top_of_book() const noexcept;
    ObservableMarketView observable_market_view(std::size_t depth_levels = 5) const;

    /// Simulator-internal latent fair value (for InformedTrader and post-hoc evaluation only).
    double latent_fair_ticks() const noexcept { return latent_fair_ticks_; }
    double current_latent_volatility() const noexcept { return current_vol_; }

    Timestamp current_timestamp() const noexcept { return current_timestamp_; }
    std::int64_t step_index() const noexcept { return step_index_; }
    const SystemConfig& config() const noexcept { return config_; }
    const LimitOrderBook& book() const noexcept { return book_; }
    const MatchingEngine& engine() const noexcept { return *engine_; }
    const SimulatorStats& stats() const noexcept { return stats_; }
    const PublicFlowImpactModel& public_flow_impact_model() const noexcept {
        return public_flow_impact_model_;
    }
    const std::vector<Event>& event_history() const noexcept { return event_history_; }

private:
    void seed_initial_book();
    void evolve_latent_price();
    void push_event(StepResult& step_res, EventType type, EventPayload payload);
    void process_cancel(OrderId order_id, TraderId trader_id, StepResult& step_res);
    MatchResult process_order(const OrderRequest& req, StepResult& step_res);

    SystemConfig config_{};
    bool record_event_history_ = false;

    std::mt19937_64 rng_{};
    LimitOrderBook book_{};
    std::optional<MatchingEngine> engine_;

    NoiseTraderAgent noise_agent_{};
    InformedTraderAgent informed_agent_{};
    MomentumTraderAgent momentum_agent_{};
    SpoofingTraderAgent spoofing_agent_{};

    Timestamp current_timestamp_ = 0;
    std::int64_t step_index_ = 0;
    OrderId next_order_id_ = 1;
    SequenceNumber next_sequence_ = 1;

    double latent_fair_ticks_ = 10'000.0;
    double current_var_ = 0.0;
    double current_vol_ = 0.0;
    double last_shock_ = 0.0;
    // Decaying public price-impact estimate from signed aggressive executions.
    double public_flow_impact_ticks_ = 0.0;
    PublicFlowImpactModel public_flow_impact_model_{};

    SimulatorStats stats_{};
    std::vector<TradeEvent> last_step_trades_;
    std::vector<CancelAcknowledgedEvent> last_step_cancellations_;
    std::vector<Event> event_history_;
};

}  // namespace yubi
