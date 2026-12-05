# PS3 Competitive Optimization Experiment Record

## Evaluation objective

The supplied assignment defines weights (correctness/invariants 35%, engineering 25%, quantitative depth 20%, technical defense 20%) but provides no executable leaderboard formula, score normalization, penalty function, or official opponent specification. Results below therefore use a **provisional multi-objective view**, not an official score: net P&L/dispersion, Sharpe, drawdown, spread capture, post-fill markouts, inventory carry, inventory exposure, fill rate and quote uptime. All candidates are deterministic and use public strategy inputs only.

## Baseline diagnosis

Source: preserved local acceptance benchmark CSV (192 episodes: 8 regimes × 3 calibration/5 evaluation seeds × 3 strategies). The raw CSV was generated in an untracked machine-local build directory and is not available from a fresh clone. Held-out aggregate means:

| Strategy | Net P&L | Variance | SharpeEp | Spread capture | Favorable post-fill | Adverse post-fill | Inventory carry | Fees | Max DD | Mean/max | Fill rate | Uptime |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Fixed spread | -18,595.96 | 665,862,359 | -0.31 | 17,337.31 | 1,639.09 | -10,478.75 | -27,094.36 | 0 | 41,226.57 | 87.62/100 | .497 | 30.77% |
| A–S | 95,445.62 | 73,519,464,309 | -0.30 | 117,827.36 | 13,143.89 | -24,253.10 | -11,052.84 | 0 | 71,115.12 | 57.35/82.83 | .386 | 33.11% |
| Enhanced baseline | -6,356.95 | 471,883,761 | -0.92 | 29,805.91 | 1,629.42 | -6,498.89 | -31,293.40 | 0 | 16,836.06 | 16.56/36.20 | .344 | 69.61% |

Attribution is mark-to-market tick-notional. Post-fill favorable/adverse movement partitions the same fill markout; markout is not deducted twice. No forced liquidation exists, so liquidation cost is zero. Largest aggregate loss component for the enhanced baseline is inventory carry. Regime effects remain large: normal, high-volatility, and spoofing-heavy scenarios lose materially while trend and combined scenarios can be positive.

## Candidate model and units

One isolated ablation was implemented: a convex inventory reservation-price penalty, added to the existing linear A–S inventory shift:

`shift_convex = -w * max_skew_ticks * sign(q) * (abs(q)/soft_limit)^2`.

`q` is contracts (dimensionless count), `soft_limit` is contracts, `max_skew_ticks` is ticks, and `w` is dimensionless. Positive inventory therefore shifts reservation price downward, negative inventory upward, with quadratic growth near the soft limit. Weight zero is exactly the original strategy. The term is clipped by the existing maximum-skew bound. It uses only current inventory and configured limits; no latent fair value, future event, or simulator RNG state is accessible. This tests inventory-carry mitigation; it does not add an unvalidated signal stack or ML.

## Calibration experiment

The temporary calibration harness was compiled against the Release static libraries. Each variant ran the same 8 scenarios and calibration seeds `{42,101,202}` (72 episodes); evaluation split was disabled. Outputs, episode CSVs and configuration snapshots were preserved locally but are untracked and not clone-portable.

| Weight | Net P&L ± 95% CI | SharpeEp | Max DD | Mean abs inventory | AS markout cost | Uptime |
|---:|---:|---:|---:|---:|---:|---:|
| 0.0 | -5,583.90 ± 8,190.71 | -1.049 | 16,469.3 | 17.57 | 2.081 | 68.96% |
| 0.5 | -3,000.44 ± 7,738.79 | -0.848 | 14,796.4 | 17.08 | 2.221 | 68.12% |
| 1.0 | -6,038.60 ± 8,461.54 | -0.832 | 17,494.1 | 16.84 | 2.191 | 67.98% |
| 2.0 | -1,673.33 ± 6,965.94 | -0.635 | 12,962.0 | 15.89 | 2.229 | 69.97% |

