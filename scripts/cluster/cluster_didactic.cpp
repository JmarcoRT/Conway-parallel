#include "cluster_didactic.hpp"

#include "core/engines/mpi.hpp"
#include "mpi/counts.hpp"
#include "mpi/local_state.hpp"
#include "mpi/window_trace.hpp"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <span>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace conway;
constexpr auto windowCells = mpi::windowRows * mpi::windowColumns;
constexpr auto packetSize = 2 * windowCells + 2 * mpi::windowColumns + 11;
constexpr std::size_t distributionBlockBytes = 4096;
constexpr std::size_t benchmarkWindowBlocks = 8, maxWindowBlocks = 32;
constexpr int distributionDataTag = 20, distributionAckTag = 21;
enum Operation : std::uint64_t { Close, Load, Reset, Step, Benchmark };

std::size_t transfer_window() {
    const auto* value = std::getenv("CONWAY_CLUSTER_BENCH_WINDOW");
    if (!value) return benchmarkWindowBlocks;
    const std::string_view text(value);
    std::size_t window = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), window);
    if (error != std::errc{} || end != text.data() + text.size() || window == 0 || window > maxWindowBlocks)
        throw std::invalid_argument("CONWAY_CLUSTER_BENCH_WINDOW debe estar entre 1 y 32.");
    return window;
}

struct BenchmarkDiagnostics {
    using Clock = std::chrono::steady_clock;

    std::uint64_t id;
    int rank;

    static bool enabled() {
        const auto* value = std::getenv("CONWAY_CLUSTER_BENCH_DIAG");
        return value && std::string_view(value) == "1";
    }

    Clock::time_point begin(const char* stage, std::uintmax_t bytes) const {
        std::clog << "[bench id=" << id << " rank=" << rank << " stage=" << stage
                  << " begin] bytes=" << bytes << std::endl;
        return Clock::now();
    }

    void end(const char* stage, Clock::time_point start, const char* error = nullptr) const {
        const double elapsedMs = milliseconds(Clock::now() - start);
        std::clog << "[bench id=" << id << " rank=" << rank << " stage=" << stage
                  << (error ? " error] ms=" : " end] ms=") << elapsedMs;
        if (error) std::clog << " error=" << error;
        std::clog << std::endl;
    }

    static double milliseconds(Clock::duration duration) {
        return std::chrono::duration<double, std::milli>(duration).count();
    }
};

InputData read_input(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    InputData result{};
    if (!(input >> result.height >> result.width) || input.get() != '\n')
        throw std::runtime_error("No se pudo leer la entrada de la sesión.");
    const auto cells = mpi::checked_cell_count(result.width, result.height);
    if (cells > mpi::windowInputCells) throw std::runtime_error("La entrada supera el límite MPI.");
    result.cells.resize(cells);
    if (!input.read(reinterpret_cast<char*>(result.cells.data()), cells) || input.peek() != EOF ||
        std::any_of(result.cells.begin(), result.cells.end(), [](auto cell) { return cell > 1; }))
        throw std::runtime_error("Entrada incompleta o no binaria.");
    return result;
}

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
                   const mpi::RowPartition& part, std::size_t width, MPI_Comm comm, std::size_t window) {
    trace_distribution("inicio", part, width, input.cells.size(), rows.size(), comm);
    if (part.rank == 0) {
        std::copy_n(input.cells.data(), rows.size(), rows.data());
        for (int peer = 1; peer < part.size; ++peer) {
            const auto slice = mpi::partition_rows(part.globalHeight, part.size, peer);
            send_blocks(std::span(input.cells).subspan(slice.firstRow * width, slice.rowCount * width), peer, comm, window);
        }
    } else {
        receive_blocks(rows, 0, comm, window);
    }
    trace_distribution("fin", part, width, input.cells.size(), rows.size(), comm);
}

