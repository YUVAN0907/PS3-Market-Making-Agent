# Competitive Optimization and Experiment Log

## 1. Objective

This document records the experiments conducted to improve the adversarial market-making agent's performance while controlling inventory risk and adverse selection.

The optimization objective is not simply to maximize gross profit. The strategy must balance:

- Net P&L
- Inventory exposure
- Adverse-selection cost
- Maximum drawdown
- Quote uptime
- Performance across different market regimes

No official Yubi tournament scoring formula was provided. Therefore, the experiments use these metrics as an internal multi-objective evaluation framework, not as a claim about the official leaderboard score.

## 2. Optimization Approach

The strategy was developed incrementally:

1. Fixed-spread market-making baseline.
2. Avellaneda–Stoikov reservation-price and spread adjustments.
3. Inventory-aware quote skew.
4. Volatility-aware quote adjustment.
5. Toxicity-aware quote adjustment.
6. Combined inventory-control configuration.
7. Held-out evaluation using unseen random seeds.

The final candidate combines inventory penalties, target-inventory reversion, volatility skew, and toxicity-aware inventory control.

## 3. Selected Candidate Configuration

The current candidate uses the following configuration:

| Parameter | Value |
|---|---:|
| Convex inventory penalty weight | 1.00 |
| Target inventory reversion weight | 0.25 |
| Dynamic volatility skew weight | 0.25 |
| Toxicity-inventory weight | 0.50 |
| Inventory-size exponent | 2 |

These values represent the selected configuration from the recorded experiments. They should not be interpreted as globally optimal parameters.

## 4. Calibration Results

On the recorded calibration evaluation, the combined candidate achieved:

| Metric | Result |
|---|---:|
| Mean P&L | +4,941.35 |
| P&L standard deviation | 3,071.91 |
| Sharpe ratio | +0.472 |
| Maximum drawdown | 5,451.62 |
| Mean absolute inventory | 10.83 |
| Adverse-selection cost | 2.354 |
| Quote uptime | 71.58% |

These results describe calibration performance and are not evidence of guaranteed out-of-sample profitability.

## 5. Held-Out Evaluation

A separate held-out evaluation used seeds 90001–90005.

| Metric | Combined candidate | Baseline |
|---|---:|---:|
| Mean P&L | +2,923.46 | -3,948.79 |
| Mean maximum drawdown | 7,095.10 | — |
| Mean absolute inventory | 11.39 | — |
| Adverse-selection cost | 2.42 | — |
| Quote uptime | 70.03% | — |

The paired mean P&L improvement over the baseline was +6,872.25, with a confidence-interval half-width of 4,143.41.

The confidence interval is wide. This is evidence of improvement in the tested sample, not proof that the strategy will outperform in every market regime.

A later, broader unseen-seed evaluation is reported separately in `README.md`. Its results should not be merged with this five-seed experiment because the evaluation sets and sample sizes differ.

## 6. Interpretation and Limitations

The experiments indicate that combining inventory controls can improve performance relative to the baseline in the tested synthetic scenarios.

However:

- Performance varies significantly by market regime.
- High-volatility conditions remain difficult.
- Positive aggregate P&L does not imply profitability in every scenario.
- Calibration results must not be presented as held-out results.
- Synthetic agents cannot fully reproduce real market participants or live exchange behaviour.
- The experiment harnesses and some raw CSV outputs were not included in the proposed tracked repository layout. Consequently, not every historical experiment can be reproduced from a clean clone.

The selected configuration is therefore an empirically tested candidate, not a claim of universal optimality.

## 7. Reproducibility

The committed implementation, configuration, tests, and available evidence files provide the basis for evaluating the current candidate.

For reproducible comparisons:

1. Use the same compiler and build configuration.
2. Preserve the random seeds and market scenarios.
3. Keep calibration and held-out seeds separate.
4. Compare against the same baseline.
5. Report P&L together with drawdown, inventory, adverse-selection cost, and quote uptime.
6. Do not tune parameters on held-out evaluation results and then continue calling those results held-out.

