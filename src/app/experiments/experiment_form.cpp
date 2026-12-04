#include "app/experiments/experiment_form.hpp"
#include "app/cluster/cluster_session.hpp"
#include "experiment_input_detail.hpp"
#include "memory_budget.hpp"
#include "../cluster/cluster_benchmark_memory.hpp"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <limits>
#include <set>
#include <string_view>

namespace conway::app {
namespace {
constexpr auto index(ExperimentField field) { return static_cast<std::size_t>(field); }
std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}
template<class T> bool integer(std::string_view text, T& value) {
    text = trim(text);
    if (text.empty() || text.front() < '0' || text.front() > '9') return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
bool density(std::string_view text, int& value) {
    text = trim(text);
    const auto point = text.find_first_of(".,");
    auto whole = text.substr(0, point);
    auto fraction = point == text.npos ? std::string_view{} : text.substr(point + 1);
    if (point != text.npos && fraction.empty()) return false;
    while (!fraction.empty() && fraction.back() == '0') fraction.remove_suffix(1);
    unsigned percent = 0, decimals = 0;
    if (!integer(whole, percent) || percent > 100 || fraction.size() > 2) return false;
    if (!fraction.empty() && !integer(fraction, decimals)) return false;
    // No floating-point rounding: one percent is exactly 100 generator units.
    if (fraction.size() == 1) decimals *= 10;
    value = static_cast<int>(percent * 100 + decimals);
    return value <= 10000;
}
}

ExperimentFormDraft standardExperimentForm(bool scaling, int currentThreads, bool hasPattern) {
    ExperimentFormDraft draft;
    draft.source=hasPattern?0:1;
    draft.values={"1000","1000","30","42","20","1","5",
        scaling?"1, 2, 4, 8":std::to_string(currentThreads),"","1",""};
    draft.values[index(ExperimentField::CudaBlocks)]=scaling?"8x8, 16x16, 32x8":"16x16";
    draft.values[index(ExperimentField::HybridProcesses)]="1";
    draft.values[index(ExperimentField::HybridThreads)]=std::to_string(currentThreads);
    return draft;
}

input::GenerationConfig parseGeneratedBoard(
    const std::array<std::string, kExperimentFieldCount>& values,
    std::array<std::string, kExperimentFieldCount>& errors) {
    const auto error = [&](ExperimentField field, std::string message) {
        errors[index(field)] = std::move(message);
    };
    input::GenerationConfig generated{};
    if (!integer(values[index(ExperimentField::Width)], generated.width) || !generated.width)
        error(ExperimentField::Width, "Ancho entero positivo representable.");
    if (!integer(values[index(ExperimentField::Height)], generated.height) || !generated.height)
        error(ExperimentField::Height, "Alto entero positivo representable.");
    if (!density(values[index(ExperimentField::Density)], generated.density))
        error(ExperimentField::Density, "Entre 0 y 100 %, precisión exacta de 0,01 %. Use punto o coma.");
    if (!integer(values[index(ExperimentField::Seed)], generated.seed))
        error(ExperimentField::Seed, "Semilla entera entre 0 y 4294967295.");
    if (generated.height >= static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()))
        error(ExperimentField::Height, "Alto fuera del rango seguro de índices del motor.");
    return generated;
}

