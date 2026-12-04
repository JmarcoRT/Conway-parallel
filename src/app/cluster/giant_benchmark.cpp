#include "giant_benchmark.hpp"

#include "../experiments/benchmark_detail.hpp"
#include "../experiments/experiment_input_detail.hpp"
#include "cluster_attempts.hpp"
#include "cluster_benchmark_memory.hpp"
#include "input/row_generator.hpp"

namespace conway::app {
namespace {

constexpr std::size_t referenceSide = 4096;
constexpr int referenceGenerations = 30;

struct ReferenceTimes {
    SequentialEstimate sequential;
    double packedMs{};  // Scaled to the target board, like the sequential estimate.
};

ReferenceTimes measureReference(const input::GenerationConfig& target, int generations,
                                std::atomic<std::uint64_t>* counter) {
    const auto reference = input::generateInput({referenceSide, referenceSide, target.density, target.seed});
    const auto run = detail::runOnce(reference.input, Engine::Sequential, 1, referenceGenerations, counter);
    const double work = static_cast<double>(referenceSide) * referenceSide * referenceGenerations;
    const double target_work = static_cast<double>(target.width) * static_cast<double>(target.height) * generations;
    const auto scale = target_work / work;
    const auto packed = detail::runPackedSequential(reference.input, referenceGenerations);
    return {{referenceSide, referenceGenerations, run.elapsedMs, run.elapsedMs * scale}, packed.elapsedMs * scale};
}

ExperimentInputIdentity identityOf(const input::GenerationConfig& config, const GiantDigest& digest) {
    const auto cells = static_cast<double>(config.width) * static_cast<double>(config.height);
    ExperimentInputIdentity identity{config.width, config.height, static_cast<std::size_t>(digest.initialAlive),
                                     digest.checksum, std::nullopt};
    identity.generated = GeneratedInputIdentity{config.seed, config.density,
        static_cast<double>(digest.initialAlive) / cells, std::string(input::kRowGeneratorVersion)};
    return identity;
}

}

StoredExperiment runGiantClusterBenchmark(ClusterSession& group, const ExecutionRequest& request,
    const ExperimentExecution::PhasePublisher& phase, const std::function<bool()>& cancelled,
    ClusterBenchmarkLive* live) {
    const auto& description = request.description;
    const auto& board = *description.config.generated;
    auto config = description.config.comparison;
    auto groupState = group.snapshot();
    detail::checkGroup(group);
    auto memory = detail::clusterMemoryContext(groupState);
    groupState.result.reset();
    if (description.config.clusterMemory) {
        memory.uiBytes = description.config.clusterMemory->uiBytes;
        memory.previousStudyBytes = description.config.clusterMemory->previousStudyBytes;
    }
    const auto peak = detail::clusterBenchmarkPeak(board.width, board.height, config.repetitions, memory);
    const int processes = static_cast<int>(memory.ranks);
    const auto ensureActive = [&] {
        detail::checkGroup(group);
        if (cancelled()) throw std::runtime_error("Benchmark cancelado después del último intento en curso.");
    };

    auto context = captureExperimentContext({"cluster-" + std::to_string(description.id), std::nullopt, {}});
    config.participants = {{Engine::Sequential}, {Engine::MPI, {}, processes}};
    ExperimentalStudy study{};
    study.configurations = config.participants;
    study.generations = config.generations;
    study.warmups = config.warmups;
    study.repetitions = config.repetitions;
    study.rotateRight = config.rotateRight;
    study.width = board.width;
    study.height = board.height;
    study.maxMemoryBytes = detail::clusterBenchmarkBudget();
    study.estimatedPeakBytes = peak.maximum();
    study.estimatedServerBytes = peak.serverBytes;
    study.estimatedRemoteBytes = peak.remoteBytes;
    for (const auto& member : groupState.members)
        study.distributedRanks.push_back({member.hostname, member.ip, member.threads});
    study.diagnosticsLog = groupState.diagnosticsPath;

    ensureActive();
    phase(ExecutionPhase::Running);
    const auto attempts = detail::checkedAdd(config.warmups, config.repetitions);
    std::size_t completed = 0;
    request.progress(0, attempts);
    auto* counter = live && liveProgressEnabled() ? &live->sequentialGenerations : nullptr;
    if (live) {
        live->begin({board.width, board.height, config.generations, processes, config.warmups, config.repetitions, true});
        live->beginAttempt(LiveEngine::Reference, 0);
    }
    struct StopLive {
        ClusterBenchmarkLive* live;
        ~StopLive() { if (live) live->stop(); }
    } stopLive{live};
    const auto reference = measureReference(board, config.generations, counter);
    study.sequentialEstimate = reference.sequential;
    study.packedSequentialMs = reference.packedMs;
    if (live) {
        live->endAttempt(study.sequentialEstimate->referenceMs);
        live->estimateSequential(study.sequentialEstimate->milliseconds);
    }

    std::optional<GiantDigest> expected;
    const auto measure = [&](std::size_t round) {
        ensureActive();
        if (live) live->beginAttempt(LiveEngine::MPI, round);
        const auto start = detail::Clock::now();
        const auto result = detail::runOperation(group, ClusterSession::GiantAttempt{board, config.generations},
            [&](std::uint64_t id) { if (live) live->submitted(id); });
        if (!result->measurement || !result->measurement->giant)
            throw std::runtime_error("Falta el resultado del tablero gigante.");
        const auto& mpi = *result->measurement;
        if (!expected) expected = mpi.giant;
        StudySample sample{};
        sample.configurationIndex = 1;
        sample.executionIndex = 1 + completed;
        sample.requestMs = std::chrono::duration<double, std::milli>(detail::Clock::now() - start).count();
        sample.elapsedMs = mpi.elapsedMs;
        sample.loadMs = mpi.prepareMs;
        sample.snapshotMs = mpi.collectMs;
        sample.observedProcesses = mpi.processes;
        sample.rankTimings = mpi.ranks;
        sample.equivalent = *mpi.giant == *expected;
        sample.valid = sample.equivalent && mpi.processes == processes;
        if (live) live->endAttempt(sample.elapsedMs);
        request.progress(++completed, attempts);
        return sample;
    };

    for (int warmup = 0; warmup < config.warmups; ++warmup) {
        if (!measure(static_cast<std::size_t>(warmup)).valid)
            throw std::runtime_error("Calentamiento con un resultado distinto entre intentos.");
        ++study.completedWarmupRuns;
    }
    if (config.warmups > 0) {
        ensureActive();
        detail::runOperation(group, ClusterSession::Rebalance{});
    }
    study.samples.reserve(config.repetitions);
    for (int round = 0; round < config.repetitions; ++round) {
        auto sample = measure(static_cast<std::size_t>(config.warmups + round));
        sample.round = round;
        sample.completedWarmups = config.warmups;
        study.samples.push_back(std::move(sample));
    }
    ensureActive();
    study.complete = true;
    if (live) live->finish();
    study.summaries = summarizeStudy(study);
    auto identity = identityOf(board, *expected);
    const auto warmups = study.completedWarmupRuns;
    return {description, std::move(context), ExperimentResult{
        std::move(config), std::move(identity), warmups, {}, {}, std::move(study)}};
}

}
