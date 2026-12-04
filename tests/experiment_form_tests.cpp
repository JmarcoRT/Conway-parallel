#include "app/experiments/experiment_form.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

int main() {
    using namespace conway::app;
    int failures = 0;
    const auto check = [&](bool condition, const char* label) {
        if (!condition) { ++failures; std::cerr << "FAIL: " << label << '\n'; }
    };
    auto draft = standardExperimentForm(false, 37, false);
    check(draft.sequential && !draft.openmp && !draft.mpi && !validateExperimentForm(draft,false,nullptr).config,
          "only sequential selected; at least two required");
    draft.openmp=true;
    const auto original = draft;
    auto validate = [&](bool scaling = false, const InputData* loaded = nullptr) {
        return validateExperimentForm(draft, scaling, loaded);
    };
    auto valid = validate();
    check(valid.config && valid.config->generated->width == 1000
        && valid.config->generated->height == 1000 && valid.config->generated->density == 3000
        && valid.config->generated->seed == 42 && valid.config->comparison.generations == 20
        && valid.config->comparison.warmups == 1 && valid.config->comparison.repetitions == 5
        && valid.config->comparison.requestedThreads == 37
        && valid.config->comparison.order == MeasurementOrder::AlternatingSequentialFirst,
        "comparison defaults match contracts without board allocation");
    check(draft.values == original.values && draft.source == original.source, "validation preserves draft");
    auto rejected = [&](ExperimentField field, const std::string& text, bool scaling = false) {
        draft = standardExperimentForm(scaling, 2, false);
        draft.openmp=true;
        draft.values[static_cast<std::size_t>(field)] = text;
        const auto result = validate(scaling);
        check(!result.config && !result.errors[static_cast<std::size_t>(field)].empty(), "invalid field has local error");
    };
    for (auto field : {ExperimentField::Width, ExperimentField::Height, ExperimentField::Seed,
                       ExperimentField::Generations, ExperimentField::Warmups,
                       ExperimentField::Repetitions, ExperimentField::Threads})
        for (const auto& text : {"", "-1", "+1", "1x", "184467440737095516160"}) rejected(field, text);
    for (auto field : {ExperimentField::Width, ExperimentField::Height, ExperimentField::Generations,
                       ExperimentField::Repetitions, ExperimentField::Threads}) rejected(field, "0");
    for (const auto& text : {"-1", "100.01", "30.001", "nan", "inf", "30.", "1e2", "1.2.3", ""})
        rejected(ExperimentField::Density, text);
    rejected(ExperimentField::Seed, "4294967296");
    for (auto field : {ExperimentField::Generations, ExperimentField::Warmups,
                       ExperimentField::Repetitions, ExperimentField::Threads})
        rejected(field, std::to_string(static_cast<unsigned long long>(std::numeric_limits<int>::max()) + 1));
    for (const auto& text : {"", "1,1", "1, 2, 1", "0,2", "-1,2", "1,", ",1", "1,,2", "1 2", "2147483648"})
        rejected(ExperimentField::Threads, text, true);
    for (const auto& [text, expected] : std::initializer_list<std::pair<std::string, int>>{
             {"0", 0}, {"100", 10000}, {"30.25", 3025}, {"30,25", 3025},
             {" 0.01 ", 1}, {"30.000", 3000}, {"99.9900", 9999}}) {
        draft = original;
        draft.values[2] = text;
        const auto result = validate();
        check(result.config && result.config->generated->density == expected, "exact percentage conversion");
    }
    draft = original;
    draft.values[0] = draft.values[1] = "1";
    draft.values[3] = "0";
    draft.values[5] = "0";
    draft.values[7] = std::to_string(std::numeric_limits<int>::max());
    valid = validate();
    check(valid.config && valid.config->generated->seed == 0 && valid.config->comparison.warmups == 0,
          "minimum board, seed zero, no warmups, oversubscribed threads permitted");
    draft.values[3] = "4294967295";
    check(validate().config.has_value(), "maximum uint32 seed");
    for (auto dimensions : {std::pair{std::numeric_limits<std::size_t>::max(), std::size_t{2}},
                            std::pair{std::size_t{2}, static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max())},
                            std::pair{std::size_t{100000}, std::size_t{100000}}}) {
        draft = original;
        draft.values[0] = std::to_string(dimensions.first);
        draft.values[1] = std::to_string(dimensions.second);
        check(!validate().config, "overflow, signed index or generator budget rejected without board allocation");
    }
    InputData loaded{2, 1, {0, 1}};
    draft = standardExperimentForm(false, 4, true);
    draft.openmp=true;
    draft.values[0] = draft.values[1] = draft.values[2] = draft.values[3] = "invalid inactive value";
    valid = validate(false, &loaded);
    check(valid.config && !valid.config->generated && loaded.cells == std::vector<std::uint8_t>{0,1},
          "loaded input borrowed, inactive generation fields ignored");
    check(!validate().config, "loaded selection unavailable without current input");
    loaded.cells[0] = 2;
    check(!validate(false, &loaded).config, "existing input validator rejects non-binary cells");
    draft = standardExperimentForm(true, 99, false);
    valid = validate(true);
    check(valid.config && valid.config->scaling.requestedThreads == std::vector<std::int64_t>{1,2,4,8}
          && valid.config->scaling.order == ScalingOrder::RotateLeft, "scaling defaults and policy");
    draft.values[7] = "8, 1, 3";
    check(validate(true).config->scaling.requestedThreads == std::vector<std::int64_t>{8,1,3}, "thread list order preserved");
    draft.values[6] = "2147483647";
    check(!validate(true).config && !validate(true).errors[6].empty(), "scaling records budget enforced");
    draft = standardExperimentForm(true, 1, false);
    draft.values[0] = draft.values[1] = "16000"; // Generator fits (3 buffers), scaling does not (5 buffers).
    check(!validate(true).config && !validate(true).errors[0].empty(), "scaling total board payload enforced");
    draft=standardExperimentForm(false,2,false);draft.mpi=true;
    draft.values[7]="inactive invalid threads";
    valid=validate();
    check(valid.config && valid.config->comparison.participants.size()==2 &&
        valid.config->comparison.participants[1].requestedProcesses==1,"MPI processes separate; inactive threads ignored");
    draft.openmp=true;draft.values[7]="3";draft.values[9]="2";
    valid=validate();check(valid.config && valid.config->comparison.participants.size()==3 &&
        valid.config->comparison.participants[1].requestedThreads==3 && valid.config->comparison.participants[2].requestedProcesses==2,"three participant resources");
    draft.sequential=false;check(validate().config.has_value(),"OpenMP and MPI without sequential accepted");
    draft.values[9]="1025";check(!validate().config && !validate().errors[9].empty(),"invalid MPI P");
    draft.values[9]="2";draft.values[4]="100001";check(!validate().config && !validate().errors[4].empty(),"MPI batch limit");
    draft = standardExperimentForm(false, 1, false);
    draft.mpi = true;
    draft.values[9] = "2";
    draft.values[0] = draft.values[1] = "4936";
    // These boundaries were written for the former fixed 256 MiB limit.
    setenv("CONWAY_CLUSTER_BENCH_MEM_MIB", "256", 1);
    setenv("CONWAY_BENCH_MEM_MIB", "256", 1);
    ClusterBenchmarkMemoryContext cluster{.ranks = 2};
    check(!validate().config && validateExperimentForm(draft, false, nullptr, cluster).config.has_value(),
          "distributed form counts its own buffers");
    unsetenv("CONWAY_BENCH_MEM_MIB");
    check(validate().config.has_value(), "default local budget is 1024 MiB");
    cluster.uiBytes = 128u * 1024u * 1024u;
    check(!validateExperimentForm(draft, false, nullptr, cluster).config,
          "distributed form includes retained UI payload");
    cluster.uiBytes = 0;
    cluster.didacticWidth = cluster.didacticHeight = 5600;
    check(!validateExperimentForm(draft, false, nullptr, cluster).config,
          "distributed form includes the resident didactic board and stripes");
    cluster.didacticWidth = cluster.didacticHeight = 0;
    const auto widthError = [&] {
        return validateExperimentForm(draft, false, nullptr, cluster).errors[static_cast<std::size_t>(ExperimentField::Width)];
    };
    const auto clusterSize = [&](const char* side, std::size_t ranks) {
        draft.values[0] = draft.values[1] = side;
        cluster.ranks = ranks;
        return validateExperimentForm(draft, false, nullptr, cluster).config.has_value();
    };
    check(!clusterSize("6000", 3), "256 MiB still rejects 6000x6000 with P=3");
    const auto message = widthError();
    check(message.find("275 MiB en el servidor") != std::string::npos && message.find("límite actual es 256 MiB") != std::string::npos
          && message.find("CONWAY_CLUSTER_BENCH_MEM_MIB=512") != std::string::npos,
          "budget error shows the estimate, the limit and how to raise it");
    unsetenv("CONWAY_CLUSTER_BENCH_MEM_MIB");
    check(clusterSize("5000", 3) && clusterSize("6000", 3) && clusterSize("8000", 4) && clusterSize("8000", 2),
          "default 1024 MiB accepts up to the 64 M-cell MPI limit");
    draft.values[0] = "8193"; draft.values[1] = "8192"; cluster.ranks = 4;
    check(validateExperimentForm(draft, false, nullptr, cluster).config.has_value(),
          "generated boards past the 64 M-cell cap run as huge boards");
    setenv("CONWAY_CLUSTER_BENCH_MEM_MIB", "64", 1);
    check(!clusterSize("20000", 2) && widthError().find("Tablero gigante") != std::string::npos,
          "huge boards respect the per-node budget");
    setenv("CONWAY_CLUSTER_BENCH_MEM_MIB", "65536", 1);
    check(!clusterSize("50000", 4), "huge boards stop at 2147483647 cells");
    setenv("CONWAY_CLUSTER_BENCH_MEM_MIB", "abc", 1);
    check(!clusterSize("1000", 2) && widthError().find("entre 64 y 65536") != std::string::npos,
          "invalid CONWAY_CLUSTER_BENCH_MEM_MIB is reported");
    setenv("CONWAY_CLUSTER_BENCH_MEM_MIB", "300", 1);
    check(clusterSize("6000", 3) && !clusterSize("8000", 4), "custom budget in MiB");
    unsetenv("CONWAY_CLUSTER_BENCH_MEM_MIB");
    draft=standardExperimentForm(true,2,false);draft.parallelEngine=1;draft.values[7]="4,1,2";
    valid=validate(true);check(valid.config && valid.config->scaling.parallelEngine==conway::Engine::MPI &&
        valid.config->scaling.requestedProcesses==std::vector<std::int64_t>{4,1,2},"MPI scaling list preserves order");
    draft.values[7]="1,1025";check(!validate(true).config,"MPI list bounds");
    std::cout << (failures ? "FAIL" : "PASS") << ": experimental form validation without board allocation\n";
    return failures ? 1 : 0;
}
