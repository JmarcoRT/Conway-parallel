#include "benchmark_report.hpp"
#include "progress_reporter.hpp"
#include "settings.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <tuple>

namespace conway::cluster {
namespace {

constexpr auto values = std::tuple_size_v<RankSplit>;

std::vector<std::uint64_t> sustained_rates(const std::vector<double>& all, int size, double cellsPerRow) {
    // Shorter computations are dominated by timer and scheduling noise.
    constexpr double reliableMs = 200;
    std::vector<std::uint64_t> rates;
    double longest = 0;
    for (int r = 0; r < size; ++r) {
        const auto rows = all[r * values], computeMs = all[r * values + 1];
        if (rows <= 0 || computeMs <= 0) return {};
        longest = std::max(longest, computeMs);
        const auto rate = std::llround(rows * cellsPerRow / computeMs);
        rates.push_back(std::clamp<std::uint64_t>(rate, 1, mpi::maxRowWeight));
    }
    if (longest < reliableMs) return {};
    return rates;
}

}

void client_progress(int rank, std::uint64_t id, const std::string& text) {
    if (rank != 0) std::cout << "Benchmark #" << id << ": " << text << std::endl;
}

void root_stage(int rank, std::uint64_t id, const char* name) {
    if (rank == 0) std::cout << "STAGE\t" << id << '\t' << name << std::endl;
}

void reject(int rank, std::uint64_t id, const char* reason) {
    if (rank == 0) std::cout << "REJECT\t" << id << '\t' << reason << std::endl;
}

namespace {

template<class State, class Batch>
std::optional<core::MpiBenchmarkBatchResult> reported(
        Batch batch, State& state, const mpi::RowPartition& part, MPI_Comm comm, const BenchmarkRequest& request) {
    const bool live = progress_enabled();
    core::MpiBatchProgress counters;
    std::optional<ProgressReporter> reporter;
    if (live) reporter.emplace(counters, request.id, part.rank, request.generations);
    return batch(state, part, comm, request.generations, request.diag != nullptr, request.haloDepth,
                 live ? &counters : nullptr);
}

}

std::optional<core::MpiBenchmarkBatchResult> simulate(
        core::GameState& state, const mpi::RowPartition& part, MPI_Comm comm, const BenchmarkRequest& request) {
    return reported(core::run_mpi_benchmark_batch, state, part, comm, request);
}

std::optional<core::MpiBenchmarkBatchResult> simulate(
        core::BitState& state, const mpi::RowPartition& part, MPI_Comm comm, const BenchmarkRequest& request) {
    return reported(core::run_mpi_bit_batch, state, part, comm, request);
}

std::vector<std::uint64_t> report_ranks(const RankSplit& local, MPI_Comm comm,
        const BenchmarkRequest& request, std::size_t width) {
    int rank = 0, size = 0;
    MPI_Comm_rank(comm, &rank);
    MPI_Comm_size(comm, &size);
    std::vector<double> all(rank == 0 ? values * size : 0);
    MPI_Gather(local.data(), values, MPI_DOUBLE, all.data(), values, MPI_DOUBLE, 0, comm);
    if (rank != 0) return {};
    for (int r = 0; r < size; ++r) {
        const auto* v = all.data() + r * values;
        std::cout << std::setprecision(17) << "BENCHRANK\t" << request.id << '\t' << r;
        for (std::size_t i = 0; i < values; ++i) std::cout << '\t' << v[i];
        std::cout << std::endl;
        if (request.diag)
            std::clog << "[bench id=" << request.id << " rank=" << r << " resumen] rows=" << v[0]
                      << " compute_ms=" << v[1] << " halo_ms=" << v[2] << " total_ms=" << v[3]
                      << " compute_ms_por_gen=" << v[1] / request.generations
                      << " halo_ms_por_gen=" << v[2] / request.generations << std::endl;
    }
    return sustained_rates(all, size, static_cast<double>(width) * static_cast<double>(request.generations));
}

}
