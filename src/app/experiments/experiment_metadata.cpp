#include "input/row_generator.hpp"
#include "app/experiments/experiment_metadata.hpp"
#include "experiment_export_detail.hpp"

#include <omp.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <set>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/utsname.h>
#endif
#ifdef CONWAY_CAPTURED_BUILD_INFO
#include "experiment_build_info.hpp"
#endif

namespace conway::app {
namespace {
using export_detail::integer;
using export_detail::number;
void add(std::vector<MetadataField>& fields, std::string key, std::string value,
         MetadataSource source, std::string detail = {}) {
    fields.push_back({std::move(key),std::move(value),source,std::move(detail)});
}
void unavailable(std::vector<MetadataField>& fields, std::string key, std::string reason) {
    fields.push_back({std::move(key),std::nullopt,MetadataSource::Unavailable,std::move(reason)});
}
std::string timestamp() {
    using namespace std::chrono;
    const auto now = floor<seconds>(system_clock::now());
    const auto day = floor<days>(now);
    const year_month_day date{day};
    const hh_mm_ss time{now-day};
    const auto pad = [](auto value) { auto text=integer(value); return text.size()<2 ? "0"+text : text; };
    return integer(static_cast<int>(date.year())) + "-" + pad(static_cast<unsigned>(date.month()))
        + "-" + pad(static_cast<unsigned>(date.day())) + "T" + pad(time.hours().count())
        + ":" + pad(time.minutes().count()) + ":" + pad(time.seconds().count()) + "Z";
}
void buildFields(std::vector<MetadataField>& fields) {
#ifdef CONWAY_CAPTURED_BUILD_INFO
    const auto captured = [&](const char* key, std::string_view value) {
        if (value.empty()) unavailable(fields,key,"Not available in controlled build snapshot");
        else add(fields,key,std::string(value),MetadataSource::BuildCaptured,
                 "CMake build-step snapshot; not a live query at execution time");
    };
    captured("compiler.id",build_info::compilerId);
    captured("compiler.version",build_info::compilerVersion);
    captured("compiler.path",build_info::compilerPath);
    captured("build.type",build_info::buildType);
    captured("build.snapshot_captured_at_utc",build_info::capturedAt);
    captured("build.git_commit",build_info::gitCommit);
    captured("build.git_state",build_info::gitState);
    captured("build.command.sequential",build_info::command_sequential);
    captured("build.command.openmp",build_info::command_openmp);
    captured("build.command.benchmark",build_info::command_benchmark);
    captured("build.command.comparison",build_info::command_comparison);
    captured("build.command.scaling",build_info::command_scaling);
#else
#ifdef __VERSION__
    add(fields,"compiler.version",__VERSION__,MetadataSource::BuildCaptured,"Compiler predefined macro for metadata translation unit");
#else
    unavailable(fields,"compiler.version","Compiler version macro unavailable");
#endif
    for (const char* key : {"compiler.id","compiler.path","build.type","build.snapshot_captured_at_utc",
                           "build.git_commit","build.git_state","build.command.sequential","build.command.openmp",
                           "build.command.benchmark","build.command.comparison","build.command.scaling"})
        unavailable(fields,key,"Not built through the controlled CMake metadata target");
#endif
}
ExperimentMetadata base(const ExperimentContext& context, const char* kind,
                        const ExperimentInputIdentity& input) {
    if (context.studyId.empty()) throw std::invalid_argument("Study identifier must not be empty");
    export_detail::validateUtf8(context.studyId);
    ExperimentMetadata metadata{context.studyId,kind,context.fields};
    auto& fields=metadata.fields;
    add(fields,"csv.schema_version","1",MetadataSource::Result);
    add(fields,"csv.files","samples.csv;summary.csv;metadata.csv",MetadataSource::Result);
    add(fields,"study.id",context.studyId,MetadataSource::UserProvided);
    add(fields,"experiment.type",kind,MetadataSource::Result);
    add(fields,"protocol.version",std::string(kExperimentalProtocolVersion),MetadataSource::Result,
        "Methodology contract used by comparison/scaling APIs; CSV schema is separately versioned");
    add(fields,"input.width",integer(input.width),MetadataSource::Result);
    add(fields,"input.height",integer(input.height),MetadataSource::Result);
    add(fields,"input.initial_alive_count",integer(input.aliveCount),MetadataSource::Result);
    add(fields,"input.fingerprint",export_detail::fingerprint(input.fingerprint),MetadataSource::Result);
    const bool rows=input.generated && input.generated->generatorVersion==input::kRowGeneratorVersion;
    add(fields,"input.fingerprint_algorithm",rows?"sum-of-row-fnv1a64-of-final-board-v1":
        "fnv1a64-dimensions-le64-row-major-v1",MetadataSource::Result);
    if (input.generated) {
        add(fields,"input.origin","generator",MetadataSource::Result);
        add(fields,"input.seed",integer(input.generated->seed),MetadataSource::Result);
        add(fields,"input.requested_density_per_10000",integer(input.generated->requestedDensity),MetadataSource::Result);
        add(fields,"input.observed_density_fraction",number(input.generated->observedDensity),MetadataSource::Result);
        add(fields,"input.generator_version",input.generated->generatorVersion,MetadataSource::Result);
        unavailable(fields,"input.pattern_name","Not applicable to generated input");
        if (context.patternName) throw std::invalid_argument("Generated input cannot be labelled as a loaded pattern");
    } else {
        if (context.patternName) {
            add(fields,"input.origin","pattern",MetadataSource::UserProvided,"Caller-supplied provenance; InputData does not retain a filename");
            add(fields,"input.pattern_name",*context.patternName,MetadataSource::UserProvided);
        } else {
            unavailable(fields,"input.origin","InputData provenance not retained; caller did not supply a pattern name");
            unavailable(fields,"input.pattern_name","Not supplied by caller");
        }
        for (const char* key : {"input.seed","input.requested_density_per_10000","input.observed_density_fraction","input.generator_version"})
            unavailable(fields,key,"Not available for an existing InputData");
    }
    add(fields,"execution.sample_order_location","samples.csv:execution_order,round,position,configuration_id",MetadataSource::Result);
    add(fields,"units.elapsed_time","milliseconds_per_generation_batch",MetadataSource::Result);
    add(fields,"statistics.stddev_definition","population (divisor N)",MetadataSource::Result);
    return metadata;
}
void executionFields(ExperimentMetadata& metadata, int generations, int warmups, int repetitions,
                     std::size_t completed, std::size_t samples, std::string threads, std::string order) {
    auto& fields=metadata.fields;
    add(fields,"execution.generations",integer(generations),MetadataSource::Result);
    add(fields,"execution.warmups_per_configuration",integer(warmups),MetadataSource::Result);
    add(fields,"execution.repetitions",integer(repetitions),MetadataSource::Result);
    add(fields,"execution.completed_warmup_runs",integer(completed),MetadataSource::Result);
    add(fields,"execution.measured_samples",integer(samples),MetadataSource::Result);
    add(fields,"execution.requested_threads",std::move(threads),MetadataSource::Result,"Semicolon-separated list, preserving requested order");
    add(fields,"execution.order_policy",std::move(order),MetadataSource::Result);
}
}

std::string_view metadataSourceName(MetadataSource source) {
    switch(source) {
        case MetadataSource::RuntimeObserved: return "runtime_observed";
        case MetadataSource::BuildCaptured: return "build_captured";
        case MetadataSource::Result: return "result";
        case MetadataSource::UserProvided: return "user";
        case MetadataSource::Unavailable: return "unavailable";
    }
    throw std::invalid_argument("Unknown metadata source");
}
ExperimentContext captureExperimentContext(const MetadataOptions& options) {
    if (options.studyId.empty()) throw std::invalid_argument("Study identifier must not be empty");
    export_detail::validateUtf8(options.studyId);
    ExperimentContext context{options.studyId,options.patternName,{}};
    auto& fields=context.fields;
    add(fields,"execution.context_captured_at_utc",timestamp(),MetadataSource::RuntimeObserved,
        "Snapshot timestamp; capture immediately before execution, not during export");
    unavailable(fields,"execution.internal_start_at_utc","Existing runners do not instrument wall-clock start; snapshot timestamp is separate");
#if defined(__unix__) || defined(__APPLE__)
    struct utsname system{};
    if (uname(&system)==0) {
        add(fields,"os.name",system.sysname,MetadataSource::RuntimeObserved,"uname");
        add(fields,"os.kernel_release",system.release,MetadataSource::RuntimeObserved,"uname");
        add(fields,"os.kernel_version",system.version,MetadataSource::RuntimeObserved,"uname");
    } else {
        for (const char* key : {"os.name","os.kernel_release","os.kernel_version"}) unavailable(fields,key,"uname failed");
    }
#else
    for (const char* key : {"os.name","os.kernel_release","os.kernel_version"}) unavailable(fields,key,"Runtime OS probe unavailable on this platform");
#endif
    buildFields(fields);
#ifdef _OPENMP
    add(fields,"openmp.specification_date",integer(_OPENMP),MetadataSource::BuildCaptured,"Compiler _OPENMP macro; NOT the runtime library version");
#else
    unavailable(fields,"openmp.specification_date","Compiler _OPENMP macro unavailable");
#endif
    unavailable(fields,"openmp.runtime_version","Standard OpenMP API does not expose the loaded runtime library version");
    const int processors=omp_get_num_procs();
    if (processors>0) add(fields,"hardware.logical_processors_visible",integer(processors),MetadataSource::RuntimeObserved,
                          "omp_get_num_procs; available logical processors, not physical cores");
    else unavailable(fields,"hardware.logical_processors_visible","OpenMP returned no positive processor count");
    add(fields,"openmp.context_max_threads",integer(omp_get_max_threads()),MetadataSource::RuntimeObserved);
    add(fields,"openmp.context_dynamic",integer(omp_get_dynamic()),MetadataSource::RuntimeObserved);
    add(fields,"openmp.context_thread_limit",integer(omp_get_thread_limit()),MetadataSource::RuntimeObserved);
    for (const char* name : {"OMP_NUM_THREADS","OMP_DYNAMIC","OMP_THREAD_LIMIT","OMP_PROC_BIND","OMP_PLACES",
                            "OMP_SCHEDULE","OMP_WAIT_POLICY","OMP_MAX_ACTIVE_LEVELS","OMP_STACKSIZE","OMP_DISPLAY_ENV",
                            "GOMP_CPU_AFFINITY","KMP_AFFINITY","CUDA_VISIBLE_DEVICES","CUDA_LAUNCH_BLOCKING"}) {
        if (const char* value=std::getenv(name)) add(fields,std::string("environment.")+name,value,MetadataSource::RuntimeObserved);
        else unavailable(fields,std::string("environment.")+name,"Environment variable is unset");
    }
    std::set<std::string> keys;
    for (const auto& [key,value] : options.userFields) {
        if (key.empty() || !keys.insert(key).second) throw std::invalid_argument("Empty or duplicate user metadata key");
        export_detail::validateUtf8(key); export_detail::validateUtf8(value);
        add(fields,"user."+key,value,MetadataSource::UserProvided);
    }
    return context;
}
namespace {
void studyFields(ExperimentMetadata& metadata,const ExperimentalStudy& study,const ExperimentInputIdentity& input) {
    validateStudy(study);
    const bool hasCUDA=std::any_of(study.configurations.begin(),study.configurations.end(),[](const auto& c){return c.engine==Engine::CUDA;});
    const bool hasHybrid=std::any_of(study.configurations.begin(),study.configurations.end(),[](const auto& c){return c.isHybrid();});
    for(auto& field:metadata.fields) {
        if(field.key=="csv.schema_version") field.value=hasHybrid?"4":hasCUDA?"3":"2";
        if(field.key=="protocol.version") field.value=hasHybrid?"conway-experimental-v4":hasCUDA?"conway-experimental-v3":"conway-experimental-v2";
    }
    auto& f=metadata.fields;
    auto put=[&](std::string key,std::string value) {add(f,std::move(key),std::move(value),MetadataSource::Result);};
    if(hasCUDA) {
        put("timing.cuda_scope","host steady_clock resident batch including enqueue/events/final stream synchronization; excludes setup, snapshot, equivalence and presentation");
        put("timing.cuda_device_scope","events on the backend stream around the batch, including population clears and possible enqueue gaps; not pure kernel time or occupancy");
        put("timing.cuda_auxiliary_scope","prepare, final snapshot, total operation through checked cleanup; total is measured, not a sum; hardware queries and equivalence excluded");
        put("cuda.warmup_policy","fresh generation-zero backend per local warmup/sample; no snapshots per generation");
        put("memory.estimated_device_payload_bytes",integer(study.estimatedDeviceBytes));
#ifdef CONWAY_CAPTURED_BUILD_INFO
        if(!build_info::command_cuda.empty())add(f,"build.command.cuda",std::string(build_info::command_cuda),MetadataSource::BuildCaptured,"Controlled CMake build-step snapshot");
        else unavailable(f,"build.command.cuda","No CUDA compile command in controlled snapshot");
#else
        unavailable(f,"build.command.cuda","No controlled CMake build snapshot");
#endif
        for(std::size_t i=0;i<study.samples.size();++i)if(study.samples[i].cuda) {
            const auto& m=*study.samples[i].cuda;const auto prefix="cuda.sample."+integer(i)+".";
            put(prefix+"device_name",m.deviceName);put(prefix+"device_index",integer(m.device));
            put(prefix+"compute_capability",integer(m.major)+"."+integer(m.minor));
            put(prefix+"total_memory_bytes",integer(m.totalMemoryBytes));
            put(prefix+"runtime_version",integer(m.runtimeVersion));put(prefix+"driver_api_version",integer(m.driverApiVersion));
            put(prefix+"nvcc_version",m.nvccVersion);
        }
    }
    put("execution.order_policy",study.rotateRight?"rotate_right":"rotate_left");
    put("execution.generations",integer(study.generations));
    put("execution.warmups",integer(study.warmups));
    put("execution.repetitions",integer(study.repetitions));
    put("execution.completed_warmup_runs",integer(study.completedWarmupRuns));
    put("execution.measured_samples",integer(study.samples.size()));
    put("memory.estimated_peak_payload_bytes",integer(study.estimatedPeakBytes));
    put("memory.max_payload_bytes",integer(study.maxMemoryBytes));
    put("execution.complete",study.complete?"true":"false");
    put("execution.cleanup_confirmed",study.cleanupConfirmed?"true":"false");
    put("execution.diagnostic",study.diagnostic);
    const bool distributed = !study.distributedRanks.empty();
    put("execution.warmup_policy",distributed?
        "per engine before measured rounds; same G0 and full equivalence for every attempt":
        "local: per configuration before rounds; MPI: per new session before each sample; full equivalence for every warmup");
    put("timing.local_scope","steady_clock batch including team observation; excludes construction, input, equivalence and presentation");
    put("timing.mpi_scope",distributed?
        "max rank steady_clock batch including computation, halos and final population reduction; excludes batch validation, initial barrier, timing reduction and IPC":
        "max rank MPI_Wtime batch; preparation barrier excluded; steps including halos/reductions and final barrier included; timing reduction/IPC excluded");
    if (study.sequentialEstimate) {
        const auto& estimate=*study.sequentialEstimate;
        put("sequential.estimated","true");
        put("sequential.estimated_ms",export_detail::number(estimate.milliseconds));
        put("sequential.reference_side",integer(estimate.referenceSide));
        put("sequential.reference_generations",integer(estimate.referenceGenerations));
        put("sequential.reference_ms",export_detail::number(estimate.referenceMs));
        put("sequential.estimate_method","first generations measured on the reference board, later ones charged at its last measured cost, scaled by cells; not a measurement of this board");
        put("equivalence.method","same initial population, final population and row checksum in every attempt; no sequential oracle");
    }
    if (study.packedSequentialMs) {
        put("cluster.cell_kernel","bit-packed, 64 cells per operation; the sequential engine uses one byte per cell");
        put("sequential.packed_ms",export_detail::number(*study.packedSequentialMs));
        put("sequential.packed_method",study.sequentialEstimate?"one thread with the cluster kernel on rows of this width, scaled by cells and generations":
            "one thread with the cluster kernel on this board");
    }
    if (distributed) {
        put("mpi.topology","distributed");
        put("memory.estimated_server_payload_bytes",integer(study.estimatedServerBytes));
        put("memory.estimated_max_remote_payload_bytes",integer(study.estimatedRemoteBytes));
        put("execution.cleanup_scope","attempts do not own the persistent MPI group");
        put("mpi.lifecycle","confirmed persistent group reused; connection and group closure outside the experiment");
        put("mpi.processes",integer(study.distributedRanks.size()));
        put("timing.mpi_auxiliary_scope","load_ms: distribute and restore G0; snapshot_ms: pack and gather final rows; batch_request_ms: entire local request including IPC; not additive");
        put("memory.cluster_budget_source",std::getenv("CONWAY_CLUSTER_BENCH_MEM_MIB")?"CONWAY_CLUSTER_BENCH_MEM_MIB":"default");
        if (!study.diagnosticsLog.empty()) put("cluster.diagnostics_log",study.diagnosticsLog);
        put("cluster.rank_timings",std::any_of(study.samples.begin(),study.samples.end(),
            [](const auto& s){return !s.rankTimings.empty();})?"ranks.csv":"unavailable");
        for (std::size_t rank=0; rank<study.distributedRanks.size(); ++rank) {
            const auto& member=study.distributedRanks[rank];
            const auto prefix="mpi.rank."+integer(rank)+".";
            put(prefix+"role",rank==0?"server":"client");
            if (member.hostname.empty()) unavailable(f,prefix+"hostname","Hostname not announced");
            else put(prefix+"hostname",member.hostname);
            if (member.ip.empty()) unavailable(f,prefix+"announced_ip","IP not announced");
            else put(prefix+"announced_ip",member.ip);
            if (member.threads>0) put(prefix+"threads",integer(member.threads));
        }
        std::size_t threads=0;
        for (const auto& member : study.distributedRanks) threads+=static_cast<std::size_t>(std::max(0,member.threads));
        if (threads) {
            put("cluster.total_threads",integer(threads));
            put("cluster.efficiency_basis",study.packedSequentialMs?
                "sequential.packed_ms over cluster median, divided by the total threads of all nodes; summary resources count processes":
                "speedup divided by the total threads of all nodes; summary resources count processes");
        }
    } else {
        put("timing.mpi_auxiliary_scope","client wall durations: startup, load, batch request, snapshot, close; not additive decomposition");
        put("mpi.lifecycle","one new session per MPI turn; reload generation zero before every warmup/sample; confirmed close before next participant; no retries");
        put("mpi.launcher",study.mpiOptions.launcher); put("mpi.worker",study.mpiOptions.worker);
        put("mpi.wire_version",integer(mpi::wire::version));
        put("mpi.worker_operation_deadline_ms","30000");
        put("mpi.startup_timeout_ms",integer(study.mpiOptions.startupTimeout.count()));
        put("mpi.operation_timeout_ms",integer(study.mpiOptions.operationTimeout.count()));
        put("mpi.close_timeout_ms",integer(study.mpiOptions.closeTimeout.count()));
        for(std::size_t i=0;i<study.mpiOptions.launcherArguments.size();++i)
            put("mpi.launcher_argument."+integer(i),study.mpiOptions.launcherArguments[i]);
    }
    for(std::size_t i=0;i<study.configurations.size();++i) {
        const auto& c=study.configurations[i]; auto prefix="configuration."+integer(i)+".";
        put(prefix+"id",configurationName(c,distributed));
        if(c.engine==Engine::CUDA) {
            put(prefix+"block_x",integer(c.cudaBlock->x));put(prefix+"block_y",integer(c.cudaBlock->y));
            put(prefix+"efficiency","not_applicable_cuda");
        }
        if(c.engine==Engine::MPI) {
            put(prefix+"processes",integer(*c.requestedProcesses));
            put(prefix+"empty_ranks",integer(*c.requestedProcesses>input.height?*c.requestedProcesses-input.height:0));
            put(prefix+"partition",distributed?
                "contiguous rows proportional to node capacity (equal with CONWAY_CLUSTER_BALANCE=0), re-split after warm-ups; rank 0 computes; rows per sample in ranks.csv":
                "contiguous balanced rows; remainder assigned to lowest ranks; rank 0 computes");
        }
        if(c.isHybrid()) put(prefix+"threads_per_rank",integer(*c.requestedThreads));
    }
    for(std::size_t i=0;i<study.sessions.size();++i) {
        const auto& session=study.sessions[i]; const auto prefix="session."+integer(i)+".";
        put(prefix+"configuration",integer(session.configurationIndex)); put(prefix+"round",integer(session.round));
        put(prefix+"declared_localhost_slots",integer(session.declaredSlots));
        put(prefix+"startup_ms",export_detail::number(session.startupMs));
        put(prefix+"close_ms",export_detail::number(session.closeMs));
        put(prefix+"warmups",integer(session.completedWarmups));
        put(prefix+"runtime",session.runtime); put(prefix+"diagnostic",session.diagnostic);
        put(prefix+"cleanup_confirmed",session.cleanupConfirmed?"true":"false");
    }
}
}
ExperimentMetadata describeExperiment(const ExperimentContext& context, const ExperimentResult& result) {
    auto metadata=base(context,"comparison",result.input);
    if(result.study) {studyFields(metadata,*result.study,result.input); return metadata;}
    std::string order;
    switch(result.config.order) {
        case MeasurementOrder::AlternatingSequentialFirst: order="alternating_sequential_first"; break;
        case MeasurementOrder::AlternatingOpenMPFirst: order="alternating_openmp_first"; break;
        default: throw std::invalid_argument("Unknown comparison order");
    }
    executionFields(metadata,result.config.generations,result.config.warmups,result.config.repetitions,
                    result.completedWarmupRuns,result.samples.size(),integer(result.config.requestedThreads),order);
    return metadata;
}
ExperimentMetadata describeExperiment(const ExperimentContext& context, const ScalingResult& result) {
    auto metadata=base(context,"scaling",result.input);
    if(result.study) {studyFields(metadata,*result.study,result.input); return metadata;}
    std::string threads,order;
    for (auto value : result.config.requestedThreads) { if(!threads.empty()) threads+=';'; threads+=integer(value); }
    switch(result.config.order) {
        case ScalingOrder::RotateLeft: order="rotate_left"; break;
        case ScalingOrder::RotateRight: order="rotate_right"; break;
        default: throw std::invalid_argument("Unknown scaling order");
    }
    executionFields(metadata,result.config.generations,result.config.warmups,result.config.repetitions,
                    result.completedWarmupRuns,result.samples.size(),threads,order);
    add(metadata.fields,"memory.estimated_peak_payload_bytes",integer(result.estimatedPeakBytes),MetadataSource::Result);
    add(metadata.fields,"memory.max_payload_bytes",integer(result.config.maxMemoryBytes),MetadataSource::Result);
    return metadata;
}
}
