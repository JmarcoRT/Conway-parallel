#include "cluster_didactic.hpp"
#include "benchmark.hpp"
#include "giant.hpp"
#include "settings.hpp"
#include "transfer.hpp"
#include "window_capture.hpp"
#include "mpi/counts.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <numeric>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace conway;
using namespace conway::cluster;

enum Operation : std::uint64_t { Close, Load, Reset, Step, Benchmark, Balance, Giant };

// Broadcast from rank 0. STEP: generation, rank, row, column. BENCH: generations,
// -, window, halo depth, diagnostics.
using Command = std::array<std::uint64_t, 7>;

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

// Halfway between the current shares and the measured ones, so that one noisy
// warm-up cannot unbalance the group.
std::vector<std::uint64_t> blend_weights(const std::vector<std::uint64_t>& current,
                                         const std::vector<std::uint64_t>& measured) {
    const auto total = [](const auto& values) { return std::accumulate(values.begin(), values.end(), 0.0); };
    const double scale = total(measured) / total(current);
    std::vector<std::uint64_t> blended;
    for (std::size_t r = 0; r < current.size(); ++r) {
        const auto weight = std::llround((static_cast<double>(current[r]) * scale + static_cast<double>(measured[r])) / 2);
        blended.push_back(std::clamp<std::uint64_t>(weight, 1, mpi::maxRowWeight));
    }
    return blended;
}

class DidacticSession {
public:
    DidacticSession(MPI_Comm comm, const std::filesystem::path& inputPath,
                    const std::vector<std::uint64_t>& weights)
        : comm_(comm), weights_(weights), benchWeights_(weights), inputPath_(inputPath), snapshotPath_(inputPath.string() + ".result"),
          diagnoseBenchmark_(BenchmarkDiagnostics::enabled()) {
        MPI_Comm_rank(comm_, &rank_);
        MPI_Comm_size(comm_, &size_);
    }

    void run() {
        for (;;) {
            Command command{};
            InputData candidate{};
            if (rank_ == 0 && !receive(command, candidate)) continue;
            MPI_Bcast(command.data(), command.size(), MPI_UINT64_T, 0, comm_);
            if (command[0] == Close) break;
            execute(command, candidate);
        }
        MPI_Barrier(comm_);
    }

private:
    bool receive(Command& command, InputData& candidate) {
        std::string line;
        if (!std::getline(std::cin, line) || line == "CLOSE") return true;
        try {
            parse(line, command, candidate);
        } catch (const std::exception& error) {
            std::cout << "REJECT\t" << command[1] << '\t' << error.what() << std::endl;
            return false;
        }
        return true;
    }

    void parse(const std::string& line, Command& command, InputData& candidate) {
        std::istringstream input(line);
        std::string operation;
        if (!(input >> operation >> command[1])) throw std::runtime_error("Orden inválida.");
        if (operation == "LOAD") {
            candidate = read_input(inputPath_);
            command[0] = Load;
        } else if (operation == "BENCH" && (input >> command[2] >> command[3]) &&
                   command[2] > 0 && command[2] <= 100000 && command[3] <= 1) {
            prepareBenchmark(command);
        } else if (operation == "GIANT") {
            prepareGiant(input, command);
        } else if (operation == "BALANCE") {
            command[0] = Balance;
            command[2] = balance_enabled() && rates_.size() == weights_.size();
        } else if (operation == "RESET" && state_.width) {
            command[0] = Reset;
        } else if (operation == "STEP" && state_.width &&
                   (input >> command[2] >> command[3] >> command[4] >> command[5]) && validStep(command)) {
            command[0] = Step;
        } else throw std::runtime_error("Operación, generación o ventana inválida.");
    }

    bool validStep(const Command& command) const {
        return command[2] == state_.generation &&
               command[2] < std::numeric_limits<std::size_t>::max() &&
               command[3] < static_cast<std::uint64_t>(size_) &&
               command[4] < part_.globalHeight && command[5] < state_.width;
    }

    void prepareBenchmark(Command& command) {
        const bool reload = command[3];
        command[4] = transfer_window();
        command[5] = halo_depth();
        command[6] = diagnoseBenchmark_;
        if (reload) readBenchmarkInput(command[1]);
        if (benchmarkInput_.cells.empty()) throw std::runtime_error("Falta la entrada inicial de Benchmark.");
        command[0] = Benchmark;
    }

