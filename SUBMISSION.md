**Submission Header:** Problem 3 – Adversarial Market-Making Agent  
**Candidate Name:** Yuvansankar R 
**Institution & Roll Identifier:** Anna University | 2023503060
**GitHub Repository Link:** https://github.com/YUVAN0907/PS3-Market-Making-Agent
**Target Commit Hash:** Not assigned; changes remain uncommitted pending approval.

### 1. Problem Definition
Automated market makers quote continuous two-sided bids and asks to earn the spread. Under adversarial flow, informed traders pick off stale quotes before price jumps, momentum amplifies inventory risk, and spoofing distorts displayed depth. The objective is a deterministic agent that manages inventory, adapts spreads and sizes to observable toxicity, and enforces hard pre-trade risk limits without seeing latent fair value.

### 2. Solution Approach with Usecase
`make run` configures/builds the C++17 code, runs all 12 invariant suites, then benchmarks three strategies across eight regimes and separated seeds, writing CSV reports. `BUILD_DIR` and `OUTPUT_DIR` can isolate outputs.

Trade-offs:
- **Decoupled Boundaries:** Simulator, signals, strategy, risk guard, matching engine, and ledger communicate via value types so a future venue adapter can replace the simulator.
- **Interpretable Signals over ML:** Causal EWMA volatility, microprice, OBI (excluding own orders), signed flow, and bounded toxicity `[0, 1]` provide deterministic, auditable adaptation without overfitting.

### 3. User Interface Design wherever applicable
No graphical interface is included. The system uses a command-line interface (`./build/yubi_mm`) supporting `--config`, `--scenarios`, `--output-dir`, `--steps`, and `--help`, printing statistical tables and saving CSV artifacts.

### 4. System Architecture & Technical Approach
C++17 uses integer prices/quantities and overflow-checked fixed-point money (10,000 units per tick-notional):
- **Order Book & Matching:** FIFO price-time, Limit/Market, GTC/IOC/FOK and self-trade prevention.
- **Signals:** EWMA volatility, microprice, depth imbalance, signed flow and bounded toxicity score.
- **Strategies:** Fixed spread, Avellaneda–Stoikov reservation price/spread, and enhanced toxicity/inventory-aware quoting.

### 5. Invariants, Concurrency & Edge Conditions
Execution is single-threaded and deterministic. Twelve CTest suites cover:
- **Order book:** FIFO, partial fills, FOK/IOC, cancellation and STP.
- **Ledger:** FIFO lots, fees, reconciliation, duplicate IDs and overflow atomicity.
- **Risk:** Pending exposure including cancel-pending orders, stale data, crossed quotes and loss kill switch.

The kill switch is cancel-only: it rejects new quotes and cancels tracked resting quotes. It does not liquidate existing inventory; no forced liquidation is modeled.

### 6. Empirical Benchmarks & Performance Metrics
Latest clean `make run`: WSL2 Ubuntu 22.04.5, GCC 11.4.0, CMake 3.22.1 Release, 10,000 steps/episode, 192 episodes. Command: `make run BUILD_DIR=build-make-timed OUTPUT_DIR=build-make-timed/results NPROC=2`; 12/12 tests passed, benchmark runtime `6.18 s`, total workflow `69.98 s`. Held-out seeds are the configured five. CSVs are machine-local/untracked.

| Strategy | Net P&L ± 95% CI | SharpeEp | MaxDD | Mean |Inv| | AS cost | Uptime |
|---|---:|---:|---:|---:|---:|---:|
| FixedSpread | -18,595.96 ± 7,996.84 | -0.31 | 41,226.58 | 87.62 | 2.68 | 30.77% |
| AvellanedaStoikov | 95,445.63 ± 84,028.62 | -0.30 | 71,115.13 | 57.35 | 3.08 | 33.11% |
| EnhancedAdversarial | -6,356.95 ± 6,731.99 | -0.92 | 16,836.06 | 16.56 | 2.64 | 69.61% |

FixedSpread and EnhancedAdversarial have negative mean held-out P&L; AvellanedaStoikov has positive mean P&L but negative SharpeEp and high dispersion/drawdown. These synthetic results do not establish profitability. Docker was unavailable and not tested.

### 7. Trade-Off Analysis & Scalability Limits
- **Measured vs. Anticipated Bottlenecks:** The 192-episode run took `5.31 s`; `std::map` book operations are `O(log P)`.
- **At 10× Scale:** Order-level copies and hash lookups may become bottlenecks; alternative structures require measurement.

### 8. AI Assistance Audit Log (Mandatory)
- **Tools and roles:** ChatGPT provided technical recommendations, architectural discussion, implementation-approach review, issue spotting, code-checking/debugging guidance and documentation suggestions. GitHub Copilot assisted with coding and development. OpenAI Codex in VS Code also materially inspected and edited repository code, tests and documentation, and ran validations. The developer directed the work and made the final implementation and experiment decisions; AI suggestions alone are not treated as evidence of correctness.
- **Actual flawed assumption/bug:** A Codex-assisted price-discovery diagnostic initially represented a one-sided final book as a zero mid-price, creating a false `-10,000` tick move. Inspection showed the endpoint had no valid mid; the diagnostic was corrected to report last-valid mid movement separately from endpoint availability.
- **Experiment-harness bugs:** After `SimulationConfig` changed, a temporary harness linked stale static libraries and failed with `std::length_error` in `vector::reserve`. `gdb` was unavailable; rebuilding all libraries serially removed the ABI mismatch. Inspection then found `BenchmarkRunner` did not propagate the base impact coefficient into scenario configs; this was fixed and calibration-only seed separation tested. The developer reviewed the resulting evidence; held-out results were not used for tuning.
- **Validation limits:** Testing was on WSL2 Ubuntu 22.04/GCC 11.4, not Ubuntu 24.04/GCC 13. Docker and live Yubi integration were unavailable. No commit or push was made.
