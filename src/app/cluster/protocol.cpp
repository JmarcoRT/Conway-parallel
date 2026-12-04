#include "protocol.hpp"
#include "mpi/counts.hpp"

#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <variant>

namespace conway::app::cluster {
namespace {

void writeInput(const InputData& input, const std::filesystem::path& path) {
    const auto count = mpi::checked_cell_count(input.width, input.height);
    if (count > mpi::windowInputCells || count != input.cells.size())
        throw std::runtime_error("La entrada supera el límite MPI o tiene dimensiones inválidas.");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << input.height << ' ' << input.width << '\n';
    out.write(reinterpret_cast<const char*>(input.cells.data()), input.cells.size());
    out.close();
    if (!out) throw std::runtime_error("No se pudo preparar la entrada del clúster.");
}

}

std::vector<std::string> fields(std::string_view line) {
    std::vector<std::string> result;
    for (;;) {
        const auto tab = line.find('\t');
        result.emplace_back(line.substr(0, tab));
        if (tab == line.npos) return result;
        line.remove_prefix(tab + 1);
    }
}

std::string prepareCommand(ClusterSession::Operation& operation, std::uint64_t id,
                           const std::filesystem::path& path) {
    std::ostringstream command;
    if (const auto* selection = std::get_if<mpi::WindowRequest>(&operation)) {
        command << "STEP " << id << ' ' << selection->generation << ' ' << selection->rank
                << ' ' << selection->row << ' ' << selection->column;
    } else if (const auto* attempt = std::get_if<ClusterSession::BenchmarkAttempt>(&operation)) {
        if (attempt->initial) writeInput(*attempt->initial, path);
        command << "BENCH " << id << ' ' << attempt->generations << ' ' << bool(attempt->initial);
    } else if (const auto* giant = std::get_if<ClusterSession::GiantAttempt>(&operation)) {
        const auto& board = giant->board;
        if (!giantBoardSupported(board.width, board.height))
            throw std::runtime_error("El tablero supera el límite del modo gigante.");
        command << "GIANT " << id << ' ' << giant->generations << ' ' << board.width << ' ' << board.height
                << ' ' << board.density << ' ' << board.seed;
    } else if (std::holds_alternative<ClusterSession::Rebalance>(operation)) {
        command << "BALANCE " << id;
    } else if (std::holds_alternative<ClusterSession::Reset>(operation)) {
        command << "RESET " << id;
    } else {
        if (const auto* board = std::get_if<InputData>(&operation)) writeInput(*board, path);
        else {
            const auto& config = std::get<input::GenerationConfig>(operation);
            if (mpi::checked_cell_count(config.width, config.height) > mpi::windowInputCells)
                throw std::runtime_error("El tablero supera el límite de entrada MPI.");
            writeInput(input::generateInput(config).input, path);
        }
        command << "LOAD " << id;
    }
    return command.str() + '\n';
}

RankTiming readRankTiming(const std::vector<std::string>& data, std::size_t expectedRank) {
    RankTiming timing{};
    const auto rank = number(data[2]);
    const auto rows = number<double>(data[3]);
    if (!rank || static_cast<std::size_t>(*rank) != expectedRank || *rank >= 1024 || !rows || *rows < 0)
        throw std::runtime_error("Tiempos por nodo inválidos en Benchmark MPI.");
    timing.rank = *rank;
    timing.rows = static_cast<std::size_t>(*rows);
    double* fields[] = {&timing.computeMs, &timing.haloMs, &timing.totalMs, &timing.prepareMs, &timing.collectMs};
    for (std::size_t i = 0; i < 5; ++i) {
        const auto value = number<double>(data[4 + i]);
        if (!value || !std::isfinite(*value) || *value < 0)
            throw std::runtime_error("Tiempos por nodo inválidos en Benchmark MPI.");
        *fields[i] = *value;
    }
    return timing;
}

ClusterMeasurement readMeasurement(const std::vector<std::string>& data, const std::filesystem::path& path) {
    ClusterMeasurement measurement{};
    measurement.generation = number<std::size_t>(data[2]).value_or(0);
    measurement.processes = number(data[3]).value_or(0);
    auto& board = measurement.finalBoard;
    board.width = number<std::size_t>(data[4]).value_or(0);
    board.height = number<std::size_t>(data[5]).value_or(0);
    measurement.elapsedMs = number<double>(data[6]).value_or(-1);
    measurement.prepareMs = number<double>(data[7]).value_or(-1);
    measurement.collectMs = number<double>(data[8]).value_or(-1);
    const auto count = mpi::checked_cell_count(board.width, board.height);
    if (count > mpi::windowInputCells || !measurement.generation ||
        measurement.processes < 2 || measurement.processes > 1024)
        throw std::runtime_error("Dimensiones, generación o P inválidos en Benchmark MPI.");
    for (const auto ms : {measurement.elapsedMs, measurement.prepareMs, measurement.collectMs})
        if (!std::isfinite(ms) || ms < 0) throw std::runtime_error("Tiempo inválido en Benchmark MPI.");
    std::ifstream file(path, std::ios::binary);
    board.cells.resize(count);
    if (!file.read(reinterpret_cast<char*>(board.cells.data()), count) || file.peek() != EOF)
        throw std::runtime_error("Tablero final MPI incompleto.");
    std::filesystem::remove(path);
    return measurement;
}

ClusterMeasurement readGiantMeasurement(const std::vector<std::string>& data) {
    ClusterMeasurement measurement{};
    measurement.generation = number<std::size_t>(data[2]).value_or(0);
    measurement.processes = number(data[3]).value_or(0);
    measurement.finalBoard.width = number<std::size_t>(data[4]).value_or(0);
    measurement.finalBoard.height = number<std::size_t>(data[5]).value_or(0);
    measurement.elapsedMs = number<double>(data[6]).value_or(-1);
    measurement.prepareMs = number<double>(data[7]).value_or(-1);
    measurement.collectMs = number<double>(data[8]).value_or(-1);
    const auto initial = number<std::uint64_t>(data[9]);
    const auto population = number<std::uint64_t>(data[10]);
    const auto checksum = number<std::uint64_t>(data[11]);
    if (!giantBoardSupported(measurement.finalBoard.width, measurement.finalBoard.height) ||
        !measurement.generation || measurement.processes < 2 || measurement.processes > 1024 ||
        !initial || !population || !checksum)
        throw std::runtime_error("Resultado inválido del tablero gigante.");
    for (const auto ms : {measurement.elapsedMs, measurement.prepareMs, measurement.collectMs})
        if (!std::isfinite(ms) || ms < 0) throw std::runtime_error("Tiempo inválido en Benchmark MPI.");
    measurement.giant = GiantDigest{*initial, *population, *checksum};
    return measurement;
}

}
