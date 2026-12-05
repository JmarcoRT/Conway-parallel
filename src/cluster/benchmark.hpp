#pragma once

#include "diagnostics.hpp"
#include "input/input.hpp"

#include <mpi.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace conway::cluster {

struct BenchmarkRequest {
    std::uint64_t id, generations;
    std::size_t window, haloDepth;
    const BenchmarkDiagnostics* diag;
};

// On rank 0 returns the cells per millisecond each rank sustained; empty elsewhere
// or when the attempt gave no reliable compute times.
std::vector<std::uint64_t> benchmark(const InputData& input, std::span<const std::uint64_t> weights, MPI_Comm comm,
               const BenchmarkRequest& request, const std::filesystem::path& snapshotPath);

}
