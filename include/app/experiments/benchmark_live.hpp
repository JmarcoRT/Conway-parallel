#pragma once

#include "app/experiments/experimental_study.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <vector>

namespace conway::app {

// Live state of a benchmark running on this computer, for its execution screen.
// The benchmark thread writes it outside the measured intervals (the generation
// counter aside); the UI thread only reads snapshots.
enum class LocalPhase { Computing, StartingProcesses, Loading, Collecting };

struct LocalAttempt {
    std::optional<std::size_t> configuration;  // Empty: the sequential reference.
    bool warmup{};
    int round{};
    LocalPhase phase{LocalPhase::Computing};
    std::chrono::steady_clock::time_point started{}, phaseStarted{};
};

struct LocalRecord {
    std::size_t configuration{};
    bool warmup{};
    double milliseconds{};
};

struct LocalBenchmarkView {
    std::size_t width{}, height{};
    int generations{}, warmups{}, repetitions{};
    std::vector<ExecutionConfiguration> configurations;
    std::optional<LocalAttempt> current;
    std::vector<LocalRecord> records;
    std::optional<double> referenceMs;
    std::uint64_t generationsDone{};  // Of CPU attempts that report it.
    std::chrono::steady_clock::time_point started{};
};

class LocalBenchmarkLive {
public:
    std::atomic<std::uint64_t> generations{0};

    void begin(std::size_t width, std::size_t height, int count, int warmups, int repetitions,
               std::vector<ExecutionConfiguration> configurations) {
        std::lock_guard lock(mutex_);
        view_ = {width, height, count, warmups, repetitions, std::move(configurations),
                 {}, {}, {}, 0, std::chrono::steady_clock::now()};
    }
    void startReference() { start(std::nullopt, false, 0); }
    void start(std::optional<std::size_t> configuration, bool warmup, int round,
               LocalPhase phase = LocalPhase::Computing) {
        generations.store(0, std::memory_order_relaxed);
        std::lock_guard lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        view_.current = LocalAttempt{configuration, warmup, round, phase, now, now};
    }
    void phase(LocalPhase next) {
        std::lock_guard lock(mutex_);
        if (!view_.current) return;
        view_.current->phase = next;
        view_.current->phaseStarted = std::chrono::steady_clock::now();
    }
    void finish(double milliseconds) {
        std::lock_guard lock(mutex_);
        if (!view_.current) return;
        if (!view_.current->configuration) view_.referenceMs = milliseconds;
        else view_.records.push_back({*view_.current->configuration, view_.current->warmup, milliseconds});
        view_.current.reset();
    }
    LocalBenchmarkView snapshot() const {
        std::lock_guard lock(mutex_);
        auto copy = view_;
        copy.generationsDone = generations.load(std::memory_order_relaxed);
        return copy;
    }

private:
    mutable std::mutex mutex_;
    LocalBenchmarkView view_;
};

}