    // GIANT id generations width height density seed
    void prepareGiant(std::istringstream& input, Command& command) const {
        std::uint64_t density = 0, seed = 0;
        if (!(input >> command[2] >> command[3] >> command[4] >> density >> seed) ||
            command[2] == 0 || command[2] > 100000 || command[3] == 0 || command[4] == 0 ||
            command[3] > INT_MAX / command[4] || density > 10000 || seed > UINT32_MAX)
            throw std::runtime_error("Tablero gigante fuera de los límites.");
        command[5] = density << 32 | seed;
        command[6] = halo_depth();
        command[0] = Giant;
    }

    void readBenchmarkInput(std::uint64_t id) {
        const BenchmarkDiagnostics diag{id, rank_};
        const auto* active = diagnoseBenchmark_ ? &diag : nullptr;
        std::error_code ec;
        const auto bytes = active ? std::filesystem::file_size(inputPath_, ec) : 0;
        const auto start = begin_stage(active, "read_g0", ec ? 0 : bytes);
        try {
            benchmarkInput_ = read_input(inputPath_);
        } catch (const std::exception& error) {
            end_stage(active, "read_g0", start, error.what());
            throw;
        }
        end_stage(active, "read_g0", start);
    }

    void execute(const Command& command, InputData& candidate) {
        const auto [operation, id, generation, selected, rowOrWindow, column, diagnose] = command;
        if (operation == Benchmark) {
            const BenchmarkDiagnostics diag{id, rank_};
            rates_ = cluster::benchmark(benchmarkInput_, benchWeights_, comm_,
                {id, generation, rowOrWindow, column, diagnose ? &diag : nullptr}, snapshotPath_);
        } else if (operation == Giant) {
            const auto [op, giantId, generations, width, height, random, haloDepth] = command;
            rates_ = giant_benchmark({width, height, static_cast<std::uint32_t>(random), static_cast<int>(random >> 32)},
                                     benchWeights_, comm_, {giantId, generations, 0, haloDepth, nullptr});
        } else if (operation == Balance) {
            rebalance(id, generation);
        } else if (operation == Step) {
            const auto slices = mpi::partition_rows_weighted(part_.globalHeight, weights_);
            capture(state_, part_, slices[selected], comm_,
                    {generation, rowOrWindow, column, static_cast<int>(selected)}, population_, id);
        } else {
            restart(operation == Load, id, candidate);
        }
    }

    void rebalance(std::uint64_t id, bool apply) {
        if (apply) {
            if (rank_ == 0) benchWeights_ = blend_weights(benchWeights_, rates_);
            MPI_Bcast(benchWeights_.data(), size_, MPI_UINT64_T, 0, comm_);
        }
        if (rank_ != 0) return;
        if (apply)
            for (int r = 0; r < size_; ++r)
                std::clog << "[reajuste] rank=" << r << " celdas_por_ms=" << benchWeights_[r] << std::endl;
        std::cout << "BALANCED\t" << id << std::endl;
    }

    void restart(bool load, std::uint64_t id, InputData& candidate) {
        const auto& input = load ? candidate : initial_;
        if (distribute(input, weights_, comm_, part_, state_, &population_)) {
            if (load && rank_ == 0) initial_ = std::move(candidate);
            if (rank_ == 0) std::cout << "LOADED\t" << id << '\t' << state_.width << '\t'
                << part_.globalHeight << '\t' << population_ << std::endl;
        } else if (rank_ == 0) {
            std::cout << "REJECT\t" << id << "\tNo se pudo reservar el estado MPI." << std::endl;
        }
    }

    MPI_Comm comm_;
    // The didactic board keeps the calibrated rows; the benchmark may refine its own.
    std::vector<std::uint64_t> weights_, benchWeights_, rates_;
    std::filesystem::path inputPath_, snapshotPath_;
    bool diagnoseBenchmark_;
    int rank_{}, size_{};
    InputData initial_{}, benchmarkInput_{};
    mpi::RowPartition part_{};
    core::GameState state_{};
    std::size_t population_{};
};
}

void run_cluster_didactic(MPI_Comm comm, const std::filesystem::path& input_path,
                          const std::vector<std::uint64_t>& weights) {
    DidacticSession(comm, input_path, weights).run();
}
