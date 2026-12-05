#pragma once
#include "app/experiments/benchmark_progress.hpp"
#include "app/experiments/benchmark.hpp"
#include "app/experiments/cuda_benchmark.hpp"
#include "app/experiments/rank_timing.hpp"
#include "mpi/client.hpp"
#include <string>

namespace conway::app {
class LocalBenchmarkLive;
// Independent resources: MPI processes are never represented as OpenMP threads.
struct ExecutionConfiguration {
    Engine engine{Engine::Sequential};
    std::optional<int> requestedThreads;
    std::optional<int> requestedProcesses;
    std::optional<core::CudaBlockSize> cudaBlock;
    bool isHybrid() const noexcept { return engine==Engine::MPI && requestedThreads.has_value(); }
    bool operator==(const ExecutionConfiguration&) const = default;
};
struct StudySample {
    std::size_t configurationIndex{};
    int round{}, position{};
    std::size_t executionIndex{}, completedWarmups{};
    double elapsedMs{};
    std::optional<int> minEffectiveThreads, maxEffectiveThreads, observedProcesses;
    std::optional<std::size_t> sessionIndex;
    std::optional<double> loadMs, snapshotMs, requestMs;
    bool equivalent{}, valid{};
    std::optional<CudaMeasurement> cuda;
    std::vector<mpi::RankThreads> threadsByRank;
    std::vector<RankTiming> rankTimings; // Distributed MPI only: one per rank, in rank order.
};
struct StudySession {
    std::size_t configurationIndex{};
    int round{}, declaredSlots{};
    double startupMs{}, closeMs{};
    std::size_t completedWarmups{};
    std::vector<int> workerPids;
    std::string runtime, diagnostic;
    bool cleanupConfirmed{};
};
struct StudySummary {
    std::size_t configurationIndex{}, sampleCount{};
    std::optional<BenchmarkStatistics> statistics;
    std::optional<int> minimumResources, maximumResources;
    std::optional<double> speedup, efficiency;
    bool equivalent{}, valid{};
    std::vector<mpi::RankThreads> threadsByRank;
};
struct DistributedRank {
    std::string hostname;
    std::string ip;
    int threads{};
};
// Sequential time of a board too large to run: scaled from a smaller reference.
struct SequentialEstimate {
    std::size_t referenceSide{};
    int referenceGenerations{};
    double referenceMs{}, milliseconds{};
};
struct ExperimentalStudy {
    std::vector<ExecutionConfiguration> configurations;
    std::vector<StudySample> samples;
    std::vector<StudySession> sessions;
    std::vector<StudySummary> summaries;
    int generations{}, warmups{}, repetitions{};
    bool rotateRight{}, complete{}, cleanupConfirmed{true};
    std::size_t completedWarmupRuns{}, completedLocalWarmups{}, estimatedPeakBytes{}, maxMemoryBytes{};
    mpi::ClientOptions mpiOptions;
    std::string diagnostic;
    std::size_t estimatedDeviceBytes{}, width{}, height{};
    // Confirmed rank order in a persistent group. Empty for locally launched workers.
    std::vector<DistributedRank> distributedRanks;
    std::size_t estimatedServerBytes{}, estimatedRemoteBytes{};
    std::string diagnosticsLog; // Per-session cluster log (bench-diag), when available.
    // Distributed only: the Sequential configuration then has no samples.
    std::optional<SequentialEstimate> sequentialEstimate;
    // Distributed only: one thread with the cluster's 64-cell kernel. Separates
    // the gain of parallelism from the gain of the kernel; efficiency uses it.
    std::optional<double> packedSequentialMs;
};
// Empty launcher/worker resolved from the configured runtime and sibling worker.
mpi::ClientOptions experimentalMPIOptions();
// Internal execution result retains partial evidence on operational failures.
// Invalid input/configuration throws before starting processes. Never retries.
ExperimentalStudy runExperimentalStudy(const InputData&, std::vector<ExecutionConfiguration>,
    int generations, int warmups, int repetitions, bool rotateRight,
    mpi::ClientOptions options={}, std::size_t maxMemoryBytes=256u*1024u*1024u, const BenchmarkProgressCallback& progress = {},
    LocalBenchmarkLive* live = nullptr);
std::vector<StudySummary> summarizeStudy(const ExperimentalStudy&);
void validateStudy(const ExperimentalStudy&);
std::string configurationName(const ExecutionConfiguration&, bool distributed = false);
}
