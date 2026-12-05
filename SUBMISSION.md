# Problem 3 – Adversarial Market-Making Agent

**Candidate Name:** Yuvansankar R

**Institution & Roll Identifier:** Anna University | 2023503060

**GitHub Repository:** https://github.com/YUVAN0907/PS3-Market-Making-Agent

**Target Commit SHA:** `67472729f7e850257f58f330287d2741a54e5ed6`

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

Latest native validation: WSL2 Ubuntu 22.04.5, GCC 11.4.0, CMake 3.22.1, Release build, 10,000 steps per episode, and 192 episodes.

Command: `make run BUILD_DIR=build-make-timed OUTPUT_DIR=build-make-timed/results NPROC=2`

All 12 tests passed. Benchmark runtime: 6.18 seconds. Complete workflow: 69.98 seconds.

| Strategy | Mean P&L | Sharpe | Max Drawdown | Mean Inventory | Uptime |
|---|---:|---:|---:|---:|---:|
| FixedSpread | -18,595.96 | -0.31 | 41,226.58 | 87.62 | 30.77% |
| Avellaneda–Stoikov | 95,445.63 | -0.30 | 71,115.13 | 57.35 | 33.11% |
| EnhancedAdversarial | -6,356.95 | -0.92 | 16,836.06 | 16.56 | 69.61% |

These are synthetic results and do not establish real-world profitability. A previous Docker run on Ubuntu 24.04.5/GCC 13.3 passed all tests and completed 192 episodes in 3.64 seconds. Docker was unavailable for repetition during the latest audit.

### 7. Trade-Off Analysis & Scalability Limits

- `std::map` provides logarithmic order-book operations, approximately `O(log P)` for P price levels.
- At 10× workload, order-level copying, allocation, and hash lookups may become bottlenecks.
- Proposed improvements include profiling hot paths, reducing allocations through object reuse, and evaluating cache-friendly price-level structures.
- Eight synthetic regimes improve evaluation coverage but cannot guarantee robustness against arbitrary live adversaries.

### 8. AI Assistance Audit Log (Mandatory)

- **ChatGPT:** Technical recommendations, architecture discussions, code checking, debugging guidance, and documentation suggestions.
- **GitHub Copilot:** Coding and development assistance.
- **OpenAI Codex:** Repository code, tests, documentation changes, and validation assistance. The developer directed implementation and made final decisions.
- **Flawed assumption:** A Codex-assisted price-discovery diagnostic treated a one-sided final book as a zero mid-price, producing a false -10,000 tick movement. It was corrected to distinguish the last valid mid from an unavailable endpoint mid.
- **Harness issues:** A stale static-library ABI mismatch caused `std::length_error` after `SimulationConfig` changed. Rebuilding all libraries resolved it. A separate benchmark coefficient-propagation omission was identified and fixed.
- **Limitations:** Testing used WSL2 Ubuntu 22.04/GCC 11.4. Docker was previously tested but unavailable for the latest audit. No live Yubi integration or official leaderboard score was established.