bool distribute(const InputData& input, MPI_Comm comm, int rank, int size,
                mpi::RowPartition& partition, core::GameState& state, std::size_t* population,
                const BenchmarkDiagnostics* diag = nullptr, std::size_t window = 1) {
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
    transfer_rows(input, rows, part, width, comm, window);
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
        for (int peer = 1; peer < part.size; ++peer) {
            const auto slice = mpi::partition_rows(part.globalHeight, part.size, peer);
            receive_blocks(std::span(board).subspan(slice.firstRow * state.width, slice.rowCount * state.width), peer, comm, window);
        }
    } else {
        send_blocks(rows, 0, comm, window);
    }
    if (diag) diag->end("transfer_final", gatherStart);
    MPI_Barrier(comm);
    return board;
}

void benchmark(const InputData& input, int rank, int size, MPI_Comm comm,
               std::uint64_t id, std::uint64_t generations, const std::filesystem::path& snapshotPath,
               const BenchmarkDiagnostics* diag, std::size_t window) {
    using Clock = BenchmarkDiagnostics::Clock;
    mpi::RowPartition part{};
    core::GameState state{};
    if (diag) std::clog << "[bench id=" << id << " rank=" << rank
                        << " transfer] window_blocks=" << window << " block_bytes=" << distributionBlockBytes << std::endl;
    const auto prepareStart = Clock::now();
    if (!distribute(input, comm, rank, size, part, state, nullptr, diag, window)) {
        if (rank == 0) std::cout << "REJECT\t" << id << "\tNo se pudo preparar G0 para Benchmark." << std::endl;
        return;
    }
    const double prepareMs = BenchmarkDiagnostics::milliseconds(Clock::now() - prepareStart);
    if (diag) std::clog << "[bench id=" << id << " rank=" << rank << " simulation begin] generations="
                        << generations << " rows=" << part.rowCount << " width=" << state.width << std::endl;
    const auto batch = core::run_mpi_benchmark_batch(state, part, comm, generations, diag != nullptr);
    if (!batch) {
        if (rank == 0) std::cout << "REJECT\t" << id << "\tEstado o partición incompatible para Benchmark." << std::endl;
        return;
    }
    const double elapsedMs = core::maximum_rank_milliseconds(batch->elapsedMs, comm);
    if (diag) {
        std::clog << "[bench id=" << id << " rank=" << rank << " simulation end]"
                  << " prepare_ms=" << prepareMs << " total_ms=" << batch->elapsedMs
                  << " steady_total_ms=" << batch->elapsedMs
                  << " compute_ms=" << batch->computeMs << " halo_ms=" << batch->haloMs
                  << " validate_ms=0 batch_validation_ms=" << batch->validationMs
                  << " population_ms=" << batch->populationMs << " final_barrier_ms=0"
                  << " final_alive=" << batch->population << std::endl;
    }

    const auto collectStart = Clock::now();
    const auto board = collect_benchmark_board(state, part, comm, diag, window);
    if (!board) {
        if (rank == 0) std::cout << "REJECT\t" << id << "\tNo se pudo reservar la recolección MPI." << std::endl;
        return;
    }
    const double collectMs = BenchmarkDiagnostics::milliseconds(Clock::now() - collectStart);
    if (rank == 0) {
        const auto snapshotStart = diag ? diag->begin("write_snapshot", board->size()) : Clock::time_point{};
        std::ofstream snapshot(snapshotPath, std::ios::binary | std::ios::trunc);
        snapshot.write(reinterpret_cast<const char*>(board->data()), board->size());
        snapshot.close();
        if (diag) diag->end("write_snapshot", snapshotStart, snapshot ? nullptr : "No se pudo guardar el tablero final MPI.");
        if (!snapshot) {
            std::cout << "REJECT\t" << id << "\tNo se pudo guardar el tablero final MPI." << std::endl;
            return;
        }
        std::cout << std::setprecision(17) << "BENCHED\t" << id << '\t' << state.generation << '\t'
                  << size << '\t' << state.width << '\t' << part.globalHeight << '\t'
                  << elapsedMs << '\t' << prepareMs << '\t' << collectMs << std::endl;
    }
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

void run_cluster_didactic(MPI_Comm comm, const std::filesystem::path& input_path) {
    int rank, size;
    MPI_Comm_rank(comm, &rank);
    MPI_Comm_size(comm, &size);
    InputData initial{}, benchmarkInput{};
    const auto snapshotPath = input_path.string() + ".result";
    conway::mpi::RowPartition part{};
    conway::core::GameState state{};
    std::size_t population = 0;
    const bool diagnoseBenchmark = BenchmarkDiagnostics::enabled();
    for (;;) {
        std::array<std::uint64_t, 6> command{};
        InputData candidate{};
        if (rank == 0) {
            std::string line, operation;
            if (std::getline(std::cin, line) && line != "CLOSE") {
                try {
                    std::istringstream input(line);
                    if (!(input >> operation >> command[1])) throw std::runtime_error("Orden inválida.");
                    if (operation == "LOAD") {
                        candidate = read_input(input_path);
                        command[0] = Load;
                    } else if (operation == "BENCH" && (input >> command[2] >> command[3]) &&
                               command[2] > 0 && command[2] <= 100000 && command[3] <= 1) {
                        command[4] = transfer_window();
                        if (command[3]) {
                            const BenchmarkDiagnostics diag{command[1], rank};
                            std::error_code ec;
                            const auto bytes = diagnoseBenchmark ? std::filesystem::file_size(input_path, ec) : 0;
                            const auto start = diagnoseBenchmark ? diag.begin("read_g0", ec ? 0 : bytes)
                                                                 : BenchmarkDiagnostics::Clock::time_point{};
                            try {
                                benchmarkInput = read_input(input_path);
                            } catch (const std::exception& error) {
                                if (diagnoseBenchmark) diag.end("read_g0", start, error.what());
                                throw;
                            }
                            if (diagnoseBenchmark) diag.end("read_g0", start);
                        }
                        if (benchmarkInput.cells.empty()) throw std::runtime_error("Falta la entrada inicial de Benchmark.");
                        command[0] = Benchmark;
                    } else if (operation == "RESET" && state.width) {
                        command[0] = Reset;
                    } else if (operation == "STEP" && state.width &&
                               (input >> command[2] >> command[3] >> command[4] >> command[5]) &&
                               command[2] == state.generation &&
                               command[2] < std::numeric_limits<std::size_t>::max() &&
                               command[3] < static_cast<std::uint64_t>(size) &&
                               command[4] < part.globalHeight && command[5] < state.width) {
                        command[0] = Step;
                    } else throw std::runtime_error("Operación, generación o ventana inválida.");
                } catch (const std::exception& error) {
                    std::cout << "REJECT\t" << command[1] << '\t' << error.what() << std::endl;
                    continue;
                }
            }
        }
        MPI_Bcast(command.data(), command.size(), MPI_UINT64_T, 0, comm);
        const auto [operation, id, generation, selected, rowOrWindow, column] = command;
        if (operation == Close) break;
        if (operation == Benchmark) {
            const BenchmarkDiagnostics diag{id, rank};
            benchmark(benchmarkInput, rank, size, comm, id, generation, snapshotPath,
                      diagnoseBenchmark ? &diag : nullptr, rowOrWindow);
        } else if (operation == Step) {
            capture(state, part, comm, {generation, rowOrWindow, column, static_cast<int>(selected)}, population, id);
        } else {
            const auto& input = operation == Load ? candidate : initial;
            if (distribute(input, comm, rank, size, part, state, &population)) {
                if (operation == Load && rank == 0) initial = std::move(candidate);
                if (rank == 0) std::cout << "LOADED\t" << id << '\t' << state.width << '\t'
                    << part.globalHeight << '\t' << population << std::endl;
            } else if (rank == 0) {
                std::cout << "REJECT\t" << id << "\tNo se pudo reservar el estado MPI." << std::endl;
            }
        }
    }
    MPI_Barrier(comm);
}
