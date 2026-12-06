# Assignment Requirement-to-Evidence Matrix

Statuses reflect implementation and validation evidence available for this submission. PASS indicates executed evidence, not merely code presence.

| Requirement | Implementation / source | Test or benchmark evidence | Status |
|---|---|---|---|
| Market-making agent and three strategy baselines | `src/strategy/` | `market_maker_tests`, `avellaneda_stoikov_tests`, `adversarial_market_maker_tests` | PASS |
| Adverse-selection and toxic-flow response | `src/signals/`, `src/strategy/adversarial_market_maker.cpp` | Toxicity unit tests and adverse-selection markout measurements across simulated regimes | PARTIAL |
| Price discovery across eight regimes | `src/simulator/`, public-flow impact | Eight synthetic market regimes evaluated using deterministic seeds; price-discovery limitations remain | PARTIAL |
| One-command build and sample evaluation | `Makefile`, `CMakeLists.txt` | `make run` completed a clean build, all 12 CTest suites, and a 192-episode benchmark | PASS |
| Three-minute execution limit | Benchmark workflow | Full clean workflow completed in 69.98 seconds; benchmark completed in approximately 6.18 seconds in the recorded WSL2 audit | PASS (tested environment) |
| Dependency pinning | `Dockerfile`, CMake | Ubuntu base image pinned by digest and exact GCC, CMake, and Make package versions specified; apt repository snapshot is not pinned | PARTIAL |
| Invariant tests | `tests/` | 12/12 CTest suites passed | PASS |
| Dynamic generalization and opposing agents | `src/simulator/trader_agents.*` | Noise, informed, momentum, and spoofing agents evaluated across eight synthetic regimes; no live adversary API available | PARTIAL |
| Out-of-sample evaluation | `src/evaluation/benchmark.*`, `config/default.conf`, `results/evidence/` | Separate calibration and held-out seed evaluations; unseen-seed evidence included in the repository | PASS (simulated evaluation) |
| Mathematical correctness | `src/strategy/`, `src/signals/`, `src/execution/ledger.*` | Hand-calculated strategy and accounting tests; not every mathematical formula has independent verification | PARTIAL |
| Determinism | Simulator and matching engine | Fixed-seed reproducibility tests in `simulator_tests` and `matching_engine_tests` | PASS |
| Accounting and ledger reconciliation | `src/execution/ledger.*`, `src/evaluation/pnl_attribution.*` | FIFO accounting tests and per-episode attribution checks | PASS (simulated marks) |
| Risk boundaries and kill-switch behavior | `src/risk/risk_guard.*`, strategy orchestration | Tests cover exact limits, pending and cancel-pending exposure, latching, repeated halt, partial fills, and inventory preservation | PARTIAL |
| Docker build and containerized tests | `Dockerfile` | Successfully built `ps3-agent-revised:latest`; containerized build and test workflow passed all 12 CTest suites | PASS |
| Live Yubi integration | No API or wire protocol supplied | No live exchange integration or tournament execution claimed | NOT TESTED |
| Submission documentation and technical defense | `README.md`, `SUBMISSION.md` | Required eight submission sections documented; benchmark claims and limitations disclosed | PASS |

## Important Limitations

- The market environment is a deterministic synthetic simulator, not a live exchange.
- No official Yubi API, wire protocol, or executable opponent specification was supplied.
- Toxicity detection and adversarial robustness are evaluated against the implemented synthetic agents; arbitrary live adversaries are not covered.
- The risk kill switch cancels tracked resting quotes and rejects new proposals, but does not liquidate existing inventory.
- Docker image build and containerized build/test validation succeeded. A separate `docker run` execution is not claimed here.
- Dependency reproducibility is improved through a pinned Ubuntu base image and exact package versions, but the apt repository snapshot is not pinned.
