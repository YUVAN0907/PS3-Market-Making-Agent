# Problem 3 – Adversarial Market-Making Agent

**Candidate Name:** Yuvansankar R

**Institution & Roll Identifier:** Anna University | 2023503060

**GitHub Repository:** https://github.com/YUVAN0907/PS3-Market-Making-Agent

**Target Commit SHA:** `Provided separately as the frozen submission commit SHA`

### 1. Problem Definition

Automated market makers continuously quote two-sided bids and asks to earn the spread. In adversarial markets, informed traders exploit stale quotes, momentum increases inventory risk, and spoofing distorts displayed liquidity. The objective is to build a deterministic agent that manages inventory, adapts quotes to observable market toxicity, and enforces strict pre-trade risk limits without accessing hidden fair value.

### 2. Solution Approach with Usecase

The `make run` command builds the C++17 project, executes 12 invariant test suites, and benchmarks three strategies across eight market regimes using separated random seeds. Performance reports are exported as CSV files.

Trade-offs:
- **Modular architecture:** Separates simulation, signals, strategy, risk, matching, and accounting.
- **Interpretable signals:** Uses causal EWMA volatility, microprice, order-book imbalance, signed flow, and bounded toxicity instead of an opaque ML model.

### 3. User Interface Design wherever applicable

The project provides a command-line interface without a graphical UI. It supports configuration, scenario selection, execution steps, and output-directory arguments, producing statistical summaries and CSV reports.

### 4. System Architecture & Technical Approach

Implemented in C++17 using integer prices, quantities, and overflow-checked fixed-point financial arithmetic.

- **Order book:** FIFO price-time priority, GTC/IOC/FOK execution, cancellation, and self-trade prevention.
- **Accounting:** FIFO-lot realized/unrealized P&L, fees, rebates, and reconciliation.
- **Signals:** EWMA volatility, microprice, order-book imbalance, signed flow, and toxicity scoring.
- **Strategies:** Fixed-spread, Avellaneda–Stoikov, and enhanced adversarial market making.
- **Risk:** Independent exposure checks, stale-data rejection, and a latching loss kill switch.

### 5. Invariants, Concurrency & Edge Conditions

Execution is deterministic and single-threaded. Twelve CTest suites cover FIFO matching, partial fills, FOK/IOC, cancellation, self-trade prevention, accounting, duplicate trade IDs, overflow, pending exposure, stale data, crossed quotes, and risk limits.

The kill switch cancels tracked resting quotes and rejects new quotes. It does not liquidate existing inventory.

### 6. Empirical Benchmarks & Performance Metrics

Ubuntu 24.04, GCC 13.3, CMake Release, 10,000 steps per episode, 192 episodes. Command: `make run`.

All 12 tests passed. Benchmark runtime: ~4 seconds; full `make run`: about 25 seconds on 2 cores.

Held-out split (seeds 1001–5005, n=40; default config):

| Strategy | Mean P&L | Sharpe | Max Drawdown | Mean Inventory | Uptime |
|---|---:|---:|---:|---:|---:|
| FixedSpread | -18,595.96 | -0.31 | 41,226.57 | 87.62 | 30.77% |
| Avellaneda–Stoikov | 95,445.62 | -0.30 | 71,115.12 | 57.35 | 33.11% |
| EnhancedAdversarial | **3,635.99** | **0.31** | **6,472.20** | **11.21** | 71.35% |

Unseen-seed check (seeds 7001–7030, n=240, never used for tuning; CSVs in `results/evidence/`): EnhancedAdversarial P&L +3,193 ± 1,414 (95% CI), 67% profitable episodes, max drawdown 7,046, versus 89,009 ± 33,195 for Avellaneda–Stoikov (median -25,910, max drawdown 72,669, inventory 57: a large directional bet in trend regimes) and -17,406 for FixedSpread. The inventory controls improved P&L by +7,654 ± 1,747 per episode over the same strategy without them.

Weights were selected on calibration seeds 42/101/202 only. Weak spots: high-volatility (-16.9k) and normal-regime results remain negative, and the kill switch does not liquidate inventory.

These are synthetic results and do not establish real-world profitability.

### 7. Trade-Off Analysis & Scalability Limits

- `std::map` provides logarithmic order-book operations, approximately `O(log P)` for P price levels.
- At 10× workload, order-level copying, allocation, and hash lookups may become bottlenecks.
- Remedy: object reuse and cache-friendly price-level arrays.
- Eight synthetic regimes cannot guarantee robustness against live adversaries.

### 8. AI Assistance Audit Log (Mandatory)

- **ChatGPT, GitHub Copilot, OpenAI Codex:** Architecture discussion, code, tests, documentation and validation help. The developer directed implementation and made final decisions.
- **Flawed assumption:** A Codex-assisted price-discovery diagnostic treated a one-sided final book as a zero mid-price, producing a false -10,000 tick movement. It was corrected to distinguish the last valid mid from an unavailable endpoint mid.
- **Harness issues:** A stale static-library ABI mismatch caused `std::length_error` after `SimulationConfig` changed; rebuilding all libraries fixed it.
- **Claude (Anthropic):** Independent repository audit. It found that `BenchmarkRunner` overwrote the `[strategy]` inventory-control weights with zero-valued options, so config changes had no effect (calibration was identical for baseline and "combined"). The fix reads weights from config and adds a regression test. It also showed that noise-trader quotes anchored to the current mid pin price in the trend regimes, where the book does not follow hidden drift; this remains a documented limitation.
- **Limitations:** Docker was not rerun in the latest audit. No live Yubi integration or official score exists.
