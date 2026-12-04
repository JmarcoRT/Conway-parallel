#pragma once

#include "app/experiments/benchmark_live.hpp"
#include "ui/theme.hpp"

#include <ftxui/dom/elements.hpp>
#include <string>
#include <vector>

namespace conway::app {

// Processor and memory use of this computer, read from /proc between frames.
class MachineMonitor {
public:
    // Refreshes at most once a second; empty vectors where /proc is missing.
    void sample();
    const std::vector<double>& threads() const { return threads_; }  // Busy fraction.
    double usedGiB() const { return usedGiB_; }
    double totalGiB() const { return totalGiB_; }

private:
    struct Times { unsigned long long busy{}, total{}; };
    std::chrono::steady_clock::time_point last_{};
    std::vector<Times> previous_;
    std::vector<double> threads_;
    double usedGiB_{}, totalGiB_{};
};

struct LocalRunInput {
    LocalBenchmarkView live;
    bool preparing{};
    std::size_t attemptsDone{}, attemptsTotal{};
    std::chrono::steady_clock::time_point now{};
};

// Sections that do not fit `height` are left out, least important first.
ftxui::Element renderLocalRun(const LocalRunInput& input, const MachineMonitor& machine, int width, int height,
                              const ui::theme::Theme& theme);

}
