#include "giant.hpp"
#include "benchmark_report.hpp"
#include "input/row_generator.hpp"
#include "mpi/row_checksum.hpp"

#include <cstddef>
#include <iomanip>
#include <iostream>
#include <new>
#include <omp.h>
#include <string>
#include <vector>

namespace conway::cluster {
namespace {

using Clock = BenchmarkDiagnostics::Clock;

// One row of bytes per thread to generate and checksum the packed slice.
class RowBuffers {
public:
    explicit RowBuffers(std::size_t width)
        : width_(width), cells_(width * static_cast<std::size_t>(omp_get_max_threads())) {}
    std::span<std::uint8_t> mine() {
        return {cells_.data() + width_ * static_cast<std::size_t>(omp_get_thread_num()), width_};
    }
private:
    std::size_t width_;
    std::vector<std::uint8_t> cells_;
};

// False when this node cannot allocate its slice.
bool generate_slice(const GiantBoard& board, const mpi::RowPartition& part, core::BitState& state) {
    std::optional<RowBuffers> buffers;
    try {
        state = core::make_bit_state(board.width, part.rowCount);
        buffers.emplace(board.width);
    } catch (const std::bad_alloc&) {
        return false;
    }
    const auto rows = static_cast<std::ptrdiff_t>(state.height);
#pragma omp parallel for schedule(static)
    for (std::ptrdiff_t i = 0; i < rows; ++i) {
        const auto cells = buffers->mine();
        input::generate_row(board.seed, part.firstRow + i, board.density, cells);
        core::pack_row(cells, state.row(i + 1));
    }
    state.aliveCount = core::count_alive(state);
    return true;
}

std::uint64_t slice_checksum(const core::BitState& state, const mpi::RowPartition& part) {
    RowBuffers buffers(state.width);
    std::uint64_t sum = 0;
    const auto rows = static_cast<std::ptrdiff_t>(state.height);
#pragma omp parallel for schedule(static) reduction(+ : sum)
    for (std::ptrdiff_t i = 0; i < rows; ++i) {
        const auto cells = buffers.mine();
        core::unpack_row(state.row(i + 1), cells);
        sum += mpi::row_checksum(part.firstRow + i, cells);
    }
    return sum;
}

std::uint64_t total(std::uint64_t local, MPI_Comm comm) {
    std::uint64_t sum = 0;
    MPI_Allreduce(&local, &sum, 1, MPI_UINT64_T, MPI_SUM, comm);
    return sum;
}

}

std::vector<std::uint64_t> giant_benchmark(const GiantBoard& board, std::span<const std::uint64_t> weights,
        MPI_Comm comm, const BenchmarkRequest& request) {
    int rank = 0;
    MPI_Comm_rank(comm, &rank);
    const auto part = mpi::partition_rows_weighted(board.height, weights)[rank];
    root_stage(rank, request.id, "reparto");
    client_progress(rank, request.id, "generación de " + std::to_string(part.rowCount) + " filas propias");
    const auto prepareStart = Clock::now();
    core::BitState state{};
    int ready = generate_slice(board, part, state), allReady = 0;
    MPI_Allreduce(&ready, &allReady, 1, MPI_INT, MPI_MIN, comm);
    if (!allReady) {
        reject(rank, request.id, "Un nodo no tiene memoria para sus filas.");
        return {};
    }
    const auto initialAlive = total(state.aliveCount, comm);
    const double prepareMs = BenchmarkDiagnostics::milliseconds(Clock::now() - prepareStart);

    client_progress(rank, request.id, "simulación de " + std::to_string(request.generations) +
                    " generaciones sobre " + std::to_string(part.rowCount) + "x" +
                    std::to_string(state.width) + " celdas");
    root_stage(rank, request.id, "simulacion");
    const auto batch = simulate(state, part, comm, request);
    if (!batch) {
        reject(rank, request.id, "Estado o partición incompatible, o memoria insuficiente.");
        return {};
    }
    const double elapsedMs = core::maximum_rank_milliseconds(batch->elapsedMs, comm);

    root_stage(rank, request.id, "recoleccion");
    const auto collectStart = Clock::now();
    const auto checksum = total(slice_checksum(state, part), comm);
    const double collectMs = BenchmarkDiagnostics::milliseconds(Clock::now() - collectStart);
    const RankSplit local{static_cast<double>(part.rowCount), batch->computeMs, batch->haloMs,
                          batch->elapsedMs, prepareMs, collectMs};
    const auto rates = report_ranks(local, comm, request, state.width);
    client_progress(rank, request.id, "completado (cómputo " +
                    std::to_string(static_cast<long long>(batch->computeMs)) + " ms, halo " +
                    std::to_string(static_cast<long long>(batch->haloMs)) + " ms)");
    if (rank == 0)
        std::cout << std::setprecision(17) << "GIANTED\t" << request.id << '\t' << state.generation << '\t'
                  << part.size << '\t' << state.width << '\t' << part.globalHeight << '\t'
                  << elapsedMs << '\t' << prepareMs << '\t' << collectMs << '\t'
                  << initialAlive << '\t' << batch->population << '\t' << checksum << std::endl;
    return rates;
}

}