Weight 2.0 was frozen for one held-out evaluation because calibration favored it on mean P&L, drawdown, inventory and uptime, despite slightly higher markout cost than weight 0.0. Confidence intervals are wide and overlap; this is provisional selection, not proof of superiority.

## Fresh held-out comparison

Seeds `{80001,80002,80003,80004,80005}` were not used in calibration. Baseline weight 0 and frozen candidate weight 2 were each run on the same seeds/regimes; the two original strategies are also included in each run. The temporary harness source, outputs and configurations were preserved in the local audit workspace but are untracked; therefore those experiments are not reproducible from a clean clone using tracked harnesses.

| Enhanced variant | Net P&L ± 95% CI | SharpeEp | Max DD | Mean abs inventory | AS cost | Uptime |
|---|---:|---:|---:|---:|---:|---:|
| Baseline (w=0) | -5,898.19 ± 6,320.35 | -0.84 | 16,398.53 | 16.56 | 2.38 | 68.03% |
| Convex inventory (w=2) | -2,302.20 ± 5,264.87 | -0.69 | 13,271.95 | 14.73 | 2.33 | 71.11% |

Paired 40-episode net-P&L difference (candidate minus baseline): +3,595.99 ticks, sample SD 8,718.07, normal-approx 95% CI half-width 2,701.76. Candidate improves the measured aggregates but remains negative on mean P&L, has a confidence interval crossing zero, and exhibits regime-level regression in combined-adversarial conditions. It is a promising experiment, not established competitive profitability. No retuning was performed after this held-out result.

| Regime | Baseline P&L | Candidate P&L | Difference | Baseline → candidate mean inventory | Baseline → candidate max DD |
|---|---:|---:|---:|---:|---:|
| Combined adversarial | 12,599.0 | 9,137.9 | -3,461.1 | 15.17 → 14.40 | 6,188.4 → 6,196.3 |
| High toxicity | 7,275.7 | 8,315.1 | +1,039.4 | 34.38 → 25.36 | 5,899.0 → 4,090.8 |
| High volatility | -43,498.3 | -34,041.0 | +9,457.3 | 8.56 → 7.35 | 45,047.8 → 35,084.9 |
| Normal | -23,109.8 | -20,423.4 | +2,686.4 | 7.77 → 7.04 | 23,610.1 → 21,491.1 |
| Price jump | -2,048.6 | -132.0 | +1,916.6 | 15.15 → 13.08 | 10,975.0 → 11,792.3 |
| Spoofing heavy | -19,702.4 | -6,411.0 | +13,291.4 | 9.99 → 7.69 | 21,997.5 → 11,419.7 |
| Strong downtrend | 5,457.8 | 9,234.9 | +3,777.1 | 20.01 → 21.43 | 8,308.2 → 7,927.4 |
| Strong uptrend | 15,841.1 | 15,901.9 | +60.8 | 21.47 → 21.47 | 9,162.2 → 8,173.1 |

## Reproduction and limits

Portable clean Release build/test commands from the repository root are `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release`, `cmake --build build -j1`, and `ctest --test-dir build --output-on-failure`. The 12 suites passed. Host was WSL2 Ubuntu 22.04/GCC 11.4/CMake 3.22.1; mounted-filesystem clock-skew warnings occurred. Official scoring details beyond category weights and a live Yubi API/opponent model were unavailable. No Docker/live venue claims are made. No commits or pushes were performed.

## Inventory-control follow-up

Added isolated zero-default options for asymmetric convex long/short penalties; observable-flow/microprice target reversion; volatility-scaled inventory skew; inventory-size exponent; and toxicity-scaled inventory skew. Baseline options remain zero. Unit-level behavior checks are in `tests/adversarial_market_maker_tests.cpp`.

Calibration ablations each produced an episode CSV, summary CSV, and configuration snapshot in the local untracked audit workspace. All used the same eight configured scenarios and seeds `{42,101,202}` (72 episodes per candidate); held-out evaluation was disabled.

