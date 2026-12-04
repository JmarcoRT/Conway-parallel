#pragma once
#include <vector>
#include <cstdint>

#include "app/experiments/scaling_study.hpp"
#include <array>
#include <optional>
#include <string>

namespace conway::app {
enum class ExperimentField : std::size_t {
    Width, Height, Density, Seed, Generations, Warmups, Repetitions, Threads, Source, Processes, Participants, CudaBlocks,
    HybridProcesses, HybridThreads, Count
};
inline constexpr auto kExperimentFieldCount = static_cast<std::size_t>(ExperimentField::Count);

struct ExperimentFormDraft {
    bool sequential{true}, openmp{false}, mpi{false}, cuda{false};
    int parallelEngine{0}; // 0 OpenMP, 1 MPI, 2 CUDA blocks.
    int source{1}; // 0: current loaded pattern; 1: generated board.
    std::array<std::string, kExperimentFieldCount> values;
    bool hybrid{false};
};
struct ClusterBenchmarkMemoryContext {
    std::size_t ranks{};
    std::size_t uiBytes{}, previousStudyBytes{}, previousSnapshotBytes{}, cachedInputBytes{};
    std::size_t didacticWidth{}, didacticHeight{};
    std::vector<std::uint64_t> weights{};  // Row weight of each rank; empty: even rows.
};
struct ExperimentFormConfig {
    std::optional<input::GenerationConfig> generated;
    ExperimentConfig comparison;
    ScalingConfig scaling;
    std::optional<ClusterBenchmarkMemoryContext> clusterMemory;
};
struct ExperimentFormValidation {
    std::array<std::string, kExperimentFieldCount> errors;
    std::optional<ExperimentFormConfig> config;
};
ExperimentFormDraft standardExperimentForm(bool scaling, int currentThreads, bool hasPattern);
input::GenerationConfig parseGeneratedBoard(
    const std::array<std::string, kExperimentFieldCount>& values,
    std::array<std::string, kExperimentFieldCount>& errors);
// Pure validation: no generation, Game construction, measurements or OpenMP changes.
ExperimentFormValidation validateExperimentForm(const ExperimentFormDraft& draft, bool scaling,
                                                const InputData* loaded,
                                                std::optional<ClusterBenchmarkMemoryContext> cluster = {});
}
