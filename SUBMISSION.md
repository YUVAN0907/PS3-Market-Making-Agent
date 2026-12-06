# Problem 3 – Adversarial Market-Making Agent

**Candidate Name:** Yuvansankar R  
**Institution & Roll Identifier:** Anna University | 2023503060  
**GitHub Repository:** https://github.com/YUVAN0907/PS3-Market-Making-Agent  
**Target Commit SHA:** Provided separately as the frozen submission commit SHA

### 1. Problem Definition

Market makers continuously quote bid and ask prices to provide liquidity and earn the spread. In adversarial markets, informed traders exploit stale quotes, momentum increases inventory exposure, and spoofing distorts displayed liquidity. The objective is to build a deterministic market-making agent that adapts to observable market conditions, manages inventory, mitigates adverse selection, and enforces pre-trade risk limits without accessing hidden fair value.

### 2. Solution Approach with Usecase

The solution implements three strategies: Fixed Spread, Avellaneda–Stoikov, and Enhanced Adversarial Market Maker. The enhanced strategy uses observable market signals and inventory controls to adjust quotes across eight simulated market regimes.

The `make run` command builds the project, executes 12 invariant test suites, and runs a 192-episode benchmark, exporting evaluation results as CSV files.

### 3. User Interface Design wherever applicable

The project provides a command-line interface rather than a graphical interface. Configuration files control strategy parameters and market scenarios. Execution produces benchmark summaries and CSV reports.

### 4. System Architecture & Technical Approach

Implemented in C++17 with integer price and quantity types and fixed-point financial arithmetic.

- **Order book:** FIFO price-time priority, GTC/IOC/FOK matching, cancellation, and self-trade prevention.
- **Accounting:** FIFO-lot realized and unrealized P&L, fees, rebates, and reconciliation.
- **Signals:** Causal EWMA volatility, microprice, order-book imbalance, signed trade flow, and toxicity scoring.
- **Strategies:** Fixed Spread, Avellaneda–Stoikov, and Enhanced Adversarial Market Maker.
- **Risk:** Independent exposure checks, stale-data rejection, crossed-quote prevention, and a latched loss kill switch.

### 5. Invariants, Concurrency & Edge Conditions

The simulator and execution pipeline are deterministic and single-threaded. Twelve CTest suites cover matching priority, partial fills, order types, cancellation, self-trade prevention, accounting, duplicate trade IDs, overflow, pending exposure, stale data, crossed quotes, and risk limits.

The kill switch cancels tracked resting quotes and rejects new quotes. It does not liquidate existing inventory.

### 6. Empirical Benchmarks & Performance Metrics

Tested on Ubuntu 24.04 using GCC 13.3 and CMake Release. The benchmark uses 10,000 steps per episode. All 12 test suites passed. The 192-episode benchmark completed in approximately 4 seconds, and a fresh full build, test, and benchmark workflow completed in 69.98 seconds in the recorded WSL2 audit.

The Docker image was successfully built, and the containerized build and test workflow completed with all 12 CTest suites passing.

On the separate 240-episode unseen-seed evaluation, the enhanced strategy with inventory controls achieved mean P&L of **+3,193 ± 1,414** (95% CI), with 67% profitable episodes and mean maximum drawdown of 7,046. The same strategy without inventory controls achieved -4,460 ± 2,641, with 55% profitable episodes and mean maximum drawdown of 15,832.

The inventory controls improved mean P&L by approximately 7,654 per episode on the paired comparison. Calibration used seeds 42, 101, and 202; the unseen-seed evaluation used seeds 7001–7030.

These results are from a synthetic simulator and do not establish real-world profitability. High-volatility conditions remain a weakness.

### 7. Trade-Off Analysis & Scalability Limits

- The `std::map`-based order book provides logarithmic operations with respect to the number of price levels.
- Order-level copying, memory allocation, and hash lookups may become bottlenecks at higher workloads.
- Object reuse and cache-friendly price-level arrays are possible optimizations.
- Eight synthetic regimes cannot establish robustness against arbitrary live adversaries.
- No live Yubi exchange integration was implemented because no API or wire protocol was supplied.

### 8. AI Assistance Audit Log (Mandatory)

- **ChatGPT:** Used for architecture discussions, technical explanations, debugging assistance, documentation, and validation guidance.
- **OpenAI Codex in VS Code:** Used for code implementation assistance, debugging, and test-related development.
- **Google Gemini:** Used for technical assistance and review.
- **AI-assisted flaw and correction:** During development of a price-discovery diagnostic, an assumption treated a one-sided final order book as having a zero mid-price. This produced a false price movement. The diagnostic was corrected to distinguish the last valid mid-price from an unavailable endpoint mid-price.
- The developer reviewed the implementation, performed builds and tests, evaluated benchmark results, and made the final technical and submission decisions.
