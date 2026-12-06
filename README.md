# Adversarial Market-Making Agent (Yubi Engineering Campus Challenge — Problem Statement 3)

## A. Project Overview

A deterministic C++17 market-making engine and adversarial evaluation suite for **Problem Statement 3: Adversarial Market-Making Agent**.

**Design goals**
- Quote continuously on both sides using integer tick prices (`PriceTick`) and exact fixed-point accounting (`MoneyFp`, 1 tick-unit = 10,000 micro-units).
- Keep simulation, signal extraction, quoting strategy, pre-trade risk, matching and accounting strictly separated.
- Detect and mitigate adverse selection, volatility shocks and spoofing-like liquidity distortion **without** access to the simulator's hidden fair value.
- Guarantee reproducibility (`std::mt19937_64`, fixed seeds) and verify invariants with automated CTest suites.

**One-line summary:** the strategy proposes quotes, the independent risk guard decides what may reach the book, and the execution layer reports what actually happened.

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
| `src/core/` | Core types & config | Checked `PriceTick`/`Quantity`/`OrderId`/`MoneyFp` arithmetic, event types, `.conf` parsing and validation. |
| `src/order_book/` | Order book & matching | `std::map` + `std::deque` + `std::unordered_map` FIFO price-time book; GTC/IOC/FOK; partial fills; self-trade prevention. |
| `src/execution/` | Accounting ledger | FIFO-lot realized/unrealized P&L, maker/taker fees, drawdown, duplicate `TradeId` protection. |
| `src/risk/` | Independent risk guard | Non-netted pending exposure (including `CancelPending`), size/notional/staleness checks, self-trade prevention, latching loss kill switch. |
| `src/simulator/` | Market simulator | GARCH-clustered volatility and jumps for a hidden fair value; noise, informed, momentum and spoofing traders; 8 regimes. |
| `src/signals/` | Signal engine | Observable microprice, order-book imbalance (excluding own orders), causal EWMA volatility, signed trade flow, rule-based toxicity in `[0, 1]`. |
| `src/strategy/` | Quoting strategies | `FixedSpreadMarketMaker`, `AvellanedaStoikovMarketMaker`, `EnhancedAdversarialMarketMaker`. |
| `src/evaluation/` | Benchmark engine | Exact-horizon markouts, censored-markout accounting, interval Sharpe, P&L attribution, multi-seed summaries, CSV export. |

---

## C. Strategy Implementations

1. **`FixedSpreadMarketMaker`** (`src/strategy/market_maker.hpp`): symmetric fixed half-spread around the observable mid, with a deadband to keep queue priority. No inventory skew or toxicity defence, so it accumulates inventory and is frequently rejected by the risk guard.
2. **`AvellanedaStoikovMarketMaker`** (`src/strategy/avellaneda_stoikov.hpp`): inventory-aware reservation price and volatility-dependent spread using causal EWMA volatility and passive-only (non-crossing) bounds. Controls inventory better than fixed spread but gets picked off in toxic and jump regimes.
3. **`EnhancedAdversarialMarketMaker`** (`src/strategy/adversarial_market_maker.hpp`): the Avellaneda–Stoikov baseline plus signal-engine features: bounded reservation skew, toxicity-attenuated microprice anchor, toxicity and book-stress spread widening, directional adverse-flow asymmetry, toxicity- and inventory-based size tapering, one-sided quoting, full withdrawal under extreme toxicity or volatility, and the inventory-control extensions listed in section D.

---

## D. Mathematical Models (implemented in source)

- **Midprice:** `m = 0.5 * (best_bid + best_ask)`
- **Microprice** (`Q_b + Q_a > 0`): `micro = (best_bid * Q_a + best_ask * Q_b) / (Q_b + Q_a)`
- **Order-book imbalance:** `OBI = (sum_bids - sum_asks) / (sum_bids + sum_asks)` over the configured depth, excluding the agent's own resting orders.
- **EWMA volatility:** `var_t = lambda * var_{t-1} + (1 - lambda) * (m_t - m_{t-1})^2`, `sigma_t = sqrt(var_t)`, clamped to `[min_vol, max_vol]`.
- **Baseline reservation price:** `r = m - q * gamma * sigma^2 * tau`
- **Approximate optimal half-spread:** `delta_base = (1 / gamma) * ln(1 + gamma / kappa) + 0.5 * gamma * sigma^2 * tau`
- **Enhanced reservation price:**
  `r = m + clamp( S_linear + S_convex + w_micro * (1 - tox) * clamp(micro - m, -2, 2), -max_skew, max_skew )`
  - `q_err = q - q_target`, with `q_target = w_target * soft_limit * clamp(flow_imbalance + microprice_signal, -1, 1)`
  - `S_linear = -q_err * gamma * sigma^2 * tau * (1 + w_vol * sigma / sigma_ref) * (1 + w_tox * tox)`
  - `S_convex = -w_convex * max_skew * sign(q_err) * (q_err / soft_limit)^2`
