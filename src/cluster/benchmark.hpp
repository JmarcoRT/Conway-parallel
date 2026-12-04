#pragma once

#include "diagnostics.hpp"
#include "input/input.hpp"

#include <mpi.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

namespace conway::cluster {

struct BenchmarkRequest {
    std::uint64_t id, generations;
    std::size_t window, haloDepth;
    const BenchmarkDiagnostics* diag;
};

void benchmark(const InputData& input, std::span<const std::uint64_t> weights, MPI_Comm comm,
               const BenchmarkRequest& request, const std::filesystem::path& snapshotPath);

}
