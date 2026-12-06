# Adversarial Market-Making Agent (Yubi Engineering Campus Challenge — Problem Statement 3)

## A. Project Overview

This project implements a deterministic, C++17 automated market-making engine and adversarial evaluation suite for **Problem Statement 3: Adversarial Market-Making Agent**.

**Core Design Goals:**
- Provide continuous two-sided liquidity around observable market prices using integer tick prices (`PriceTick`) and exact fixed-point accounting (`MoneyFp`, `1 tick-unit = 10,000 micro-units`).
- Maintain strict architectural separation between market simulation, signal extraction, quoting strategy, independent pre-trade risk enforcement, matching, and accounting.
- Detect and mitigate adverse selection, volatility shocks, and spoofing-like liquidity distortion without accessing the simulator's hidden latent fair value.
- Guarantee deterministic reproducibility (`std::mt19937_64`) and empirically verified system invariants via automated CTest suites.

---

## B. Architecture & Data Flow

```text
Market Simulator ──► Market Intelligence (Signals) ──► Market-Making Agent
       │                                                       │
       ▼                                                       ▼
Limit Order Book ◄── Matching Engine ◄── Execution ◄── Independent Risk Guard
       │                   │
       └───────────────────┴──► Accounting Ledger ──► Evaluation & CSV Reports
```

| Directory | Module | Responsibility |
|---|---|---|
| `src/core/` | Core Types & Config | Discrete `PriceTick`/`Quantity`/`OrderId`/`MoneyFp` checked arithmetic, `Event` types, and `.conf` validation. |
| `src/order_book/` | LOB & Matching Engine | `std::map` + `std::deque` + `std::unordered_map` FIFO price-time book, GTC/IOC/FOK matching, self-trade prevention. |
| `src/execution/` | Accounting Ledger | Exact FIFO-lot realized/unrealized P&L, maker/taker fees & rebates, mark-to-market drawdown, duplicate `TradeId` protection. |
| `src/risk/` | Independent Risk Guard | Non-netted pending exposure (`CancelPending` included), size/notional/staleness checks, STP, latching loss kill switch. |
| `src/simulator/` | Market Simulator | GARCH-clustered volatility + jump latent process; Noise, Informed, Momentum, and Spoofing trader agents across 8 regimes. |
| `src/signals/` | Signal Engine | Observable microprice, OBI (excluding own orders), causal EWMA volatility, signed trade flow, and rule-based toxicity `[0, 1]`. |
| `src/strategy/` | Quoting Strategies | `FixedSpreadMarketMaker`, `AvellanedaStoikovMarketMaker`, and `EnhancedAdversarialMarketMaker`. |
| `src/evaluation/` | Benchmark Engine | Exact-horizon markouts, censored-markout accounting, interval Sharpe, multi-seed summaries, and CSV export (`episodes.csv`, `summary.csv`). |

---

## C. Strategy Implementations

1. **`FixedSpreadMarketMaker`** ([`src/strategy/market_maker.hpp`](src/strategy/market_maker.hpp)): Quotes symmetric fixed half-spreads around observable midprice with deadband quote retention. Lacks inventory skew and toxicity defense, causing it to accumulate inventory limits and suffer high risk rejections.
2. **`AvellanedaStoikovMarketMaker`** ([`src/strategy/avellaneda_stoikov.hpp`](src/strategy/avellaneda_stoikov.hpp)): Implements inventory-aware reservation pricing and volatility-dependent spread with causal EWMA volatility and passive-only non-crossing bounds. Controls mean inventory better than fixed-spread, but without toxicity widening or one-sided withdrawal it gets picked off when skewed during toxic or jump regimes.
3. **`EnhancedAdversarialMarketMaker`** ([`src/strategy/adversarial_market_maker.hpp`](src/strategy/adversarial_market_maker.hpp)): Combines the Avellaneda–Stoikov baseline with Step 9 `SignalEngine` features: bounded reservation skew, toxicity-attenuated microprice anchor, toxicity and book-stress spread widening, directional adverse-flow asymmetry, toxicity/inventory size tapering, one-sided quoting, and full withdrawal under extreme toxicity or volatility.

---

## D. Mathematical Models (Implemented in Source)

* **Midprice**: `m = 0.5 * (best_bid + best_ask)`
* **Microprice** (`Q_b + Q_a > 0`): `micro = (best_bid * Q_a + best_ask * Q_b) / (Q_b + Q_a)`
* **Order Book Imbalance**: `OBI = (sum_bids - sum_asks) / (sum_bids + sum_asks)` over configured depth levels (excluding own resting orders when reading from `LimitOrderBook`).
* **EWMA Volatility**: `var_t = lambda * var_{t-1} + (1 - lambda) * (m_t - m_{t-1})^2`, `sigma_t = sqrt(var_t)` clamped to `[min_vol, max_vol]`.
* **Reservation Price**:
  * Baseline A–S: `r = m - q * gamma * sigma^2 * tau`
  * Enhanced: `r = m + clamp(-q * gamma * sigma^2 * tau + w_micro * (1 - tox) * clamp(micro - m, -2, 2), -max_skew, max_skew)`
