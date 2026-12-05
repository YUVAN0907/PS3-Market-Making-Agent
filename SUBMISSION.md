# Problem 3 – Adversarial Market-Making Agent

**Candidate Name:** Yuvansankar R

**Institution & Roll Identifier:** Anna University | 2023503060

**GitHub Repository:** https://github.com/YUVAN0907/PS3-Market-Making-Agent

**Final Commit SHA:** `67472729f7e850257f58f330287d2741a54e5ed6`

### 1. Problem Definition

Automated market makers quote continuous two-sided bids and asks to earn the spread. Under adversarial flow, informed traders pick off stale quotes before price jumps, momentum amplifies inventory risk, and spoofing distorts displayed depth. The objective is a deterministic agent that manages inventory, adapts spreads and sizes to observable toxicity, and enforces hard pre-trade risk limits without seeing latent fair value.

### 2. Solution Approach with Usecase

The `make run` command configures and builds the C++17 project, executes all 12 invariant test suites, and benchmarks three strategies across eight market regimes and separated random seeds. It generates CSV performance reports. `BUILD_DIR` and `OUTPUT_DIR` options allow isolated build and output directories.

Trade-offs:
- **Decoupled boundaries:** Simulator, signals, strategy, risk guard, matching engine, and ledger communicate through value types, allowing a future venue adapter to replace the simulator.
- **Interpretable signals over ML:** Causal EWMA volatility, microprice, OBI excluding own orders, signed flow, and bounded toxicity provide deterministic and auditable adaptation.

### 3. User Interface Design wherever applicable

No graphical interface is included. The system provides a command-line interface (`./build/yubi_mm`) supporting `--config`, `--scenarios`, `--output-dir`, `--steps`, and `--help`. It prints statistical summaries and generates CSV reports.

### 4. System Architecture & Technical Approach

The C++17 implementation uses integer prices and quantities with overflow-checked fixed-point money (10,000 units per tick-notional).

- **Order book and matching:** FIFO price-time priority, Limit/Market orders, GTC/IOC/FOK execution, cancellation, and self-trade prevention.
- **Signals:** EWMA volatility, microprice, order-book imbalance, signed trade flow, and bounded toxicity scoring.
- **Strategies:** Fixed-spread, Avellaneda–Stoikov, and enhanced adversarial market-making with inventory and toxicity-aware quoting.

### 5. Invariants, Concurrency & Edge Conditions

Execution is single-threaded and deterministic. Twelve CTest suites cover:

- **Order book:** FIFO, partial fills, FOK/IOC, cancellation, and self-trade prevention.
- **Ledger:** FIFO lots, fees, reconciliation, duplicate trade IDs, and overflow atomicity.
- **Risk:** Pending and cancel-pending exposure, stale data, crossed quotes, and the loss kill switch.

The kill switch is cancel-only: it rejects new quotes and cancels tracked resting quotes. It does not liquidate existing inventory; forced liquidation is not modeled.

### 6. Empirical Benchmarks & Performance Metrics

Latest clean native validation: WSL2 Ubuntu 22.04.5, GCC 11.4.0, CMake 3.22.1, Release build, 10,000 steps per episode, and 192 benchmark episodes.

Command: `make run BUILD_DIR=build-make-timed OUTPUT_DIR=build-make-timed/results NPROC=2`

All 12/12 test suites passed. Benchmark runtime was 6.18 seconds; the complete configure/build/test/benchmark workflow took 69.98 seconds. Evaluation used the configured five held-out seeds. Raw CSV outputs are machine-local and are not included in the repository.

| Strategy | Net P&L ± 95% CI | SharpeEp | Max DD | Mean abs. inventory | AS cost | Uptime |
|---|---:|---:|---:|---:|---:|---:|
| FixedSpread | -18,595.96 ± 7,996.84 | -0.31 | 41,226.58 | 87.62 | 2.68 | 30.77% |
| AvellanedaStoikov | 95,445.63 ± 84,028.62 | -0.30 | 71,115.13 | 57.35 | 3.08 | 33.11% |
| EnhancedAdversarial | -6,356.95 ± 6,731.99 | -0.92 | 16,836.06 | 16.56 | 2.64 | 69.61% |

FixedSpread and EnhancedAdversarial have negative mean held-out P&L. AvellanedaStoikov has positive mean P&L but negative Sharpe and high dispersion/drawdown. These synthetic results do not establish profitability.

A previous Docker validation on Ubuntu 24.04.5 with GCC 13.3 completed a Release build, passed all 12 test suites, and ran 192 episodes in 3.64 seconds. Docker was unavailable during the latest independent audit.

### 7. Trade-Off Analysis & Scalability Limits

- **Measured performance:** The latest 192-episode benchmark completed in 6.18 seconds. `std::map` order-book operations have logarithmic complexity, approximately `O(log P)` for P price levels.
- **Scalability:** At higher workloads, order-level copies and hash lookups may become bottlenecks. Alternative data structures require profiling before adoption.
- **Risk limitation:** The kill switch does not force liquidation of existing inventory.
- **Generalization:** The simulator covers eight synthetic regimes, but cannot establish robustness against arbitrary unseen adversaries or live exchange conditions.

### 8. AI Assistance Audit Log (Mandatory)

- **ChatGPT:** Provided technical recommendations, architectural discussions, implementation-approach reviews, issue identification, code-checking and debugging guidance, and documentation suggestions.
- **GitHub Copilot:** Assisted with coding and development.
- **OpenAI Codex:** Assisted with repository code, tests, documentation changes, and validation. The developer directed the work and made final implementation and experiment decisions.
- **Actual flawed assumption:** A Codex-assisted price-discovery diagnostic initially treated a one-sided final order book as a zero mid-price, creating a false -10,000 tick movement. Inspection showed no valid endpoint mid existed. The diagnostic was corrected to report last-valid mid movement separately from endpoint availability.
- **Experiment-harness issues:** A temporary harness linked stale static libraries after `SimulationConfig` changed, causing `std::length_error` in `vector::reserve`. Rebuilding all libraries serially resolved the ABI mismatch. A separate `BenchmarkRunner` coefficient-propagation omission was identified and fixed. The developer reviewed the resulting evidence.
- **Validation limits:** Native testing used WSL2 Ubuntu 22.04/GCC 11.4. Docker was tested previously but was unavailable for repetition during the latest audit. No live Yubi integration or official leaderboard score was established. The final repository was committed and pushed to the `main` branch.
