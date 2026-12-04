#pragma once

#include "app/experiments/benchmark.hpp"
#include "app/simulation/cuda_info.hpp"
#include "app/didactic/didactic_session.hpp"
#include "app/simulation/thread_config.hpp"
#include "core/game.hpp"
#include "input/input.hpp"

#include <memory>
#include <optional>
#include <string>

namespace conway::app {

enum class Page {
    Main,
    Cluster,
    ClusterSetup,
    ClusterDidactic,
    Simulation,
    CudaBlocks,
    CudaDidactic,
    Patterns,
    Engines,
    Threads,
    PathInput,
    ThreadInput,
    MPIInput,
    HybridInput,
    ExperimentExecution,
    ComparisonConfig,
    BenchmarkMenu,
    BenchmarkScaling,
    BenchmarkResults,
    Benchmark,
    Didactic
};

enum class MainItem { Didactic, Cluster, Benchmark, Catalog, Engine, Resources, Exit };

struct InteractiveState {
    std::optional<InputData> input;
    std::string path;
    std::string message;
    Engine engine{Engine::Sequential};
    core::CudaBlockSize cudaBlock{core::kDefaultCudaBlock};
    CudaUiInfo cudaInfo;
    int blockSelection{1};
    int requestedThreads{defaultOpenMPThreadCount()};
    int effectiveThreads{0};
    int mpiProcesses{1};
    std::string mpiDraft;
    Page page{Page::Main};
    Page returnAfterCatalog{Page::Main};
    int mainSelection{0};
    int benchmarkSelection{0};
    int patternSelection{0};
    int patternActionSelection{0};
    int engineSelection{0};
    int threadSelection{0};
    bool patternActionsFocused{false};
    std::string pathDraft;
    std::string threadDraft;
    std::unique_ptr<DidacticController> didactic;
    std::optional<BenchmarkResult> benchmark;
    bool benchmarkRunning{false};
};

}
