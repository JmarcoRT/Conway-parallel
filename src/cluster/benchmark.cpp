#include "benchmark.hpp"
#include "progress_reporter.hpp"
#include "settings.hpp"
#include "transfer.hpp"
#include "core/engines/mpi.hpp"

#include <algorithm>
#include <cmath>

#include <array>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace conway::cluster {
namespace {
using Clock = BenchmarkDiagnostics::Clock;

// cluster.py client watches these lines to warn about a stalled stage.
void client_progress(int rank, std::uint64_t id, const std::string& text) {
    if (rank != 0) std::cout << "Benchmark #" << id << ": " << text << std::endl;
}

void root_stage(int rank, std::uint64_t id, const char* name) {
    if (rank == 0) std::cout << "STAGE\t" << id << '\t' << name << std::endl;
}

void reject(int rank, std::uint64_t id, const char* reason) {
    if (rank == 0) std::cout << "REJECT\t" << id << '\t' << reason << std::endl;
}

std::optional<core::MpiBenchmarkBatchResult> simulate(
        core::GameState& state, const mpi::RowPartition& part, MPI_Comm comm, const BenchmarkRequest& request) {
    const bool live = progress_enabled();
    core::MpiBatchProgress counters;
    std::optional<ProgressReporter> reporter;
    if (live) reporter.emplace(counters, request.id, part.rank, request.generations);
    return core::run_mpi_benchmark_batch(state, part, comm, request.generations, request.diag != nullptr,
                                         request.haloDepth, live ? &counters : nullptr);
}

void log_simulation(const BenchmarkRequest& request, int rank, const core::MpiBenchmarkBatchResult& batch,
                    double prepareMs) {
    std::clog << "[bench id=" << request.id << " rank=" << rank << " simulation end]"
              << " prepare_ms=" << prepareMs << " total_ms=" << batch.elapsedMs
              << " steady_total_ms=" << batch.elapsedMs
              << " compute_ms=" << batch.computeMs << " halo_ms=" << batch.haloMs
              << " validate_ms=0 batch_validation_ms=" << batch.validationMs
              << " population_ms=" << batch.populationMs << " final_barrier_ms=0"
              << " final_alive=" << batch.population
              << " halo_depth=" << batch.haloDepth << " exchanges=" << batch.exchanges << std::endl;
}

using RankSplit = std::array<double, 6>;  // rows, compute, halo, total, prepare, collect.

void report_ranks(const std::vector<double>& all, int size, const BenchmarkRequest& request) {
    constexpr auto values = std::tuple_size_v<RankSplit>;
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
}

std::vector<std::uint64_t> sustained_rates(const std::vector<double>& all, int size, double cellsPerRow) {
    // Shorter computations are dominated by timer and scheduling noise.
    constexpr double reliableMs = 100;
    constexpr auto values = std::tuple_size_v<RankSplit>;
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

bool write_snapshot(const std::vector<std::uint8_t>& board, const std::filesystem::path& path,
                    const BenchmarkDiagnostics* diag) {
    const auto start = begin_stage(diag, "write_snapshot", board.size());
    std::ofstream snapshot(path, std::ios::binary | std::ios::trunc);
    snapshot.write(reinterpret_cast<const char*>(board.data()), board.size());
    snapshot.close();
    end_stage(diag, "write_snapshot", start, snapshot ? nullptr : "No se pudo guardar el tablero final MPI.");
    return static_cast<bool>(snapshot);
}
}

std::vector<std::uint64_t> benchmark(const InputData& input, std::span<const std::uint64_t> weights, MPI_Comm comm,
               const BenchmarkRequest& request, const std::filesystem::path& snapshotPath) {
    int rank = 0;
    MPI_Comm_rank(comm, &rank);
    const auto size = static_cast<int>(weights.size());
    const auto [id, generations, window, haloDepth, diag] = request;
    mpi::RowPartition part{};
    core::GameState state{};
    if (diag) std::clog << "[bench id=" << id << " rank=" << rank
                        << " transfer] window_blocks=" << window << " block_bytes=" << distributionBlockBytes << std::endl;
    root_stage(rank, id, "reparto");
    client_progress(rank, id, "reparto de G0");
    const auto prepareStart = Clock::now();
    if (!distribute(input, weights, comm, part, state, nullptr, diag, window)) {
        reject(rank, id, "No se pudo preparar G0 para Benchmark.");
        return {};
    }
    const double prepareMs = BenchmarkDiagnostics::milliseconds(Clock::now() - prepareStart);
    client_progress(rank, id, "simulación de " + std::to_string(generations) + " generaciones sobre " +
                    std::to_string(part.rowCount) + "x" + std::to_string(state.width) + " celdas");
    if (diag) std::clog << "[bench id=" << id << " rank=" << rank << " simulation begin] generations="
                        << generations << " rows=" << part.rowCount << " width=" << state.width << std::endl;
    root_stage(rank, id, "simulacion");
    const auto batch = simulate(state, part, comm, request);
    if (!batch) {
        reject(rank, id, "Estado o partición incompatible para Benchmark.");
        return {};
    }
    const double elapsedMs = core::maximum_rank_milliseconds(batch->elapsedMs, comm);
    if (diag) log_simulation(request, rank, *batch, prepareMs);

    client_progress(rank, id, "recolección del tablero final");
    root_stage(rank, id, "recoleccion");
    const auto collectStart = Clock::now();
    const auto board = collect_benchmark_board(state, part, weights, comm, diag, window);
    if (!board) {
        reject(rank, id, "No se pudo reservar la recolección MPI.");
        return {};
    }
    const double collectMs = BenchmarkDiagnostics::milliseconds(Clock::now() - collectStart);
    const RankSplit local{static_cast<double>(part.rowCount), batch->computeMs, batch->haloMs,
                          batch->elapsedMs, prepareMs, collectMs};
    std::vector<double> all(rank == 0 ? local.size() * size : 0);
    MPI_Gather(local.data(), local.size(), MPI_DOUBLE, all.data(), local.size(), MPI_DOUBLE, 0, comm);
    client_progress(rank, id, "completado (cómputo " + std::to_string(static_cast<long long>(batch->computeMs)) +
                    " ms, halo " + std::to_string(static_cast<long long>(batch->haloMs)) + " ms)");
    if (rank != 0) return {};
    report_ranks(all, size, request);
    if (!write_snapshot(*board, snapshotPath, diag)) {
        reject(rank, id, "No se pudo guardar el tablero final MPI.");
        return {};
    }
    std::cout << std::setprecision(17) << "BENCHED\t" << id << '\t' << state.generation << '\t'
              << size << '\t' << state.width << '\t' << part.globalHeight << '\t'
              << elapsedMs << '\t' << prepareMs << '\t' << collectMs << std::endl;
    return sustained_rates(all, size, static_cast<double>(state.width) * static_cast<double>(generations));
}
}