- **Enhanced side half-spread:** `delta_side = delta_base + k_tox * tox * max(1, sigma) + k_stress * book_stress + asym_side`
- **Quote size:** `base_size * toxicity_factor * (1 - |q| / soft_limit)^p` on the inventory-increasing side (`p` = `inventory_size_exponent`).
- **Toxicity score `[0, 1]`:** EWMA-smoothed weighted combination of confidence-scaled signed-flow imbalance, excess trade intensity, momentum-aligned price impact with causal post-trade markout, excess volatility, and cancellation/OBI book stress.
- **Adverse-selection markout:** `AS_cost = trade_sign * (m_{t+H} - m_t)` evaluated strictly at `t + H` (`H = 10`); missing marks are counted separately as censored.

---

## E. Risk Management

`RiskGuard` (`src/risk/risk_guard.hpp`) validates every proposal independently of the strategy, before it reaches the matching engine:

- **Inventory with pending exposure (no netting):** `q + sum(B_i) <= max_long` and `q - sum(A_i) >= -max_short`, where `B_i`/`A_i` include `Submitted`, `Active`, `PartiallyFilled` and `CancelPending` orders until cancellation is acknowledged.
- **Order and notional caps:** rejects `quantity > max_order_quantity`, non-positive price/quantity, and per-order or worst-case notional above `max_notional_exposure`.
- **Self-trade and crossing prevention:** rejects crossed quote pairs and orders that would cross the agent's own open or cancel-pending quotes.
- **Stale data and kill switch:** rejects stale, empty or crossed market data (`age > max_market_data_staleness`); permanently latches `cancel_all` once `net_pnl <= -max_loss_threshold`.

**Kill-switch semantics (known limit):** the latched kill switch rejects new quotes and instructs the strategy to cancel its resting quotes. It does **not** liquidate existing inventory; the position stays marked to market. Reset is explicit and intended for operator or harness use. Tests cover latching, repeated activation, quote cancellation, rejection while latched, and inventory preservation after a partial fill.

---

## F. Market Simulation

`MarketSimulator` (`src/simulator/market_simulator.hpp`) runs deterministic single-threaded steps:

- **Hidden fair value:** volatility-clustered (GARCH-style) variance, drift and Bernoulli/Gaussian jumps. It is never exposed to strategies or signal extractors.
- **Participants:** noise traders (passive and market flow, aging cancels), informed traders (trade against a stale best bid/offer using the hidden value), momentum traders (causal trend followers), spoofing traders (large passive orders cancelled after 2–5 steps or near the touch).
- **Price discovery:** passive liquidity re-anchors using a decaying, bounded impact of signed public aggressive flow.
- **8 regimes** (`config/scenarios.conf`): `normal`, `high_volatility`, `price_jump`, `strong_uptrend`, `strong_downtrend`, `high_toxicity`, `spoofing_heavy`, `combined_adversarial`.

---

## G. Build and Execution

### One command
```bash
make run
```
Builds (CMake Release), runs all 12 CTest suites, runs the 192-episode benchmark (`./build/yubi_mm`) and writes `results/episodes.csv` and `results/summary.csv`. `BUILD_DIR` and `OUTPUT_DIR` can be overridden, e.g. `make run BUILD_DIR=build-audit OUTPUT_DIR=build-audit/results`.

Measured on Ubuntu 24.04 / GCC 13.3: 12/12 tests pass; the benchmark takes about 4 s and the full workflow about 30 s on 2 cores.

