#include "self_check.hpp"
#include "core/engines/mpi.hpp"
#include "core/engines/sequential.hpp"
#include "input/input.hpp"
#include "mpi/counts.hpp"
#include "mpi/local_state.hpp"
#include "mpi/partition.hpp"

#include <cstdio>
#include <fstream>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <vector>

namespace conway::cluster {
namespace {

InputData broadcast_pattern(const Options& o, MPI_Comm comm, int rank) {
    InputData input{0, 0, {}};
    if (rank == 0) input = loadInput(o.pattern);

    int width = 0;
    int height = 0;
    if (rank == 0) {
        width = static_cast<int>(input.width);
        height = static_cast<int>(input.height);
    }
    MPI_Bcast(&width, 1, MPI_INT, 0, comm);
    MPI_Bcast(&height, 1, MPI_INT, 0, comm);

    if (width <= 0 || height <= 0) {
        throw std::invalid_argument("tablero vacio");
    }
    conway::mpi::checked_cell_count(static_cast<std::size_t>(width),
                                   static_cast<std::size_t>(height));

    if (rank != 0) {
        input.width = static_cast<std::size_t>(width);
        input.height = static_cast<std::size_t>(height);
        input.cells.assign(static_cast<std::size_t>(width) * height, 0);
    }
    return input;
}

void write_metrics(const std::string& path, int height, const std::vector<double>& rank_seconds,
                   const std::vector<unsigned long long>& rank_alive) {
    const int size = static_cast<int>(rank_seconds.size());
    std::ofstream metrics(path);
    metrics << "rank,first_row,rows,alive,seconds\n";
    for (int r = 0; r < size; ++r) {
        const auto p = mpi::partition_rows(
            static_cast<std::size_t>(height), size, r);
        metrics << r << ',' << p.firstRow << ',' << p.rowCount << ','
                << rank_alive[static_cast<size_t>(r)] << ','
                << std::fixed << std::setprecision(6)
                << rank_seconds[static_cast<size_t>(r)] << '\n';
    }
}

void write_board(const std::string& path, int height, int width, const std::vector<std::uint8_t>& board) {
    std::ofstream board_out(path);
    board_out << height << ' ' << width << '\n';
    for (int r = 0; r < height; ++r) {
        for (int c = 0; c < width; ++c) {
            board_out << (board[static_cast<size_t>(r) * width + c] ? '1' : '0');
        }
        board_out << '\n';
    }
}

}

int check_conway(const Options& o, MPI_Comm comm) {
    int rank = 0;
    int size = 0;
    MPI_Comm_rank(comm, &rank);
    MPI_Comm_size(comm, &size);

    InputData input = broadcast_pattern(o, comm, rank);
    const int width = static_cast<int>(input.width);
    const int height = static_cast<int>(input.height);

    const auto part = mpi::partition_rows(
        static_cast<std::size_t>(height), size, rank);
    std::vector<int> counts(size), offsets(size);
    for (int r = 0; r < size; ++r) {
        const auto p = mpi::partition_rows(
            static_cast<std::size_t>(height), size, r);
        counts[r] = static_cast<int>(p.rowCount * width);
        offsets[r] = static_cast<int>(p.firstRow * width);
    }

    std::vector<std::uint8_t> received(part.rowCount * width);
    MPI_Scatterv(rank == 0 ? input.cells.data() : nullptr,
                 counts.data(), offsets.data(), MPI_UINT8_T,
                 received.data(), static_cast<int>(received.size()),
                 MPI_UINT8_T, 0, comm);
    auto local = mpi::make_local_state_from_rows(
        static_cast<std::size_t>(width), part, received);

    core::GameState reference{};
    if (rank == 0) {
        reference = mpi::make_local_state(
            input, mpi::partition_rows(input.height, 1, 0));
    }

    std::vector<std::uint8_t> board(input.cells.size());
    std::size_t alive = rank == 0 ? reference.aliveCount : 0;
    bool ok = true;
    const double start_time = MPI_Wtime();

    for (int generation = 0; generation <= o.steps; ++generation) {
        if (generation > 0) {
            alive = core::step_mpi(local, part, comm);
            if (rank == 0) core::step_sequential(reference);
        }

        const auto rows = mpi::pack_local_rows(local);
        MPI_Gatherv(rows.data(), static_cast<int>(rows.size()), MPI_UINT8_T,
                    board.data(), counts.data(), offsets.data(), MPI_UINT8_T,
                    0, comm);

        int local_ok = local.generation == static_cast<std::size_t>(generation);
        if (rank == 0) {
            local_ok = local_ok &&
                board == mpi::pack_local_rows(reference) &&
                reference.generation == static_cast<std::size_t>(generation) &&
                alive == reference.aliveCount;
            if (!local_ok) {
                std::fprintf(stderr, "FAIL generacion %d\n", generation);
            }
        }
        int all_ok = 0;
        MPI_Allreduce(&local_ok, &all_ok, 1, MPI_INT, MPI_MIN, comm);
        if (!all_ok) {
            ok = false;
            break;
        }
    }

    const double elapsed = MPI_Wtime() - start_time;
    const unsigned long long local_alive =
        static_cast<unsigned long long>(local.aliveCount);
    std::vector<double> rank_seconds(static_cast<size_t>(size), 0.0);
    std::vector<unsigned long long> rank_alive(static_cast<size_t>(size), 0);
    MPI_Gather(&elapsed, 1, MPI_DOUBLE, rank_seconds.data(), 1, MPI_DOUBLE,
               0, comm);
    MPI_Gather(&local_alive, 1, MPI_UNSIGNED_LONG_LONG, rank_alive.data(), 1,
               MPI_UNSIGNED_LONG_LONG, 0, comm);

    if (rank == 0) {
        if (!o.metrics_path.empty()) write_metrics(o.metrics_path, height, rank_seconds, rank_alive);
        if (!o.board_path.empty()) write_board(o.board_path, height, width, board);
        std::printf("%s conway-cluster pattern=%s P=%d steps=%d global_alive=%zu\n",
                    ok ? "PASS" : "FAIL", o.pattern.c_str(), size, o.steps,
                    alive);
        std::fflush(stdout);
    }
    return ok ? 0 : 1;
}

}
