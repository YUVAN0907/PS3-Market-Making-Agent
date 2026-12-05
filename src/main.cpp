#include "core/config.hpp"
#include "evaluation/benchmark.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

void print_usage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "Options:\n"
              << "  --config <path>      Base configuration file (default: config/default.conf)\n"
              << "  --scenarios <path>   Scenarios file (default: config/scenarios.conf)\n"
              << "  --output-dir <path>  Directory for CSV reports (overrides config)\n"
              << "  --steps <N>          Override simulation steps per episode (> 0)\n"
              << "  --help               Show this help message\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    std::string config_path = "config/default.conf";
    std::string scenarios_path = "config/scenarios.conf";
    std::string output_dir_override;
    std::int64_t steps_override = 0;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        }
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--scenarios" && i + 1 < argc) {
            scenarios_path = argv[++i];
        } else if (arg == "--output-dir" && i + 1 < argc) {
            output_dir_override = argv[++i];
        } else if (arg == "--steps" && i + 1 < argc) {
            try {
                steps_override = std::stoll(argv[++i]);
                if (steps_override <= 0) {
                    std::cerr << "Error: --steps must be > 0\n";
                    return 1;
                }
            } catch (const std::exception&) {
                std::cerr << "Error: invalid --steps value\n";
                return 1;
            }
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << '\n';
            print_usage(argv[0]);
            return 1;
        }
    }

    yubi::SystemConfig base_cfg;
    std::string err;
    if (!yubi::load_config_file(config_path, base_cfg, err)) {
        std::cerr << "Configuration error: " << err << '\n';
        return 1;
    }

    if (steps_override > 0) {
        base_cfg.simulation.num_steps = steps_override;
    }
    if (!output_dir_override.empty()) {
        base_cfg.evaluation.output_dir = output_dir_override;
    }

    std::vector<yubi::NamedScenarioConfig> scenarios;
    if (!yubi::load_scenarios_file(scenarios_path, base_cfg, scenarios, err)) {
        std::cerr << "Scenario load error: " << err << '\n';
        return 1;
    }

    std::error_code ec;
    std::filesystem::create_directories(base_cfg.evaluation.output_dir, ec);
    if (ec) {
        std::cerr << "Failed to create output directory '" << base_cfg.evaluation.output_dir
                  << "': " << ec.message() << '\n';
        return 1;
    }

    std::cout << "Yubi Adversarial Market-Making Benchmark (C++17)\n"
              << "  Config:    " << config_path << '\n'
              << "  Scenarios: " << scenarios_path << " (" << scenarios.size() << " regimes)\n"
              << "  Steps/ep:  " << base_cfg.simulation.num_steps << '\n'
              << "  Cal seeds: " << base_cfg.evaluation.calibration_seeds.size()
              << " | Eval seeds: " << base_cfg.evaluation.evaluation_seeds.size() << '\n';

    const yubi::BenchmarkRunner runner(base_cfg, scenarios);
    const yubi::BenchmarkResult result = runner.run_all();

    const std::string episodes_csv =
        base_cfg.evaluation.output_dir + "/episodes.csv";
    const std::string summary_csv =
        base_cfg.evaluation.output_dir + "/summary.csv";

    if (!yubi::BenchmarkRunner::write_episodes_csv(episodes_csv, result.episodes, err)) {
        std::cerr << "CSV write error: " << err << '\n';
        return 1;
    }

    std::vector<yubi::AggregatedStrategyMetrics> all_summaries = result.calibration_summaries;
    all_summaries.insert(all_summaries.end(),
                         result.evaluation_summaries.begin(),
                         result.evaluation_summaries.end());
    if (!yubi::BenchmarkRunner::write_summary_csv(summary_csv, all_summaries, err)) {
        std::cerr << "CSV write error: " << err << '\n';
        return 1;
    }

    std::cout << yubi::BenchmarkRunner::format_terminal_report(result)
              << "Saved CSVs:\n"
              << "  - " << episodes_csv << '\n'
              << "  - " << summary_csv << '\n';

    return 0;
}