* **Optimal Approximate Half-Spread**: `delta_base = (1 / gamma) * ln(1 + gamma / kappa) + 0.5 * gamma * sigma^2 * tau`
* **Enhanced Adaptive Side Half-Spread**:
  `delta_side = delta_base + k_tox * tox * max(1, sigma) + k_stress * book_stress + asym_side`
* **Rule-Based Toxicity Score (`[0, 1]`)**: EWMA-smoothed weighted combination of confidence-scaled `|trade_flow_imbalance|`, excess trade intensity, momentum-aligned price impact + causal post-trade adverse markout, excess EWMA volatility, and cancellation/OBI book stress.
* **Adverse-Selection Markout**: `AS_cost = trade_sign * (m_{t+H} - m_t)` (`trade_sign = +1` buyer-initiated, `-1` seller-initiated), evaluated strictly at exact `t + H` (`H = 10`) when two-sided; missing marks are tracked separately as censored.

---

## E. Risk Management

`RiskGuard` ([`src/risk/risk_guard.hpp`](src/risk/risk_guard.hpp)) independently validates all proposals before `MatchingEngine`:
- **Long/Short Inventory & Pending Exposure (No Netting)**: `q + sum(B_i) <= max_long_inventory` and `q - sum(A_i) >= -max_short_inventory`, where `B_i`/`A_i` include `Submitted`, `Active`, `PartiallyFilled`, and `CancelPending` orders until cancellation acknowledgment.
- **Order & Notional Caps**: Rejects `quantity > max_order_quantity`, non-positive price/quantity, and per-order or worst-case notional exceeding `max_notional_exposure_fp`.
- **Self-Trade & Crossing Prevention**: Rejects crossed quote pairs (`bid >= ask`) and incoming orders crossing own open/cancel-pending quotes.
- **Stale Data & Latching Kill Switch**: Rejects stale/empty/crossed market data (`age > max_market_data_staleness`), and permanently latches `cancel_all` if `net_pnl_fp <= -max_loss_threshold_fp`.

---

## F. Market Simulation

`MarketSimulator` ([`src/simulator/market_simulator.hpp`](src/simulator/market_simulator.hpp)) drives deterministic single-threaded steps using `std::mt19937_64`:
- **Latent Price Process**: Volatility-clustered GARCH-style conditional variance + drift + Bernoulli/Gaussian jumps (`latent_fair_ticks_`), strictly hidden from all quoting strategies and signal extractors.
- **Participants**: Noise traders (background passive + random market flow + aging cancels), Informed traders (trade against stale BBO using latent fair value), Momentum traders (causal historical midprice trend followers), and Spoofing traders (large passive orders cancelled after 2–5 steps or near touch).
- **8 Configurable Regimes**: `normal`, `high_volatility`, `price_jump`, `strong_uptrend`, `strong_downtrend`, `high_toxicity`, `spoofing_heavy`, and `combined_adversarial` ([`config/scenarios.conf`](config/scenarios.conf)).

---

## G. Build and Execution

### One-Command Execution (Makefile)
```bash
make run
```
Runs clean/incremental CMake Release build, executes all 12 CTest suites, runs the full 192-episode multi-seed benchmark (`./build/yubi_mm`), and writes `results/episodes.csv` and `results/summary.csv`.

The Make target accepts `BUILD_DIR` and `OUTPUT_DIR` overrides so clean validation can use isolated paths, e.g. `make run BUILD_DIR=build-audit OUTPUT_DIR=build-audit/results`. A fresh-build run with `NPROC=2` passed all 12 CTest suites, ran 192 episodes in 6.18 s, and completed the full configure/build/test/benchmark workflow in 69.98 s.