ExperimentFormValidation validateExperimentForm(const ExperimentFormDraft& draft, bool scaling,
                                                const InputData* loaded,
                                                std::optional<ClusterBenchmarkMemoryContext> cluster) {
    ExperimentFormValidation result{};
    ExperimentFormConfig parsed{}; // Existing default order policies and scaling budget.
    parsed.clusterMemory = cluster;
    auto error = [&](ExperimentField field, std::string text) {
        result.errors[index(field)] = std::move(text);
    };
    auto parseInt = [&](ExperimentField field, int& value, bool zeroAllowed = false) {
        if (!integer(draft.values[index(field)], value) || value < (zeroAllowed ? 0 : 1))
            error(field, std::string("Entero entre ") + (zeroAllowed ? "0" : "1") + " y " +
                  std::to_string(std::numeric_limits<int>::max()) + ".");
    };
    parseInt(ExperimentField::Generations, parsed.comparison.generations);
    parseInt(ExperimentField::Warmups, parsed.comparison.warmups, true);
    parseInt(ExperimentField::Repetitions, parsed.comparison.repetitions);
    parsed.scaling.generations = parsed.comparison.generations;
    parsed.scaling.warmups = parsed.comparison.warmups;
    parsed.scaling.repetitions = parsed.comparison.repetitions;
    const bool usesHybrid=!scaling && draft.hybrid;
    const bool usesMPI=scaling?draft.parallelEngine==1:(draft.mpi || usesHybrid);
    const bool usesCUDA=scaling?draft.parallelEngine==2:draft.cuda;
    int hybridProcesses=1;
    std::vector<core::CudaBlockSize> blocks;
    if(usesCUDA) {
        auto remaining=trim(draft.values[index(ExperimentField::CudaBlocks)]);
        std::set<std::string> seen;
        while(!remaining.empty()) {
            const auto comma=remaining.find(',');const auto token=trim(remaining.substr(0,comma));
            std::optional<core::CudaBlockSize> block;
            if(token=="8x8")block=core::kCudaBlock8x8;
            else if(token=="16x16")block=core::kCudaBlock16x16;
            else if(token=="32x8")block=core::kCudaBlock32x8;
            if(!block || !seen.insert(std::string(token)).second) {error(ExperimentField::CudaBlocks,"Use 8x8, 16x16 o 32x8, sin duplicados.");break;}
            blocks.push_back(*block);
            if(comma==remaining.npos)break;
            remaining=trim(remaining.substr(comma+1));
            if(remaining.empty())error(ExperimentField::CudaBlocks,"Falta un bloque después de la coma.");
        }
        if(blocks.empty() || (!scaling && blocks.size()!=1))error(ExperimentField::CudaBlocks,scaling?"Indica al menos un bloque CUDA.":"Selecciona un bloque: 8x8, 16x16 o 32x8.");
    }
    if (!scaling) {
        if(static_cast<int>(draft.sequential)+draft.openmp+draft.mpi+draft.cuda+draft.hybrid<2)
            error(ExperimentField::Participants,"Selecciona al menos dos participantes.");
        if(draft.openmp) parseInt(ExperimentField::Threads, parsed.comparison.requestedThreads);
        int processes=1;
        if(draft.mpi) {
            parseInt(ExperimentField::Processes,processes);
            if(processes>1024) error(ExperimentField::Processes,"Procesos MPI entre 1 y 1024.");
        }
        if(draft.sequential) parsed.comparison.participants.push_back({Engine::Sequential,{},{}});
        if(draft.openmp) parsed.comparison.participants.push_back({Engine::OpenMP,parsed.comparison.requestedThreads,{}});
        if(draft.mpi) parsed.comparison.participants.push_back({Engine::MPI,{},processes});
        if(usesHybrid) {
            int hybridThreads=1;
            parseInt(ExperimentField::HybridProcesses,hybridProcesses);
            if(hybridProcesses>1024) error(ExperimentField::HybridProcesses,"Procesos MPI entre 1 y 1024.");
            parseInt(ExperimentField::HybridThreads,hybridThreads);
            parsed.comparison.participants.push_back({Engine::MPI,hybridThreads,hybridProcesses});
        }
        if(draft.cuda && !blocks.empty())parsed.comparison.participants.push_back({Engine::CUDA,{},{},blocks.front()});
    } else {
        if(draft.parallelEngine<0 || draft.parallelEngine>2)
            error(ExperimentField::Participants,"Selecciona OpenMP, MPI o CUDA.");
        parsed.scaling.parallelEngine=usesCUDA?Engine::CUDA:usesMPI?Engine::MPI:Engine::OpenMP;
        parsed.scaling.cudaBlocks=blocks;
        auto& resources=usesMPI?parsed.scaling.requestedProcesses:parsed.scaling.requestedThreads;
        resources.clear();
        auto remaining = usesCUDA?std::string_view{}:trim(draft.values[index(ExperimentField::Threads)]);
        std::set<int> seen;
        while (!remaining.empty()) {
            const auto comma = remaining.find(',');
            int threads = 0;
            if (!integer(remaining.substr(0, comma), threads) || threads <= 0 || (usesMPI && threads>1024)) {
                error(ExperimentField::Threads, usesMPI?"Lista de procesos entre 1 y 1024, separados por comas.":"Lista de enteros positivos separados por comas.");
                break;
            }
            if (!seen.insert(threads).second) {
                error(ExperimentField::Threads, "La lista contiene recursos duplicados.");
                break;
            }
            resources.push_back(threads);
            if (comma == remaining.npos) break;
            remaining = trim(remaining.substr(comma + 1));
            if (remaining.empty()) error(ExperimentField::Threads, "Falta un número después de la coma.");
        }
        if (!usesCUDA && seen.empty()) error(ExperimentField::Threads, "Indica al menos un recurso.");
    }
    if(usesMPI && parsed.comparison.generations>100000)
        error(ExperimentField::Generations,"MPI admite entre 1 y 100000 generaciones por lote.");
    // A long batch on a large board takes minutes: the worker limit only guards hangs.
    constexpr auto localOperationTimeout = std::chrono::minutes(30);
    std::size_t budget = input::GenerationLimits{}.max_memory_bytes;
    if (!cluster) {
        try {
            budget = detail::localBenchmarkBudget();
        } catch (const std::invalid_argument& failure) {
            error(ExperimentField::Source, failure.what());
        }
        parsed.comparison.maxMemoryBytes = parsed.scaling.maxMemoryBytes = budget;
        parsed.comparison.mpiOptions.operationTimeout = parsed.scaling.mpiOptions.operationTimeout =
            localOperationTimeout;
    }
    const auto limit = std::to_string(budget / detail::kMiB) + " MiB";
    std::size_t width = 0, height = 0, inputCapacity = 0;
    if (draft.source == 1) {
        const auto generated = parseGeneratedBoard(draft.values, result.errors);
        width = generated.width;
        height = result.errors[index(ExperimentField::Height)].empty() ? generated.height : 0;
        parsed.generated = generated;
    } else if (draft.source == 0 && loaded) {
        try {
            (void)detail::validateInput(*loaded);
            width = loaded->width;
            height = loaded->height;
            inputCapacity = loaded->cells.capacity();
        } catch (const std::exception&) {
            error(ExperimentField::Source, "El patrón cargado no es una entrada válida y segura.");
        }
    } else {
        error(ExperimentField::Source, "Sin patrón cargado. Carga uno desde el catálogo o elige tablero generado.");
    }
    // No public, allocation-free generator/scaling shape validator exists.
    // Reuse checked arithmetic and loaded-input validation. Mirror only the
    // payload contracts of generateInput and scaling validateConfig/execute.
    // Keep these calculations covered by boundary tests; never call executors.
    std::size_t padded = 0;
    if (width && height) {
        try {
            if (height >= static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()))
                throw std::length_error("index");
            const auto count = detail::checkedMultiply(width, height);
            const bool giant = cluster && draft.source == 1 && isGiantBoard(width, height);
            if(usesMPI && !giant && count>mpi::wire::maxPayload-32) {
                error(draft.source==1?ExperimentField::Width:ExperimentField::Source,"El tablero supera el límite MPI de 64 MiB menos 32 bytes.");
            }
            padded = detail::checkedMultiply(detail::checkedAdd(width, 2), detail::checkedAdd(height, 2));
            const auto capacity = std::vector<std::uint8_t>{}.max_size();
            if (count > capacity || padded > capacity) throw std::length_error("capacity");
            if (draft.source == 1 && !giant) {
                inputCapacity = count;
                if (detail::checkedAdd(count, detail::checkedMultiply(2, padded)) > budget)
                    throw std::length_error("budget");
            }
        } catch (const std::length_error&) {
            padded = 0;
            error(draft.source == 1 ? ExperimentField::Width : ExperimentField::Source,
                  "Dimensiones inseguras: desbordamiento, índices, capacidad o límite de memoria de " + limit + ".");
        }
    }
    if (result.errors[index(ExperimentField::Repetitions)].empty()
        && result.errors[index(ExperimentField::Warmups)].empty()
        && result.errors[index(ExperimentField::Threads)].empty()) {
        try {
            using detail::checkedAdd;
            using detail::checkedMultiply;
            const auto repetitions = static_cast<std::size_t>(parsed.comparison.repetitions);
            const auto warmups = static_cast<std::size_t>(parsed.comparison.warmups);
            const auto pairs = checkedMultiply(repetitions, 2);
            if (!scaling) {
                if (pairs > std::vector<ExperimentSample>{}.max_size()) throw std::length_error("capacity");
                (void)checkedAdd(1, checkedAdd(pairs, checkedMultiply(warmups, 2)));
            } else {
                const auto threads = (usesCUDA?parsed.scaling.cudaBlocks.size():(usesMPI?parsed.scaling.requestedProcesses:parsed.scaling.requestedThreads).size());
                if (threads >= static_cast<std::size_t>(std::numeric_limits<int>::max())) throw std::length_error("index");
                const auto configurations = checkedAdd(threads, 1);
                const auto samples = checkedMultiply(configurations, repetitions);
                (void)checkedAdd(1, checkedAdd(samples, checkedMultiply(configurations, warmups)));
                if (samples > std::vector<ScalingSample>{}.max_size()
                    || threads > std::vector<ScalingPoint>{}.max_size()
                    || pairs > std::vector<ExperimentSample>{}.max_size()) throw std::length_error("capacity");
                auto bytes = checkedAdd(sizeof(ScalingResult), checkedMultiply(samples, sizeof(ScalingSample)));
                bytes = checkedAdd(bytes, checkedMultiply(threads, sizeof(ScalingPoint)));
                bytes = checkedAdd(bytes, checkedMultiply(checkedAdd(parsed.scaling.requestedThreads.capacity(),
                                          checkedMultiply(threads, 2)), sizeof(std::int64_t)));
                bytes = checkedAdd(bytes, checkedMultiply(pairs, sizeof(ExperimentSample)));
                bytes = checkedAdd(bytes, checkedMultiply(checkedMultiply(repetitions, 3), sizeof(double)));
                if (bytes > parsed.scaling.maxMemoryBytes) throw std::length_error("budget");
                if (padded) bytes = checkedAdd(bytes, checkedAdd(inputCapacity, checkedMultiply(4, padded)));
                if (parsed.generated) bytes = checkedAdd(bytes, checkedAdd(input::kGeneratorVersion.size(), 1));
                if (bytes > parsed.scaling.maxMemoryBytes)
                    error(draft.source == 1 ? ExperimentField::Width : ExperimentField::Source,
                          "Entrada y mediciones superan " + limit + "; reduce dimensiones o repeticiones.");
            }
        } catch (const std::length_error&) {
            error(ExperimentField::Repetitions, "Configuración excede la capacidad o el presupuesto de memoria del experimento.");
        }
    }
    if (cluster && padded && std::all_of(result.errors.begin(), result.errors.end(), [](const auto& e) { return e.empty(); })) {
        try {
            (void)detail::clusterBenchmarkPeak(width, height, parsed.comparison.repetitions, *cluster);
        } catch (const std::exception& failure) {
            error(draft.source == 1 ? ExperimentField::Width : ExperimentField::Source, failure.what());
        }
    }
    if(!cluster && (!scaling || usesMPI || usesCUDA) && padded && std::all_of(result.errors.begin(),result.errors.end(),[](const auto& e){return e.empty();})) {
        try {
            using detail::checkedAdd;using detail::checkedMultiply;
            const auto configs=scaling?(usesCUDA?parsed.scaling.cudaBlocks.size():parsed.scaling.requestedProcesses.size())+1:parsed.comparison.participants.size();
            const auto samples=checkedMultiply(configs,static_cast<std::size_t>(parsed.comparison.repetitions));
            auto bytes=checkedAdd(inputCapacity,checkedMultiply(6,padded));
            bytes=checkedAdd(bytes,checkedMultiply(samples,sizeof(StudySample)+sizeof(StudySession)+8192+1024*sizeof(int)));
            if(usesHybrid)
                bytes=checkedAdd(bytes,checkedMultiply(checkedAdd(static_cast<std::size_t>(parsed.comparison.repetitions),1),
                    checkedMultiply(hybridProcesses,sizeof(mpi::RankThreads))));
            if(usesMPI) {
                std::size_t maximum=1;
                if(scaling) for(auto p:parsed.scaling.requestedProcesses) maximum=std::max(maximum,static_cast<std::size_t>(p));
                else for(const auto& c:parsed.comparison.participants)if(c.requestedProcesses)maximum=std::max(maximum,static_cast<std::size_t>(*c.requestedProcesses));
                bytes=checkedAdd(bytes,checkedMultiply(2,checkedMultiply(checkedAdd(height,checkedMultiply(2,maximum)),checkedAdd(width,2))));
                bytes=checkedAdd(bytes,checkedMultiply(2,checkedMultiply(width,height)));
            }
            if(usesCUDA)bytes=checkedAdd(bytes,checkedMultiply(2,padded));
            bytes=checkedAdd(bytes,128u*1024u);
            if(bytes>parsed.scaling.maxMemoryBytes) throw std::length_error("budget");
        } catch(const std::length_error&) {
            error(ExperimentField::Repetitions,"Entrada y mediciones superan " + limit + "; reduce dimensiones o repeticiones.");
        }
    }
    if (std::all_of(result.errors.begin(), result.errors.end(), [](const auto& e) { return e.empty(); }))
        result.config = std::move(parsed);
    return result;
}
}
