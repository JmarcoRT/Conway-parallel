#include "transfer.hpp"
#include "settings.hpp"
#include "mpi/bit_pack.hpp"
#include "mpi/local_state.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <span>
#include <stdexcept>

namespace conway::cluster {
namespace {

constexpr int distributionDataTag = 20, distributionAckTag = 21;

bool all_ready(bool valid, MPI_Comm comm) {
    int local = valid, global = 0;
    MPI_Allreduce(&local, &global, 1, MPI_INT, MPI_MIN, comm);
    return global != 0;
}

void trace_distribution(const char* phase, const mpi::RowPartition& part, std::size_t width,
                        std::size_t sendSize, std::size_t receiveSize, MPI_Comm comm) {
    if (!std::getenv("CONWAY_CLUSTER_TRACE_TRANSFER")) return;
    int inter = 0, typeSize = 0;
    MPI_Comm_test_inter(comm, &inter);
    MPI_Type_size(MPI_UINT8_T, &typeSize);
    std::clog << "[reparto " << phase << "] rank=" << part.rank << " P=" << part.size
              << " comm=" << (inter ? "inter" : "intra") << " root=0"
              << " MPI_UINT8_T=" << typeSize << "B ancho=" << width << " alto=" << part.globalHeight
              << " filas=" << part.rowCount << " offset=" << part.firstRow * width
              << " origen=" << sendSize << "B destino=" << receiveSize << "B bloque="
              << distributionBlockBytes << "B";
    if (part.rank == 0) {
        for (int peer = 0; peer < part.size; ++peer) {
            const auto slice = mpi::partition_rows(part.globalHeight, part.size, peer);
            std::clog << " R" << peer << '=' << slice.firstRow * width << '+' << slice.rowCount * width;
        }
    }
    std::clog << std::endl;
}

// All messages stay at most 4 KiB. Only the last block of each window
// waits for the receiver to acknowledge consuming the whole window.
bool needs_ack(std::size_t offset, std::size_t remaining, std::size_t window) {
    return (offset / distributionBlockBytes + 1) % window == 0 || remaining <= distributionBlockBytes;
}
void send_blocks(std::span<const std::uint8_t> bytes, int peer, MPI_Comm comm, std::size_t window) {
    for (std::size_t offset = 0; offset < bytes.size(); offset += distributionBlockBytes) {
        const auto count = static_cast<int>(std::min(distributionBlockBytes, bytes.size() - offset));
        if (needs_ack(offset, bytes.size() - offset, window)) {
            MPI_Sendrecv(bytes.data() + offset, count, MPI_UINT8_T, peer, distributionDataTag,
                         nullptr, 0, MPI_UINT8_T, peer, distributionAckTag, comm, MPI_STATUS_IGNORE);
        } else {
            MPI_Send(bytes.data() + offset, count, MPI_UINT8_T, peer, distributionDataTag, comm);
        }
    }
}

void receive_blocks(std::span<std::uint8_t> bytes, int peer, MPI_Comm comm, std::size_t window) {
    for (std::size_t offset = 0; offset < bytes.size(); offset += distributionBlockBytes) {
        const auto count = static_cast<int>(std::min(distributionBlockBytes, bytes.size() - offset));
        MPI_Status status;
        MPI_Recv(bytes.data() + offset, count, MPI_UINT8_T, peer, distributionDataTag, comm, &status);
        int received = 0;
        MPI_Get_count(&status, MPI_UINT8_T, &received);
        if (received != count) throw std::runtime_error("Bloque de filas MPI incompleto.");
        if (needs_ack(offset, bytes.size() - offset, window))
            MPI_Send(nullptr, 0, MPI_UINT8_T, peer, distributionAckTag, comm);
    }
}

void transfer_rows(const InputData& input, std::vector<std::uint8_t>& rows,
                   const mpi::RowPartition& part, std::size_t width, MPI_Comm comm, std::size_t window,
                   const BenchmarkDiagnostics* diag) {
    using Clock = BenchmarkDiagnostics::Clock;
    trace_distribution("inicio", part, width, input.cells.size(), rows.size(), comm);
    if (part.rank == 0) {
        std::copy_n(input.cells.data(), rows.size(), rows.data());
        for (int peer = 1; peer < part.size; ++peer) {
            const auto slice = mpi::partition_rows(part.globalHeight, part.size, peer);
            const auto start = diag ? Clock::now() : Clock::time_point{};
            // Cells are 0/1: 8 per byte cuts the network transfer by 8.
            const auto packed = mpi::pack_bits(
                std::span(input.cells).subspan(slice.firstRow * width, slice.rowCount * width));
            send_blocks(packed, peer, comm, window);
            if (diag) diag->peer_transferred("transfer_g0", peer, packed.size(), window, start);
        }
    } else {
        std::vector<std::uint8_t> packed(mpi::packed_size(rows.size()));
        receive_blocks(packed, 0, comm, window);
        mpi::unpack_bits(packed, rows);
    }
    trace_distribution("fin", part, width, input.cells.size(), rows.size(), comm);
}

}

bool distribute(const InputData& input, MPI_Comm comm, int rank, int size,
                mpi::RowPartition& partition, core::GameState& state, std::size_t* population,
                const BenchmarkDiagnostics* diag, std::size_t window) {
    std::array<std::uint64_t, 2> shape{input.width, input.height};
    MPI_Bcast(shape.data(), shape.size(), MPI_UINT64_T, 0, comm);
    const auto [width, height] = shape;
    auto part = mpi::partition_rows(height, size, rank);
    const auto rowBytes = part.rowCount * width;
    std::vector<std::uint8_t> rows;
    bool ready = true;
    const auto reserveStart = diag ? diag->begin("reserve_g0_rows", rowBytes) : BenchmarkDiagnostics::Clock::time_point{};
    try {
        rows.resize(rowBytes);
        if (diag) diag->end("reserve_g0_rows", reserveStart);
    } catch (const std::exception& error) {
        ready = false;
        if (diag) diag->end("reserve_g0_rows", reserveStart, error.what());
    }
    if (!all_ready(ready, comm)) return false;
    const auto peerBytes = rank == 0 ? input.cells.size() - rowBytes : rowBytes;
    const auto transferStart = diag ? diag->begin("transfer_g0", peerBytes) : BenchmarkDiagnostics::Clock::time_point{};
    transfer_rows(input, rows, part, width, comm, window, diag);
    if (diag) diag->end("transfer_g0", transferStart);

    core::GameState replacement{};
    const auto stateStart = diag ? diag->begin("build_g0_state", 2 * (width + 2) * (part.rowCount + 2))
                                 : BenchmarkDiagnostics::Clock::time_point{};
    try {
        replacement = mpi::make_local_state_from_rows(width, part, rows);
        if (diag) diag->end("build_g0_state", stateStart);
    } catch (const std::exception& error) {
        ready = false;
        if (diag) diag->end("build_g0_state", stateStart, error.what());
    }
    if (!all_ready(ready, comm)) return false;

    if (population) {
        const std::uint64_t local = replacement.aliveCount;
        std::uint64_t total = 0;
        MPI_Allreduce(&local, &total, 1, MPI_UINT64_T, MPI_SUM, comm);
        *population = total;
    }
    state = std::move(replacement);
    partition = part;
    return true;
}

std::optional<std::vector<std::uint8_t>> collect_benchmark_board(
        const core::GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
        const BenchmarkDiagnostics* diag, std::size_t window) {
    using Clock = BenchmarkDiagnostics::Clock;
    std::vector<std::uint8_t> rows, board;
    bool ready = true;
    const auto localBytes = part.rowCount * state.width;
    const auto boardBytes = part.globalHeight * state.width;
    const auto packStart = diag ? diag->begin("pack_final", localBytes + (part.rank == 0 ? boardBytes : 0)) : Clock::time_point{};
    try {
        rows = mpi::pack_local_rows(state);
        if (part.rank == 0) board.resize(boardBytes);
        if (diag) diag->end("pack_final", packStart);
    } catch (const std::exception& error) {
        ready = false;
        if (diag) diag->end("pack_final", packStart, error.what());
    }
    if (!all_ready(ready, comm)) return std::nullopt;
    const auto gatherStart = diag ? diag->begin("transfer_final", part.rank == 0 ? boardBytes - localBytes : localBytes)
                                  : Clock::time_point{};
    if (part.rank == 0) {
        std::copy(rows.begin(), rows.end(), board.begin());
        std::vector<std::uint8_t> packed;
        for (int peer = 1; peer < part.size; ++peer) {
            const auto slice = mpi::partition_rows(part.globalHeight, part.size, peer);
            const auto bytes = std::span(board).subspan(slice.firstRow * state.width, slice.rowCount * state.width);
            const auto start = diag ? Clock::now() : Clock::time_point{};
            packed.assign(mpi::packed_size(bytes.size()), 0);
            receive_blocks(packed, peer, comm, window);
            mpi::unpack_bits(packed, bytes);
            if (diag) diag->peer_transferred("transfer_final", peer, packed.size(), window, start);
        }
    } else {
        send_blocks(mpi::pack_bits(rows), 0, comm, window);
    }
    if (diag) diag->end("transfer_final", gatherStart);
    MPI_Barrier(comm);
    return board;
}

}