### Native CMake Commands
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/yubi_mm
```

### Pinned Docker Build & Execution
```bash
docker build -t yubi-mm-agent:latest .
docker run --rm yubi-mm-agent:latest
```

The Dockerfile pins the Ubuntu base by digest and specifies exact GCC, CMake, and Make package versions. The apt repository snapshot itself is not pinned. Docker was unavailable in the audit environment, so image build and container execution remain NOT TESTED.

---

## H. Benchmark Results & Limitations

### Latest WSL audit snapshot (Ubuntu 22.04 / GCC 11.4)

Latest `make run` (Ubuntu 24.04 / GCC 13.3, 2 cores): 12/12 tests pass, 192-episode benchmark about 4 s. Enhanced-strategy held-out (n=40) with the default config: net P&L **+3,635.99**, episode Sharpe **0.31**, mean max drawdown **6,472.20**, mean absolute inventory **11.21**, adverse-selection cost **2.34**, uptime **71.35%**. The previous weights-off result was -6,356.95. The CSVs were generated under the isolated output directory and are not tracked in this clone. Reproduce from the repository root with `make run`.

**Default strategy configuration** (`config/default.conf`) now enables the inventory-control extensions (convex penalty 1.0, target reversion 0.25, volatility skew 0.25, toxicity skew 0.5, size exponent 2). They were chosen on calibration seeds `{42,101,202}`, then checked on seeds `{7001..7030}` (240 episodes, never used for tuning). Set all weights to 0 and the exponent to 1 to reproduce the earlier baseline. Evidence is committed in `results/evidence/` (episode CSVs, exact configs, `compare_runs.py`).

| Enhanced strategy, 240 unseen episodes | Mean P&L ± 95% CI | Median | Profitable | Mean max DD |
|---|---:|---:|---:|---:|
| Inventory controls off | -4,460 ± 2,641 | 4,698 | 55% | 15,832 |
| Default (controls on) | **+3,193 ± 1,414** | 4,958 | 67% | 7,046 |

Paired improvement: +7,654 ± 1,747 per episode (166 of 240 episodes improved). Avellaneda–Stoikov's higher *mean* on the same seeds (+89,009) comes from a few large directional trend wins (median -25,910, max drawdown 72,669); it is not comparable on risk. Remaining weaknesses: high-volatility regime (-16.9k mean), the kill switch does not liquidate inventory, and in the two trend regimes the simulated book does not follow the hidden drift, so those results test inventory carry, not price discovery.

Historical before/after result snapshots are preserved in the original working environment, not tracked in this repository. Do not treat the historical tables below as results for the latest simulator configuration.

### Risk and halt semantics

The latched risk kill switch rejects new quote proposals and instructs strategies to cancel their tracked resting quotes. It **does not liquidate existing inventory** or submit liquidation orders; inventory remains marked to market and subject to available-liquidity risk. Reset is explicit and intended for controlled harness/operator use. Tests cover latching, repeated activation, quote cancellation, rejection while latched, and inventory preservation after a partial fill.

### Competitive optimization experiment

The earlier convex-only experiment is retained as a historical ablation. The later inventory-control ablation suite and fresh held-out comparison supersede it for current research conclusions; details and seed/config evidence are in `COMPETITIVE_OPTIMIZATION.md`. Controls are set through `[strategy]` keys in the config (`BenchmarkOptions` can still override them with non-zero values for ablations).

Measured on Ubuntu 24.04 (`g++ 13.3.0`, C++17 `-O3`/Release, `steps=10000`, `markout_H=10`, `sharpe_interval=50`, `max_inv=100`):

### Calibration Split (`seeds={42, 101, 202}`, `n=24` episodes/strategy across 8 regimes)
| Strategy | Net P&L (Mean ± 95% CI) | SharpeEp | Max DD | \|Inv\| (Mean/P99) | AS Cost (Valid%) | Fills | Uptime | Rej Rate | Latency |
|---|---|---|---|---|---|---|---|---|---|
| `fixed_spread` | -7041.96 ± 8184.61 | -0.98 | 14439.33 | 86.32 / 100.00 | 0.49 (64.48%) | 1522.42 | 37.86% | 57.06% | 3.49 us |
| `avellaneda_stoikov` | -1916.12 ± 43147.66 | -1.83 | 63414.44 | 75.35 / 98.58 | 1.13 (62.87%) | 1150.92 | 38.71% | 21.87% | 3.14 us |
| `enhanced_adversarial` | **3476.52 ± 2939.61** | **0.60** | **4276.62** | **36.54 / 48.75** | **0.25** (57.70%) | 1421.92 | **73.74%** | **0.00%** | 4.74 us |

### Held-Out Evaluation Split (`seeds={1001, 2002, 3003, 4004, 5005}`, `n=40` episodes/strategy across 8 regimes)
| Strategy | Net P&L (Mean ± 95% CI) | SharpeEp | Max DD | \|Inv\| (Mean/P99) | AS Cost (Valid%) | Fills | Uptime | Rej Rate | Latency |
|---|---|---|---|---|---|---|---|---|---|
| `fixed_spread` | -7794.18 ± 6065.46 | -1.30 | 15960.77 | 87.24 / 100.00 | 0.42 (63.73%) | 1483.53 | 35.81% | 57.90% | 4.64 us |
| `avellaneda_stoikov` | -16821.09 ± 22937.62 | -1.87 | 61278.95 | 73.76 / 97.15 | 0.90 (64.27%) | 1191.50 | 39.71% | 20.53% | 4.16 us |
| `enhanced_adversarial` | **3301.70 ± 2490.40** | **0.63** | **4101.36** | **36.91 / 49.05** | **0.30** (57.95%) | 1399.70 | **73.80%** | **0.00%** | 6.44 us |

*(Historical note for the results table above: `SharpeEp = per-interval Sharpe * sqrt(intervals)` with `interval = 50` steps and no arbitrary calendar annualization. That earlier `make run` was recorded as `116.61 s` on WSL2 DrvFs and `9.95 s` in Docker; Docker was not available for the latest audit.)*

### Limitations
- Evaluated inside a synthetic event-driven market simulator rather than a live exchange or Yubi tournament venue (no Yubi wire protocol was supplied or invented).
- Held-out evaluation spans 5 seeds across 8 stylized regimes (`n=40` episodes); high-volatility and spoofing-heavy regimes remain loss-making on average, and a finite simulator cannot prove robustness against arbitrary unseen adaptive adversaries.
- Simulation results do not guarantee real-world trading profitability.