| Variant | P&L ± 95% CI | SharpeEp | Max DD | Mean abs inventory | AS cost | Uptime |
|---|---:|---:|---:|---:|---:|---:|
| Baseline | -5,583.90 ± 8,190.71 | -1.049 | 16,469.3 | 17.57 | 2.081 | 68.96% |
| Symmetric convex | -1,673.33 ± 6,965.94 | -0.635 | 12,962.0 | 15.89 | 2.229 | 69.97% |
| Long-only convex | -5,252.69 ± 7,373.05 | -1.053 | 14,993.7 | 16.14 | 2.317 | 69.96% |
| Short-only convex | -4,651.81 ± 7,565.44 | -0.858 | 15,553.6 | 16.19 | 2.359 | 68.66% |
| Signal target reversion | -1,031.48 ± 6,759.52 | -0.401 | 12,420.4 | 15.76 | 2.514 | 70.74% |
| Dynamic volatility skew | -3,461.75 ± 8,474.24 | -0.834 | 15,180.6 | 15.65 | 2.002 | 69.87% |
| Inventory size power 2 | -259.83 ± 5,773.73 | -0.531 | 9,527.9 | 11.80 | 2.520 | 70.38% |
| Toxicity-scaled inventory skew | -1,897.19 ± 7,141.46 | -0.496 | 13,457.3 | 16.81 | 2.378 | 68.50% |
| Combined ablation | +4,941.35 ± 3,071.91 | +0.472 | 5,451.6 | 10.83 | 2.354 | 71.58% |

The combined candidate uses convex weight 1, target weight .25, dynamic-vol weight .25, toxicity-inventory weight .5, and size exponent 2. It was frozen before fresh-seed evaluation. Untouched seeds `{90001,90002,90003,90004,90005}` were run for baseline and candidate; each run compared all three original strategies under identical scenarios/seeds. Raw CSV/configuration files were preserved locally but are untracked. Enhanced candidate held-out P&L was `+2,923.46 ± 3,239.72`, versus baseline `-3,948.79 ± 6,270.12`; paired delta `+6,872.25`, SD `13,370.00`, approximate 95% CI half-width `4,143.41`. Candidate mean max DD `7,095.1`, mean inventory `11.39`, AS markout `2.42`, uptime `70.03%`; baseline `15,068.7`, `15.93`, `2.00`, and `70.86%`.

Held-out candidate-minus-baseline P&L differences by regime: normal `+20,029`; high volatility `+25,021`; price jump `-2,864`; strong uptrend `+1,398`; strong downtrend `-3,143`; high toxicity `+3,181`; spoofing heavy `+17,988`; combined adversarial `-6,633` (candidate remains positive at `+8,752`). The candidate reduces several major losses but has mixed regimes, higher aggregate markout cost, and a paired confidence interval crossing zero. It is promising, not statistically established as competitive. No tuning followed held-out evaluation, and the default remains the original baseline.

## Proposed tracked evidence layout (not created/copied)

The current CSVs and temporary harnesses are machine-local and untracked. To make these results reproducible from GitHub, include only this evidence package, not build trees or binaries:

- `tools/competitive-optimization/strategy_experiments.cpp`, `inventory_ablation.cpp`, and `inventory_heldout.cpp` (experiment harness sources).
- `results/competitive-optimization/README.md` (compiler/OS, exact commands, candidate equations/units, split policy, seeds, output schema, and caveats).
- `results/competitive-optimization/calibration/<variant>/configuration.txt`, `summary.csv`, and `episodes.csv` for each ablation (baseline plus eight candidates).
- `results/competitive-optimization/heldout/baseline/{configuration.txt,summary.csv,episodes.csv}` and corresponding `heldout/combined/` files.
- `results/competitive-optimization/diagnostics/price_discovery.csv` and `inventory_risk.csv` (per-seed/regime measurements supporting the diagnosis).

No files were copied into this proposed layout in this task; adopting it can be reviewed separately.
