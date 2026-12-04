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
constexpr std::size_t probeBytes = 11;
constexpr auto packetSize = 2 * windowCells + 2 * mpi::windowColumns + probeBytes;
using Packet = std::array<std::uint8_t, packetSize>;

struct Window {
    std::size_t rows, columns;
    std::size_t first, end;
};

Window own_window(const core::GameState& state, const mpi::RowPartition& part,
                  const mpi::WindowRequest& request) {
    const auto rows = std::min(mpi::windowRows, part.globalHeight - request.row);
    return {rows, std::min(mpi::windowColumns, state.width - request.column),
            std::max(request.row, part.firstRow), std::min(request.row + rows, part.endRow())};
}

void copy_rows(const core::GameState& state, const mpi::RowPartition& part,
               const mpi::WindowRequest& request, const Window& window, Packet& packet, std::size_t base) {
    for (auto row = window.first; row < window.end; ++row) {
        const auto from = (row - part.firstRow + 1) * state.stride + request.column + 1;
        const auto to = base + (row - request.row) * window.columns;
        std::copy_n(state.current.data() + from, window.columns, packet.data() + to);
    }
}

void write_probe(const core::CellProbe& cell, Packet& packet) {
    auto data = packet.end() - probeBytes;
    *data++ = cell.evaluation.before;
    data = std::copy(cell.evaluation.neighbors.begin(), cell.evaluation.neighbors.end(), data);
    *data++ = cell.evaluation.neighborCount;
    *data = cell.evaluation.after;
}

core::CellEvaluation read_probe(const Packet& packet) {
    core::CellEvaluation evaluation;
    auto data = packet.end() - probeBytes;
    evaluation.before = *data++;
    std::copy_n(data, 8, evaluation.neighbors.begin());
    evaluation.neighborCount = data[8];
    evaluation.after = data[9];
    return evaluation;
}

mpi::WindowTrace assemble(const Packet& packet, const mpi::RowPartition& part,
                          const mpi::WindowRequest& request, const Window& window, std::size_t width) {
    mpi::WindowTrace trace{};
    trace.selection = request;
    trace.width = width;
    trace.height = part.globalHeight;
    trace.rows = window.rows;
    trace.columns = window.columns;
    const auto digits = [&](std::size_t start, std::size_t length) {
        std::string result(length, '0');
        for (std::size_t i = 0; i < length; ++i) result[i] += packet[start + i];
        return result;
    };
    trace.before = digits(0, window.rows * window.columns);
    trace.after = digits(windowCells, window.rows * window.columns);

    const auto selected = mpi::partition_rows(part.globalHeight, part.size, request.rank);
    const auto low = std::max(request.row, selected.firstRow);
    const auto high = std::min(request.row + window.rows, selected.endRow());
    if (low < high) {
        if (high == selected.endRow()) trace.halos[0] = digits(2 * windowCells, window.columns);
        if (low == selected.firstRow) trace.halos[1] = digits(2 * windowCells + mpi::windowColumns, window.columns);
        trace.probe = read_probe(packet);
    }
    return trace;
}

}

void capture(core::GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
             const mpi::WindowRequest& request, std::size_t& population, std::uint64_t id) {
    const auto window = own_window(state, part, request);
    Packet local{}, global{};
    copy_rows(state, part, request, window, local, 0);

    core::CellProbe cell{};
    core::MpiWindowProbe observer{request.column, {}, nullptr};
    if (part.rank == request.rank && window.first < window.end) {
        cell.row = window.end - part.firstRow;
        cell.column = request.column + window.columns / 2 + 1;
        observer.cell = &cell;
        if (window.end == part.endRow())
            observer.received[0] = std::span(local).subspan(2 * windowCells, window.columns);
        if (window.first == part.firstRow)
            observer.received[1] = std::span(local).subspan(2 * windowCells + mpi::windowColumns, window.columns);
    }
    const auto before = population;
    population = core::step_mpi(state, part, comm, nullptr, observer.cell ? &observer : nullptr);
    copy_rows(state, part, request, window, local, windowCells);
    if (cell.captured) write_probe(cell, local);
    // Every byte of the packet has a single owner; the rest contribute zero.
    MPI_Reduce(local.data(), global.data(), global.size(), MPI_UINT8_T, MPI_MAX, 0, comm);
    if (part.rank != 0) return;

    auto trace = assemble(global, part, request, window, state.width);
    trace.aliveBefore = before;
    trace.aliveAfter = population;
    std::cout << "TRACE\t" << id << '\t' << mpi::encodeWindowTrace(trace) << std::endl;
}

}
