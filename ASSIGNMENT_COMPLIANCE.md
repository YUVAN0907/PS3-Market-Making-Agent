# Assignment Requirement-to-Evidence Matrix

Statuses reflect executed evidence in this workspace; PASS is not inferred from code presence alone.

| Requirement | Implementation / source | Test or benchmark evidence | Status |
|---|---|---|---|
| Market-making agent and three strategy baselines | `src/strategy/` | `market_maker_tests`, `avellaneda_stoikov_tests`, `adversarial_market_maker_tests` | PASS |
| Adverse-selection/toxic-flow response | `src/signals/toxicity.*`, `src/strategy/adversarial_market_maker.cpp` | `toxicity_tests`; measured aggregate in this audit: mean AS cost 2.64 ticks, 60.52% valid markouts (CSV was machine-local) | PARTIAL |
| Price discovery in eight regimes | `src/simulator/`, public-flow impact | Eight-regime diagnostics were run on calibration seeds; raw CSV is machine-local/untracked; residual tracking error remains | PARTIAL |
| One-command build and sample evaluation | `Makefile`, `CMakeLists.txt` | Fresh `make run BUILD_DIR=build-make-timed OUTPUT_DIR=build-make-timed/results NPROC=2`; all 12 CTest suites and 192-episode benchmark completed | PASS (current host) |
| Three-minute execution limit | benchmark | Full clean make workflow 69.98 s; benchmark 6.18 s on WSL2 Ubuntu 22.04 | PASS (current host only) |
| Dependency pinning | `Dockerfile`, CMake | Ubuntu base digest and exact GCC/CMake/Make package versions specified; apt repository snapshot is not pinned; no external CMake downloads | PARTIAL |
| Invariant tests | `tests/` | 12/12 CTest suites pass | PASS |
| Dynamic generalization / opposing agents | `src/simulator/trader_agents.*` | Eight synthetic regimes; no live adversary API | PARTIAL |
| Out-of-sample evaluation | `src/evaluation/benchmark.*` | Benchmark uses configured held-out seeds in `config/default.conf`; fresh competitive candidates used `{90001..90005}`; raw episode CSVs are machine-local/untracked | PARTIAL |
| Mathematical correctness | `src/strategy/avellaneda_stoikov.cpp`, `src/signals/`, ledger | Hand-calculated AS and attribution tests; not every formula independently tested | PARTIAL |
| Determinism | simulator and matching engine | `simulator_tests`, `matching_engine_tests`; fixed-seed reproducibility | PASS |
| Accounting / ledger reconciliation | `src/execution/ledger.*`, `src/evaluation/pnl_attribution.*` | FIFO/accounting tests and per-episode attribution checks in `evaluation_metrics_tests` | PASS (simulated marks) |
| Risk boundary and kill-switch liquidation | `src/risk/risk_guard.*`, strategy orchestration | `risk_guard_tests`, `market_maker_tests` cover exact limits, pending/cancel-pending exposure, latching, repeated halt, partial fill and inventory preservation; unavailable liquidity liquidation is not applicable because no liquidation is attempted | PARTIAL |
| Docker build and execution | `Dockerfile` | `docker --version` returned `docker: command not found` | NOT TESTED |
| Live Yubi integration | None supplied | No protocol/API available | NOT TESTED |
| Submission documentation and technical defense | `README.md`, `SUBMISSION.md` | Claims updated to latest measured benchmark; submission <800 words | PARTIAL |
