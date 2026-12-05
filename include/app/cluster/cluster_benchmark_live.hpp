#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace conway::app {

// Live state of a running cluster Benchmark, for the execution screen. The
// benchmark thread writes it; the UI thread only reads snapshots.
using LiveClock = std::chrono::steady_clock;

// Calibrated sequential cost (Release) and the fixed cluster overhead measured
// between homes over ZeroTier at N=4000; used until real rounds are measured.
inline constexpr double kSequentialNsPerCell = 4.35;
inline constexpr double kDefaultClusterOverheadMs = 5200;

// CONWAY_PROGRESS=0 disables the per-generation counters (sequential and MPI).
inline bool liveProgressEnabled() {
    const char* value = std::getenv("CONWAY_PROGRESS");
    return !(value && std::string_view(value) == "0");
}

struct ClusterBenchmarkPlan {
    std::size_t width{}, height{};
    int generations{}, processes{}, warmups{}, repetitions{};
    bool estimatedSequential{};  // Huge boards: only MPI runs in the rounds.
};

enum class LiveEngine { Reference, Sequential, MPI };

// One round: warm-up rounds do not count in the statistics. Order alternates
// between measured rounds: round 0 Sequential→MPI, round 1 MPI→Sequential…
struct LiveRound {
    bool warmup{};
    int index{};    // 0-based among warm-ups or among measured rounds.
    bool mpiFirst{};
    std::optional<double> sequentialMs, mpiMs;
    bool done() const { return sequentialMs && mpiMs; }
};

struct LiveAttempt {
    LiveEngine engine{LiveEngine::Reference};
    std::size_t round{};  // Index in ClusterBenchmarkLiveView::rounds (none for Reference).
    std::uint64_t mpiId{}; // Cluster operation id of an MPI attempt, once submitted.
    LiveClock::time_point started{};
};

struct ClusterBenchmarkLiveView {
    bool running{}, finished{};
    ClusterBenchmarkPlan plan;
    std::vector<LiveRound> rounds;
    std::optional<LiveAttempt> current;
    std::uint64_t sequentialGenerations{};  // Of the sequential attempt in progress.
    std::optional<double> referenceMs;      // Independent oracle run, before the rounds.
    double overheadMs{kDefaultClusterOverheadMs};
    bool overheadMeasured{};
    LiveClock::time_point started{}, ended{};
};

// Remaining-time model: before any measurement, T_seq = 4.35 ns per cell and
// generation and T_mpi = T_seq / P + overhead; afterwards the mean of the real
// attempts of each engine. The attempt in progress uses its generation progress
// when known.
struct LiveEstimate {
    double elapsedMs{}, remainingMs{}, totalMs{};
    bool measured{}; // false: still the calibrated formula only.
};

inline double estimatedSequentialMs(const ClusterBenchmarkPlan& plan) {
    return kSequentialNsPerCell * 1e-6 * static_cast<double>(plan.width) * static_cast<double>(plan.height) *
           plan.generations;
}

inline double estimatedMpiMs(const ClusterBenchmarkPlan& plan, double overheadMs) {
    return estimatedSequentialMs(plan) / std::max(1, plan.processes) + overheadMs;
}

// `mpiDone`/`mpiTotal`: generation progress of the MPI attempt in progress (rank 0).
inline LiveEstimate estimateRemaining(const ClusterBenchmarkLiveView& view, LiveClock::time_point now,
                                      std::uint64_t mpiDone = 0, std::uint64_t mpiTotal = 0) {
    LiveEstimate estimate;
    const auto end = view.finished ? view.ended : now;
    estimate.elapsedMs = view.started == LiveClock::time_point{} ? 0 :
        std::chrono::duration<double, std::milli>(end - view.started).count();
    if (view.finished) { estimate.totalMs = estimate.elapsedMs; estimate.measured = true; return estimate; }
    double seqSum = 0, mpiSum = 0;
    int seqCount = 0, mpiCount = 0;
    for (const auto& round : view.rounds) {
        if (round.sequentialMs) { seqSum += *round.sequentialMs; ++seqCount; }
        if (round.mpiMs) { mpiSum += *round.mpiMs; ++mpiCount; }
    }
    if (view.referenceMs) { seqSum += *view.referenceMs; ++seqCount; }
    estimate.measured = seqCount || mpiCount;
    const double seq = seqCount ? seqSum / seqCount : estimatedSequentialMs(view.plan);
    const double mpi = mpiCount ? mpiSum / mpiCount : estimatedMpiMs(view.plan, view.overheadMs);
    double remaining = 0;
    if (!view.referenceMs && !(view.current && view.current->engine == LiveEngine::Reference)) remaining += seq;
    for (std::size_t i = 0; i < view.rounds.size(); ++i) {
        const auto& round = view.rounds[i];
        const bool currentRound = view.current && view.current->engine != LiveEngine::Reference && view.current->round == i;
        if (!round.sequentialMs && !(currentRound && view.current->engine == LiveEngine::Sequential)) remaining += seq;
        if (!round.mpiMs && !(currentRound && view.current->engine == LiveEngine::MPI)) remaining += mpi;
    }
    if (view.current) {
        const double running = std::chrono::duration<double, std::milli>(now - view.current->started).count();
        const bool isMpi = view.current->engine == LiveEngine::MPI;
        const double expected = isMpi ? mpi : seq;
        const std::uint64_t done = isMpi ? mpiDone : view.sequentialGenerations;
        const std::uint64_t total = isMpi ? mpiTotal : static_cast<std::uint64_t>(view.plan.generations);
        double left = std::max(0.0, expected - running);
        // Generation progress, when available, refines the sequential attempt;
        // MPI also has distribution and collection, so only extend, never shorten.
        if (done > 0 && total > 0 && done < total) {
            const double byProgress = running * (static_cast<double>(total) / static_cast<double>(done) - 1);
            left = isMpi ? std::max(left, byProgress) : byProgress;
        }
        remaining += left;
    }
    estimate.remainingMs = remaining;
    estimate.totalMs = estimate.elapsedMs + remaining;
    return estimate;
}

