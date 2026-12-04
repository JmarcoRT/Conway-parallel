#include "window_capture.hpp"
#include "core/engines/mpi.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <span>
#include <string>

namespace conway::cluster {
namespace {
constexpr auto windowCells = mpi::windowRows * mpi::windowColumns;
constexpr auto packetSize = 2 * windowCells + 2 * mpi::windowColumns + 11;
}

void capture(core::GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
             const mpi::WindowRequest& request, std::size_t& population, std::uint64_t id) {
    const auto rows = std::min(mpi::windowRows, part.globalHeight - request.row);
    const auto columns = std::min(mpi::windowColumns, state.width - request.column);
    const auto first = std::max(request.row, part.firstRow);
    const auto end = std::min(request.row + rows, part.endRow());
    using Packet = std::array<std::uint8_t, packetSize>;
    Packet local{}, global{};

    const auto copy_rows = [&](std::size_t base) {
        for (auto row = first; row < end; ++row) {
            const auto from = (row - part.firstRow + 1) * state.stride + request.column + 1;
            const auto to = base + (row - request.row) * columns;
            std::copy_n(state.current.data() + from, columns, local.data() + to);
        }
    };
    copy_rows(0);

    core::CellProbe cell{};
    core::MpiWindowProbe observer{request.column, {}, nullptr};
    if (part.rank == request.rank && first < end) {
        cell.row = end - part.firstRow;
        cell.column = request.column + columns / 2 + 1;
        observer.cell = &cell;
        if (end == part.endRow())
            observer.received[0] = std::span(local).subspan(2 * windowCells, columns);
        if (first == part.firstRow)
            observer.received[1] = std::span(local).subspan(2 * windowCells + mpi::windowColumns, columns);
    }
    const auto before = population;
    population = core::step_mpi(state, part, comm, nullptr, observer.cell ? &observer : nullptr);
    copy_rows(windowCells);
    if (cell.captured) {
        auto data = local.end() - 11;
        *data++ = cell.evaluation.before;
        data = std::copy(cell.evaluation.neighbors.begin(), cell.evaluation.neighbors.end(), data);
        *data++ = cell.evaluation.neighborCount;
        *data = cell.evaluation.after;
    }
    // Each cell and metadata slot has exactly one owner; zero is the neutral
    // value for ranks without rows in the requested window.
    MPI_Reduce(local.data(), global.data(), global.size(), MPI_UINT8_T, MPI_MAX, 0, comm);
    if (part.rank != 0) return;

    mpi::WindowTrace trace{};
    trace.selection = request;
    trace.width = state.width;
    trace.height = part.globalHeight;
    trace.rows = rows;
    trace.columns = columns;
    trace.aliveBefore = before;
    trace.aliveAfter = population;
    const auto digits = [&](std::size_t start, std::size_t length) {
        std::string result(length, '0');
        for (std::size_t i = 0; i < length; ++i) result[i] += global[start + i];
        return result;
    };
    trace.before = digits(0, rows * columns);
    trace.after = digits(windowCells, rows * columns);

    const auto selected = mpi::partition_rows(part.globalHeight, part.size, request.rank);
    const auto lo = std::max(request.row, selected.firstRow);
    const auto hi = std::min(request.row + rows, selected.endRow());
    if (lo < hi) {
        if (hi == selected.endRow()) trace.halos[0] = digits(2 * windowCells, columns);
        if (lo == selected.firstRow) trace.halos[1] = digits(2 * windowCells + mpi::windowColumns, columns);
        core::CellEvaluation evaluation;
        auto data = global.end() - 11;
        evaluation.before = *data++;
        std::copy_n(data, 8, evaluation.neighbors.begin());
        evaluation.neighborCount = data[8];
        evaluation.after = data[9];
        trace.probe = evaluation;
    }
    std::cout << "TRACE\t" << id << '\t' << mpi::encodeWindowTrace(trace) << std::endl;
}

}
