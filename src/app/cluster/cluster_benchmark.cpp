#include "app/cluster/cluster_benchmark.hpp"

#include "../experiments/benchmark_detail.hpp"
#include "cluster_attempts.hpp"
#include "cluster_benchmark_memory.hpp"
#include "giant_benchmark.hpp"
#include "../experiments/experiment_input_detail.hpp"

namespace conway::app {
namespace {

bool matches(const ClusterMeasurement& sample, const Game& oracle) {
    const auto& board = sample.finalBoard;
    if (sample.generation != oracle.generation() || board.width != oracle.width() || board.height != oracle.height())
        return false;
    for (std::size_t row = 0; row < board.height; ++row)
        for (std::size_t column = 0; column < board.width; ++column)
            if (board.cells[row * board.width + column] != oracle.isAlive(row, column)) return false;
    return true;
}

}

StoredExperiment runClusterBenchmark(ClusterSession& group, const ExecutionRequest& request,
    const ExperimentExecution::PhasePublisher& phase, const std::function<bool()>& cancelled,
    ClusterBenchmarkLive* live) {
    const auto& description = request.description;
    if (description.config.generated && isGiantBoard(description.width, description.height))
        return runGiantClusterBenchmark(group, request, phase, cancelled, live);
    auto config = description.config.comparison;
    auto groupState = group.snapshot();
    detail::checkGroup(group);
    auto memory = detail::clusterMemoryContext(groupState);
    groupState.result.reset();
    if (description.config.clusterMemory) {
        memory.uiBytes = description.config.clusterMemory->uiBytes;
        memory.previousStudyBytes = description.config.clusterMemory->previousStudyBytes;
    }
    const auto budget = detail::clusterBenchmarkBudget();
    const auto peak = detail::clusterBenchmarkPeak(description.width, description.height,
        config.repetitions, memory, budget);
    const int processes = static_cast<int>(memory.ranks);
    const auto ensureActive = [&] {
        detail::checkGroup(group);
        if (cancelled()) throw std::runtime_error("Benchmark cancelado después del último intento en curso.");
    };

    std::optional<input::GeneratedInput> generated;
    if (description.config.generated) generated = input::generateInput(*description.config.generated);
    const auto& board = generated ? generated->input : *request.loaded;
    auto identity = detail::validateInput(board);
    detail::attachGeneratedMetadata(identity, board, generated ? &generated->metadata : nullptr);
    auto context = captureExperimentContext({"cluster-" + std::to_string(description.id),
        generated ? std::nullopt : std::optional{description.patternName}, {}});
    config.participants = {{Engine::Sequential}, {Engine::MPI, {}, processes}};
    ExperimentalStudy study{};
    study.configurations = config.participants;
    study.generations = config.generations;
    study.warmups = config.warmups;
    study.repetitions = config.repetitions;
    study.rotateRight = config.rotateRight;
    study.width = board.width;
    study.height = board.height;
    study.maxMemoryBytes = budget;
    const auto attempts = detail::checkedMultiply(2, detail::checkedAdd(config.warmups, config.repetitions));
    study.estimatedPeakBytes = peak.maximum();
    study.estimatedServerBytes = peak.serverBytes;
    study.estimatedRemoteBytes = peak.remoteBytes;
    for (const auto& member : groupState.members) study.distributedRanks.push_back({member.hostname, member.ip, member.threads});
    study.diagnosticsLog = groupState.diagnosticsPath;

    ensureActive();
    phase(ExecutionPhase::Running);
    std::size_t completed = 0;
    request.progress(0, attempts);
    auto* counter = live && liveProgressEnabled() ? &live->sequentialGenerations : nullptr;
    if (live) {
        live->begin({board.width, board.height, config.generations, processes, config.warmups, config.repetitions});
        live->beginAttempt(LiveEngine::Reference, 0);
    }
    struct StopLive {
        ClusterBenchmarkLive* live;
        ~StopLive() { if (live) live->stop(); }
    } stopLive{live};
    auto reference = detail::runOnce(board, Engine::Sequential, 1, config.generations, counter);
    if (live) live->endAttempt(reference.elapsedMs);
    auto oracle = std::move(reference.finalGame);
    const auto packed = detail::runPackedSequential(board, config.generations);
    if (packed.population != oracle.aliveCount())
        throw std::runtime_error("El cálculo de 64 celdas no coincide con el secuencial.");
    study.packedSequentialMs = packed.elapsedMs;
    bool first = true;
    const auto measure = [&](std::size_t index, std::size_t round) {
        ensureActive();
        if (live) live->beginAttempt(index == 0 ? LiveEngine::Sequential : LiveEngine::MPI, round);
        StudySample sample{};
        sample.configurationIndex = index;
        sample.executionIndex = 1 + completed; // The independent oracle is execution zero.
        if (index == 0) {
            auto local = detail::runOnce(board, Engine::Sequential, 1, config.generations, counter);
            sample.elapsedMs = local.elapsedMs;
            sample.minEffectiveThreads = sample.maxEffectiveThreads = 1;
            sample.equivalent = detail::sameState(local.finalGame, oracle);
        } else {
            const auto start = detail::Clock::now();
            auto initial = first ? std::make_shared<const InputData>(board) : nullptr;
            const auto id = group.submit(ClusterSession::BenchmarkAttempt{config.generations, std::move(initial)});
            if (!id) throw std::runtime_error("El grupo MPI dejó de estar disponible para Benchmark.");
            if (live) live->submitted(*id);
            const auto result = group.waitForResult(*id);
            if (!result->measurement) throw std::runtime_error(result->error.empty() ?
                "Falta el resultado de Benchmark MPI." : result->error);
            first = false;
            const auto& mpi = *result->measurement;
            sample.requestMs = std::chrono::duration<double, std::milli>(detail::Clock::now() - start).count();
            sample.elapsedMs = mpi.elapsedMs;
            sample.loadMs = mpi.prepareMs;
            sample.snapshotMs = mpi.collectMs;
            sample.observedProcesses = mpi.processes;
            sample.rankTimings = mpi.ranks;
            sample.equivalent = matches(mpi, oracle);
        }
        sample.valid = sample.equivalent && (index == 0 || sample.observedProcesses == processes);
        if (live) live->endAttempt(sample.elapsedMs);
        request.progress(++completed, attempts);
        return sample;
    };

    for (int warmup = 0; warmup < config.warmups; ++warmup) {
        for (std::size_t index = 0; index < 2; ++index) {
            if (!measure(index, static_cast<std::size_t>(warmup)).valid) throw std::runtime_error("Calentamiento sin equivalencia con la referencia secuencial.");
            ++study.completedWarmupRuns;
            if (index == 0) ++study.completedLocalWarmups;
        }
    }
    if (config.warmups > 0) {
        ensureActive();
        detail::runOperation(group, ClusterSession::Rebalance{});
    }
    study.samples.reserve(2u * config.repetitions);
    for (int round = 0; round < config.repetitions; ++round) {
        for (int position = 0; position < 2; ++position) {
            auto sample = measure((round + static_cast<std::size_t>(position)) % 2,
                                  static_cast<std::size_t>(config.warmups + round));
            sample.round = round;
            sample.position = position;
            if (sample.configurationIndex == 1) sample.completedWarmups = config.warmups;
            study.samples.push_back(std::move(sample));
        }
    }
    ensureActive();
    study.complete = true;
    if (live) live->finish();
    study.summaries = summarizeStudy(study);
    const auto warmups = study.completedWarmupRuns;
    return {description, std::move(context), ExperimentResult{
        std::move(config), std::move(identity), warmups, {}, {}, std::move(study)}};
}

}
