#pragma once

#include "benchmark.hpp"

#include <mpi.h>
#include <cstdint>
#include <span>
#include <vector>

namespace conway::cluster {

struct GiantBoard {
    std::size_t width, height;
    std::uint32_t seed;
    int density;
};

// Benchmark of a board that never exists in one place: every node generates its
// own rows and the result is checked with population and checksum. Returns like
// benchmark().
std::vector<std::uint64_t> giant_benchmark(const GiantBoard& board, std::span<const std::uint64_t> weights,
        MPI_Comm comm, const BenchmarkRequest& request);

}
