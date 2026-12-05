**Submission Header:** Problem 3 – Adversarial Market-Making Agent  
**Candidate Name:** Yuvansankar R 
**Institution & Roll Identifier:** Anna University | 2023503060
**GitHub Repository Link:** https://github.com/YUVAN0907/yubi-challenge  
**Target Commit Hash:** [Exact 7-to-40 char SHA after final commit]  

### 1. Problem Definition
Automated market makers quote continuous two-sided bids and asks to earn the spread. Under adversarial flow, informed traders pick off stale quotes before price jumps, momentum amplifies inventory risk, and spoofing distorts displayed depth. The objective is a deterministic agent that manages inventory, adapts spreads and sizes to observable toxicity, and enforces hard pre-trade risk limits without seeing latent fair value.

### 2. Solution Approach with Usecase
A single command (`make run` or `docker run`) compiles the C++17 codebase, passes all 12 invariant test suites, and benchmarks three strategies across eight market regimes and separated calibration/held-out seeds, writing terminal summaries and CSV reports (`results/episodes.csv`, `results/summary.csv`).

Trade-offs:
- **Decoupled Boundaries:** Simulator, signals, strategy, risk guard, matching engine, and ledger communicate via value types so a future venue adapter can replace the simulator.
- **Interpretable Signals over ML:** Causal EWMA volatility, microprice, OBI (excluding own orders), signed flow, and bounded toxicity `[0, 1]` provide deterministic, auditable adaptation without overfitting.

### 3. User Interface Design wherever applicable
No graphical interface is included. The system uses a command-line interface (`./build/yubi_mm`) supporting `--config`, `--scenarios`, `--output-dir`, `--steps`, and `--help`, printing statistical tables and saving CSV artifacts.

### 4. System Architecture & Technical Approach
Core logic uses C++17 STL, integer `PriceTick`/`Quantity`, and fixed-point `MoneyFp` (`1 tick-unit = 10,000` micro-units) with overflow-checked `int64_t` arithmetic:
- **Order Book & Matching (`src/order_book/`):** `std::map` price levels (`O(log P)`), `std::deque` FIFO queues, and `std::unordered_map` ID index (`O(1)` lookup); supports Limit/Market, GTC/IOC/FOK, and self-trade prevention.
- **Signals (`src/signals/`):** Reusable `EwmaFilter` / `EwmaVolatilityEstimator`, microprice, depth OBI, rolling signed trade flow, and a `[0, 1]` rule-based toxicity score combining flow imbalance, trade intensity, momentum-aligned impact, causal post-trade markouts, excess volatility, and cancel churn.
- **Strategies (`src/strategy/`):** `FixedSpreadMarketMaker` (symmetric ticks + deadband); `AvellanedaStoikovMarketMaker` (`r = m - q*gamma*sigma^2*tau`, `delta = (1/gamma)*ln(1+gamma/k) + 0.5*gamma*sigma^2*tau`); and `EnhancedAdversarialMarketMaker` (bounded reservation skew, toxicity-attenuated microprice, toxicity/stress spread widening, directional flow asymmetry, size tapering, and one-sided/full withdrawal).

### 5. Invariants, Concurrency & Edge Conditions
Execution is single-threaded and deterministic (`std::mt19937_64`). Verified across 12 CTest suites:
- **Order Book & Matching:** FIFO priority, zero double-fills, no fill exceeding remaining quantity, market-order remainder cancellation, non-crossed resting book, and STP policies.
- **Accounting (`Ledger`):** Exact FIFO lot matching (`equity - initial_cash == realized_pnl + unrealized_pnl - total_fees`), duplicate `TradeId` rejection, and overflow atomicity.
- **Risk Guard (`RiskGuard`):** Non-netted pending exposure (`q + sum(B_i) <= max_long`, `q - sum(A_i) >= -max_short`, counting `CancelPending` orders until ack), stale-data rejection, crossed-quote blocking, and latching loss kill switch.

### 6. Empirical Benchmarks & Performance Metrics
Measured on Ubuntu 24.04 (`g++ 13.3.0`, C++17 Release, `10,000` steps/episode, `markout_H=10`, `sharpe_interval=50` steps, `max_inv=100`, 8 regimes; `5.61 s` Docker / `7.57 s` WSL2 benchmark). Across **40 held-out episodes** (`seeds={1001,2002,3003,4004,5005}`, un-tuned):
- **FixedSpread:** Net P&L `-7794.18 ± 6065.46`, SharpeEp `-1.30`, MaxDD `15960.77`, Mean `|Inv|` `87.24`, AS Cost `0.42`, Uptime `35.81%`, Rejection `57.90%`, Latency `2.93 us/step` (`2.54 us` Docker).
- **AvellanedaStoikov:** Net P&L `-16821.09 ± 22937.62`, SharpeEp `-1.87`, MaxDD `61278.95`, Mean `|Inv|` `73.76`, AS Cost `0.90`, Uptime `39.71%`, Rejection `20.53%`, Latency `2.74 us/step` (`2.49 us` Docker).
- **EnhancedAdversarial:** Net P&L **`+3301.70 ± 2490.40`** (calibr. `+3476.52 ± 2939.61`), SharpeEp **`+0.63`**, MaxDD **`4101.36`**, Mean `|Inv|` **`36.91`**, AS Cost **`0.30`**, Uptime **`73.80%`**, Rejection **`0.00%`**, Latency `4.35 us/step` (`3.73 us` Docker).

### 7. Trade-Off Analysis & Scalability Limits
- **Measured vs. Anticipated Bottlenecks:** 192 ten-thousand-step episodes execute in `5.6–7.6 s`. Using `std::map` (`O(log P)`) and `orders_at_level` copies when filtering own orders trades `~1.5 us/step` overhead for clean module isolation.
- **At 10× Scale:** `orders_at_level` vector allocations and `std::unordered_map` hash lookups will dominate CPU time; remediation uses flat sorted price arrays, intrusive queues, and incremental external-depth tracking.

### 8. AI Assistance Audit Log (Mandatory)
- **Tools Used:** Antigravity coding assistant (Gemini model) for boilerplate scaffolding, test authoring, and diagnostic tracing; all code was locally compiled and verified via `ctest` and Docker.
- **Flawed Logic Diagnosed & Fixed:**
  1. Initial A–S (`gamma=0.05`, `max_volatility=50.0`) suffered BBO-bounce variance feedback pushing skew `>100` ticks across the book (`-55,501` P&L, kill switch tripped, `9.95%` uptime); fixed via `passive_only` non-crossing bounds and `max_volatility=12.0`.
  2. Initial markout evaluation deferred `pending_markouts` across empty/one-sided books, inflating A–S `AS_cost` to `22.60` vs. `5.77` on exact-step fills; fixed with strict exact-horizon resolution and separate censored counts.