### Native commands
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/yubi_mm
```

### Docker
```bash
docker build -t yubi-mm-agent:latest .
docker run --rm yubi-mm-agent:latest
```
The Dockerfile pins the Ubuntu base image by digest and installs exact GCC, CMake and Make package versions; the apt repository snapshot itself is not pinned. The image build and containerized build/test step were verified (all 12 CTest suites passed). `docker run` executes `make run`; its run time is not separately recorded here.

---

## H. Benchmark Results & Limitations

All numbers are in **ticks**, from the synthetic simulator, with 10,000 steps per episode, `markout_H = 10`, Sharpe interval 50 steps and max inventory 100. Regenerate them with `make run`.

### Default configuration and how it was chosen
`config/default.conf` enables the enhanced agent's inventory controls: convex penalty 1.0, target reversion 0.25, volatility skew 0.25, toxicity skew 0.5, size exponent 2. They were selected on **calibration seeds `{42, 101, 202}`** only, then checked on seeds `{1001, 2002, 3003, 4004, 5005}` and on **30 further seeds `{7001..7030}` (240 episodes) that were never used for tuning**. Setting all weights to 0 and the exponent to 1 restores the plain baseline. Experiment details are in `COMPETITIVE_OPTIMIZATION.md`; exact configs, episode CSVs and `compare_runs.py` for the unseen-seed run are in `results/evidence/`.

### Held-out split (seeds `{1001, 2002, 3003, 4004, 5005}`, n = 40 per strategy)

| Strategy | Net P&L (mean ± 95% CI) | Sharpe (episode) | Max drawdown | \|Inventory\| mean / p99 | Uptime |
|---|---:|---:|---:|---:|---:|
| `fixed_spread` | -18,595.96 ± 7,996.84 | -0.31 | 41,226.57 | 87.62 / 99.60 | 30.77% |
| `avellaneda_stoikov` | +95,445.62 ± 84,028.62 | -0.30 | 71,115.12 | 57.35 / 74.15 | 33.11% |
| `enhanced_adversarial` | **+3,635.99 ± 3,272.51** | **0.31** | **6,472.20** | **11.21 / 24.60** | 71.35% |

Avellaneda–Stoikov's higher *mean* comes from a few very large directional wins in the trend regimes (median -28,508, max drawdown 71,115, inventory 57). It is not comparable on risk.

### By regime (held-out mean net P&L, enhanced agent)

| Regime | fixed_spread | avellaneda_stoikov | enhanced_adversarial |
|---|---:|---:|---:|
| normal | -41,449 | -42,825 | -2,347 |
| high_volatility | -49,942 | -48,485 | -16,052 |
| price_jump | -19,889 | -28,708 | +3,025 |
| strong_uptrend | +6,052 | +633,886 | +16,315 |
| strong_downtrend | -1,155 | +297,251 | +10,498 |
| high_toxicity | +4,692 | +36,102 | +6,831 |
| spoofing_heavy | -43,937 | -53,599 | +611 |
| combined_adversarial | -3,140 | -30,057 | +10,206 |

### Unseen-seed check (seeds `{7001..7030}`, n = 240, enhanced agent)

| Configuration | Net P&L ± 95% CI | Median | Profitable episodes | Mean max drawdown |
|---|---:|---:|---:|---:|
| Inventory controls off | -4,460 ± 2,641 | 4,698 | 55% | 15,832 |
| **Default (controls on)** | **+3,193 ± 1,414** | 4,958 | 67% | 7,046 |

Paired improvement from the controls: **+7,654 ± 1,747 per episode** (166 of 240 episodes improved).

### Limitations
- **Synthetic market only.** There is no live exchange or Yubi tournament venue, and no Yubi wire protocol was supplied, so none was invented. Results do not guarantee real-world profitability.
- **High-volatility remains loss-making** (about -16k per episode on average), and the worst single unseen-seed episode lost about 41k.
- **Kill switch does not liquidate inventory** (see section E).
- **Trend regimes do not follow the hidden drift.** In `strong_uptrend` and `strong_downtrend` the simulated book stays near its starting price while the hidden value moves far away, so those regimes test inventory carry, not true price discovery.
- **Finite scenarios.** Eight stylized regimes cannot prove robustness against arbitrary adaptive adversaries.
- **Earlier results.** Before the benchmark was fixed to read the `[strategy]` inventory-control weights from the config, the enhanced agent measured -6,356.95 on the held-out split with the weights effectively off. Older result tables from previous simulator versions are not reproduced here.

### Related documents
- `SUBMISSION.md`: the 8-section write-up for the challenge.
- `COMPETITIVE_OPTIMIZATION.md`: inventory-control experiments and calibration/held-out evidence.
- `ASSIGNMENT_COMPLIANCE.md`: requirement-to-evidence matrix.