class ClusterBenchmarkLive {
public:
    std::atomic<std::uint64_t> sequentialGenerations{0};

    // Before a new run: drop the previous view but keep the measured overhead.
    void reset() {
        std::lock_guard lock(mutex_);
        const auto overhead = view_.overheadMs;
        const auto measured = view_.overheadMeasured;
        view_ = {};
        view_.overheadMs = overhead;
        view_.overheadMeasured = measured;
    }
    void begin(const ClusterBenchmarkPlan& plan) {
        std::lock_guard lock(mutex_);
        const auto overhead = view_.overheadMs;
        const auto measured = view_.overheadMeasured;
        view_ = {};
        view_.overheadMs = overhead;
        view_.overheadMeasured = measured;
        view_.running = true;
        view_.plan = plan;
        view_.started = LiveClock::now();
        for (int w = 0; w < plan.warmups; ++w) view_.rounds.push_back({true, w, false, {}, {}});
        for (int r = 0; r < plan.repetitions; ++r)
            view_.rounds.push_back({false, r, !plan.estimatedSequential && r % 2 == 1, {}, {}});
    }
    void beginAttempt(LiveEngine engine, std::size_t round) {
        sequentialGenerations.store(0, std::memory_order_relaxed);
        std::lock_guard lock(mutex_);
        view_.current = LiveAttempt{engine, round, 0, LiveClock::now()};
    }
    // Every round compares against the same scaled sequential time.
    void estimateSequential(double milliseconds) {
        std::lock_guard lock(mutex_);
        view_.referenceMs = milliseconds;
        for (auto& round : view_.rounds) round.sequentialMs = milliseconds;
    }
    void submitted(std::uint64_t id) {
        std::lock_guard lock(mutex_);
        if (view_.current) view_.current->mpiId = id;
    }
    void endAttempt(double elapsedMs) {
        std::lock_guard lock(mutex_);
        if (!view_.current) return;
        const auto& attempt = *view_.current;
        if (attempt.engine == LiveEngine::Reference) view_.referenceMs = elapsedMs;
        else if (attempt.round < view_.rounds.size()) {
            auto& round = view_.rounds[attempt.round];
            (attempt.engine == LiveEngine::MPI ? round.mpiMs : round.sequentialMs) = elapsedMs;
            // Fixed overhead measured in this group: MPI minus the ideal T_seq / P.
            if (round.done()) {
                view_.overheadMs = std::max(0.0, *round.mpiMs - *round.sequentialMs / std::max(1, view_.plan.processes));
                view_.overheadMeasured = true;
            }
        }
        view_.current.reset();
    }
    void finish() {
        std::lock_guard lock(mutex_);
        view_.running = false;
        view_.finished = true;
        view_.current.reset();
        view_.ended = LiveClock::now();
    }
    void stop() {
        std::lock_guard lock(mutex_);
        if (view_.finished) return;
        view_.running = false;
        view_.current.reset();
        view_.ended = LiveClock::now();
    }
    ClusterBenchmarkLiveView snapshot() const {
        std::lock_guard lock(mutex_);
        auto copy = view_;
        copy.sequentialGenerations = sequentialGenerations.load(std::memory_order_relaxed);
        return copy;
    }

private:
    mutable std::mutex mutex_;
    ClusterBenchmarkLiveView view_;
};

}
