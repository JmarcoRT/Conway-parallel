#include "app/experiments/experiment_csv.hpp"
#include "experiment_export_detail.hpp"

#include <algorithm>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>

namespace conway::app {
namespace {
using export_detail::integer;
using export_detail::number;
using Row=std::vector<std::string>;
std::string boolean(bool value) { return value ? "true" : "false"; }
std::string optionalInt(std::optional<int> value) { return value ? integer(*value) : ""; }
std::string optionalDouble(std::optional<double> value) { return value ? number(*value) : ""; }

void row(std::ostream& output,const Row& values) {
    bool first=true;
    for (const auto& value : values) {
        export_detail::validateUtf8(value);
        if (!first) output.put(',');
        first=false;
        if (value.find_first_of(",\"\r\n") == std::string::npos) output << value;
        else {
            output.put('"');
            for(char c : value) { if(c=='"') output.put('"'); output.put(c); }
            output.put('"');
        }
    }
    output << "\r\n";
    if (!output) throw std::ios_base::failure("Failed to write experimental CSV");
}
void validateMetadata(const ExperimentMetadata& metadata) {
    if(metadata.studyId.empty()) throw std::invalid_argument("Empty study identifier");
    export_detail::validateUtf8(metadata.studyId);
    std::set<std::string> keys;
    for(const auto& field : metadata.fields) {
        if(field.key.empty() || !keys.insert(field.key).second)
            throw std::invalid_argument("Empty or duplicate metadata key");
        (void)metadataSourceName(field.source);
        if((field.source==MetadataSource::Unavailable) != !field.value.has_value()
           || (!field.value && field.detail.empty()))
            throw std::invalid_argument("Metadata availability/source is inconsistent");
        export_detail::validateUtf8(field.key); export_detail::validateUtf8(field.detail);
        if(field.value) export_detail::validateUtf8(*field.value);
    }
}
void validateStatistics(const std::optional<BenchmarkStatistics>& stats) {
    if(!stats) return;
    for(double value : {stats->minimumMs,stats->maximumMs,stats->meanMs,stats->medianMs,stats->populationStddevMs})
        if(!std::isfinite(value) || value<0) throw std::invalid_argument("Malformed stored statistics");
}
void validateSummary(const ExperimentSummary& summary,bool equivalent,bool valid,
                     std::optional<int> minimum,std::optional<int> maximum) {
    validateStatistics(summary.sequentialStatistics); validateStatistics(summary.openMPStatistics);
    if(summary.equivalent != equivalent || (summary.validForComparison && !valid))
        throw std::invalid_argument("Stored summary contradicts observations");
    const bool stable=minimum && maximum && *minimum>0 && minimum==maximum;
    if(summary.minEffectiveThreads!=minimum || summary.maxEffectiveThreads!=maximum
       || summary.effectiveThreadCountStable!=stable)
        throw std::invalid_argument("Stored team summary contradicts observations");
    if(summary.speedup && (!summary.equivalent || !summary.validForComparison
        || !summary.sequentialStatistics || !summary.openMPStatistics
        || summary.sequentialStatistics->medianMs<=0 || summary.openMPStatistics->medianMs<=0
        || !std::isfinite(*summary.speedup) || *summary.speedup<=0))
        throw std::invalid_argument("Stored speedup contradicts comparison validity");
    if(summary.efficiency && (!summary.speedup || !summary.effectiveThreadCountStable
        || !summary.minEffectiveThreads || *summary.minEffectiveThreads<=0
        || !summary.maxEffectiveThreads || summary.minEffectiveThreads!=summary.maxEffectiveThreads
        || !std::isfinite(*summary.efficiency) || *summary.efficiency<=0))
        throw std::invalid_argument("Stored efficiency contradicts team validity");
}
std::string invalidReason(const ExperimentSample& sample) {
    if(!std::isfinite(sample.measurement.elapsedMs)) return "non_finite_time";
    if(sample.measurement.elapsedMs<0) return "negative_time";
    if(!sample.measurement.equivalent) return "non_equivalent";
    if(!sample.validForComparison()) return "invalid_execution_metadata";
    return "";
}
std::string speedupStatus(const ExperimentSummary& summary) {
    if(!summary.equivalent) return "non_equivalent";
    if(!summary.validForComparison) return "invalid_comparison";
    if(!summary.sequentialStatistics || !summary.openMPStatistics) return "statistics_unavailable";
    if(summary.sequentialStatistics->medianMs<=0 || summary.openMPStatistics->medianMs<=0)
        return "insufficient_clock_resolution";
    return summary.speedup ? "available" : "unrepresentable_or_unavailable";
}
std::string efficiencyStatus(const ExperimentSummary& summary) {
    if(!summary.speedup) return "speedup_unavailable:"+speedupStatus(summary);
    if(!summary.minEffectiveThreads || !summary.maxEffectiveThreads || *summary.minEffectiveThreads<=0)
        return "invalid_effective_threads";
    if(!summary.effectiveThreadCountStable) return "variable_effective_threads";
    return summary.efficiency ? "available" : "unrepresentable_or_unavailable";
}
void headers(std::ostream& samples,std::ostream& summary,std::ostream& metadata) {
    row(samples,{"schema_version","study_id","experiment_type","configuration_id","engine","requested_threads",
        "effective_threads_min","effective_threads_max","repetition","round","position","execution_order",
        "sequential_reference_sample","generations","elapsed_ms","elapsed_ms_status","equivalent","valid","invalid_reason"});
    row(summary,{"schema_version","study_id","experiment_type","configuration_id","engine","requested_threads",
        "effective_threads_min","effective_threads_max","sample_count","min_ms","max_ms","mean_ms","median_ms",
        "stddev_population_ms","statistics_status","speedup","speedup_status","efficiency","efficiency_status",
        "equivalent","valid","invalid_reason"});
    row(metadata,{"study_id","key","value","source","detail"});
}
void sampleRow(std::ostream& output,const ExperimentMetadata& metadata,const ExperimentSample& sample,
               std::size_t reference,bool valid,std::string reason) {
    const auto& observation=sample.measurement;
    row(output,{"1",metadata.studyId,metadata.experimentType,export_detail::configurationId(observation.requestedThreads),
        observation.engine==Engine::Sequential ? "sequential" : "openmp",optionalInt(observation.requestedThreads),
        integer(observation.minEffectiveThreads),integer(observation.maxEffectiveThreads),integer(observation.repetitionIndex),
        integer(sample.roundIndex),integer(sample.positionInRound),integer(sample.executionIndex),integer(reference),
        integer(observation.generations),number(observation.elapsedMs),
        !std::isfinite(observation.elapsedMs) ? "non_finite" : observation.elapsedMs<0 ? "negative" : "valid",
        boolean(observation.equivalent),boolean(valid),std::move(reason)});
}
void summaryRow(std::ostream& output,const ExperimentMetadata& metadata,std::optional<int> threads,
                std::optional<int> minimum,std::optional<int> maximum,std::size_t count,
                const std::optional<BenchmarkStatistics>& stats,bool equivalent,bool valid,
                const ExperimentSummary* comparison) {
    row(output,{"1",metadata.studyId,metadata.experimentType,export_detail::configurationId(threads),
        threads ? "openmp" : "sequential",optionalInt(threads),optionalInt(minimum),optionalInt(maximum),integer(count),
        stats ? number(stats->minimumMs) : "", stats ? number(stats->maximumMs) : "",
        stats ? number(stats->meanMs) : "", stats ? number(stats->medianMs) : "",
        stats ? number(stats->populationStddevMs) : "",stats ? "available" : "unavailable_in_result",
        comparison ? optionalDouble(comparison->speedup) : "",comparison ? speedupStatus(*comparison) : "not_applicable",
        comparison ? optionalDouble(comparison->efficiency) : "",comparison ? efficiencyStatus(*comparison) : "not_applicable",
        boolean(equivalent),boolean(valid),!equivalent ? "non_equivalent" : !valid ? "invalid_observation_or_comparison" : ""});
}
void metadataRows(std::ostream& output,const ExperimentMetadata& metadata) {
    for(const auto& field : metadata.fields)
        row(output,{metadata.studyId,field.key,field.value.value_or(""),std::string(metadataSourceName(field.source)),field.detail});
}
void finish(std::ostream& a,std::ostream& b,std::ostream& c) {
    a.flush(); b.flush(); c.flush();
    if(!a || !b || !c) throw std::ios_base::failure("Failed to flush experimental CSV");
}
struct SeriesState {
    bool equivalent{true},valid{true};
    std::size_t count{0};
    std::optional<int> minimum,maximum;
    void observe(const ExperimentSample& sample) {
        equivalent=equivalent && sample.measurement.equivalent;
        valid=valid && sample.validForComparison();
        ++count;
        minimum=minimum ? std::min(*minimum,sample.measurement.minEffectiveThreads) : sample.measurement.minEffectiveThreads;
        maximum=maximum ? std::max(*maximum,sample.measurement.maxEffectiveThreads) : sample.measurement.maxEffectiveThreads;
    }
};
std::vector<std::size_t> validateResult(const ExperimentResult& result) {
    if(result.study) {
        validateStudy(*result.study);
        if(std::any_of(result.study->configurations.begin(),result.study->configurations.end(),[](const auto& c){return c.engine==Engine::CUDA;}) &&
           (result.study->width!=result.input.width || result.study->height!=result.input.height))
            throw std::invalid_argument("CUDA study dimensions contradict input identity");
        if(result.config.participants!=result.study->configurations || result.config.rotateRight!=result.study->rotateRight || result.config.generations!=result.study->generations ||
           result.config.warmups!=result.study->warmups || result.config.repetitions!=result.study->repetitions ||
           result.completedWarmupRuns!=result.study->completedWarmupRuns)
            throw std::invalid_argument("Comparison configuration contradicts study");
        return {};
    }
    const auto& config=result.config;
    if(config.generations<=0 || config.warmups<0 || config.repetitions<=0 || config.requestedThreads<=0
       || (config.order!=MeasurementOrder::AlternatingSequentialFirst && config.order!=MeasurementOrder::AlternatingOpenMPFirst))
        throw std::invalid_argument("Malformed comparison configuration");
    const auto repetitions=static_cast<std::size_t>(config.repetitions);
    if(repetitions>std::numeric_limits<std::size_t>::max()/2 || result.samples.size()!=repetitions*2
       || result.completedWarmupRuns!=static_cast<std::size_t>(config.warmups)*2)
        throw std::invalid_argument("Malformed comparison sample/warmup count");
    std::vector<std::size_t> references(repetitions,std::numeric_limits<std::size_t>::max());
    SeriesState sequential,parallel;
    for(std::size_t index=0; index<result.samples.size(); ++index) {
        const auto& sample=result.samples[index];
        const auto& measured=sample.measurement;
        if(sample.roundIndex<0 || static_cast<std::size_t>(sample.roundIndex)>=repetitions
           || measured.repetitionIndex!=sample.roundIndex || measured.generations!=config.generations
           || sample.positionInRound!=static_cast<int>(index%2) || static_cast<std::size_t>(sample.roundIndex)!=index/2
           || sample.executionIndex!=1+result.completedWarmupRuns+index)
            throw std::invalid_argument("Malformed comparison sample audit");
        if(measured.engine==Engine::Sequential && !measured.requestedThreads) {
            auto& reference=references[static_cast<std::size_t>(sample.roundIndex)];
            if(reference!=std::numeric_limits<std::size_t>::max()) throw std::invalid_argument("Duplicate Sequential sample");
            reference=index; sequential.observe(sample);
        } else if(measured.engine==Engine::OpenMP && measured.requestedThreads==config.requestedThreads) parallel.observe(sample);
        else throw std::invalid_argument("Malformed engine/request in comparison");
    }
    if(sequential.count!=repetitions || parallel.count!=repetitions
       || std::find(references.begin(),references.end(),std::numeric_limits<std::size_t>::max())!=references.end())
        throw std::invalid_argument("Incomplete comparison series");
    validateSummary(result.summary,sequential.equivalent && parallel.equivalent,sequential.valid && parallel.valid,
                    parallel.minimum,parallel.maximum);
    return references;
}
void validateResult(const ScalingResult& result) {
    if(result.study) {
        validateStudy(*result.study);
        if(std::any_of(result.study->configurations.begin(),result.study->configurations.end(),[](const auto& c){return c.engine==Engine::CUDA;}) &&
           (result.study->width!=result.input.width || result.study->height!=result.input.height))
            throw std::invalid_argument("CUDA study dimensions contradict input identity");
        std::vector<ExecutionConfiguration> configurations{{Engine::Sequential,{},{}}};
        if(result.config.parallelEngine==Engine::CUDA)for(auto block:result.config.cudaBlocks)configurations.push_back({Engine::CUDA,{},{},block});
        else for(auto processes:result.config.requestedProcesses) {
            if(processes<1 || processes>1024) throw std::invalid_argument("Invalid MPI scaling configuration");
            configurations.push_back({Engine::MPI,{},static_cast<int>(processes)});
        }
        if((result.config.parallelEngine!=Engine::MPI && result.config.parallelEngine!=Engine::CUDA) || configurations!=result.study->configurations ||
           (result.config.order==ScalingOrder::RotateRight)!=result.study->rotateRight ||
           result.config.generations!=result.study->generations || result.config.warmups!=result.study->warmups ||
           result.config.repetitions!=result.study->repetitions || result.completedWarmupRuns!=result.study->completedWarmupRuns)
            throw std::invalid_argument("Scaling configuration contradicts study");
        return;
    }
    const auto& config=result.config;
    if(config.generations<=0 || config.warmups<0 || config.repetitions<=0 || config.requestedThreads.empty()
       || (config.order!=ScalingOrder::RotateLeft && config.order!=ScalingOrder::RotateRight)
       || result.summary.points.size()!=config.requestedThreads.size())
        throw std::invalid_argument("Malformed scaling configuration/summary");
    std::set<std::int64_t> requests;
    for(auto value : config.requestedThreads)
        if(value<=0 || value>std::numeric_limits<int>::max() || !requests.insert(value).second)
            throw std::invalid_argument("Malformed scaling thread list");
    const auto count=config.requestedThreads.size()+1;
    const auto repetitions=static_cast<std::size_t>(config.repetitions);
    if(repetitions>std::numeric_limits<std::size_t>::max()/count || result.samples.size()!=count*repetitions
       || static_cast<std::size_t>(config.warmups)>std::numeric_limits<std::size_t>::max()/count
       || result.completedWarmupRuns!=count*static_cast<std::size_t>(config.warmups))
        throw std::invalid_argument("Malformed scaling sample/warmup count");
    std::vector<SeriesState> states(count);
    std::vector<bool> seen(count,false);
    for(std::size_t index=0; index<result.samples.size(); ++index) {
        const auto& sample=result.samples[index];
        const auto& execution=sample.execution;
        const auto& measured=execution.measurement;
        if(index%count==0) std::fill(seen.begin(),seen.end(),false);
        if(sample.configurationIndex>=count || seen[sample.configurationIndex]
           || execution.roundIndex<0 || static_cast<std::size_t>(execution.roundIndex)!=index/count
           || execution.positionInRound<0 || static_cast<std::size_t>(execution.positionInRound)!=index%count
           || measured.repetitionIndex!=execution.roundIndex || measured.generations!=config.generations
           || execution.executionIndex!=1+result.completedWarmupRuns+index
           || sample.sequentialReferenceIndex>=result.samples.size())
            throw std::invalid_argument("Malformed scaling sample audit");
        seen[sample.configurationIndex]=true;
        const auto& reference=result.samples[sample.sequentialReferenceIndex];
        if(reference.configurationIndex!=0 || reference.execution.roundIndex!=execution.roundIndex)
            throw std::invalid_argument("Malformed shared reference index");
        const auto request=sample.configurationIndex
            ? std::optional<int>{static_cast<int>(config.requestedThreads[sample.configurationIndex-1])} : std::nullopt;
        if(measured.engine!=(sample.configurationIndex ? Engine::OpenMP : Engine::Sequential) || measured.requestedThreads!=request)
            throw std::invalid_argument("Malformed scaling engine/request");
        states[sample.configurationIndex].observe(execution);
    }
    bool equivalent=true,valid=true;
    for(std::size_t index=1; index<count; ++index) {
        const auto& point=result.summary.points[index-1];
        if(point.requestedThreads!=config.requestedThreads[index-1]) throw std::invalid_argument("Scaling summary request mismatch");
        validateSummary(point.summary,states[0].equivalent && states[index].equivalent,states[0].valid && states[index].valid,
                        states[index].minimum,states[index].maximum);
        equivalent=equivalent && point.summary.equivalent;
        valid=valid && point.summary.validForComparison;
    }
    validateStatistics(result.summary.sequentialStatistics);
    if(result.summary.equivalent!=equivalent || (result.summary.validForComparison && !valid))
        throw std::invalid_argument("Scaling aggregate summary contradicts observations");
}
std::string studySpeedupStatus(const ExperimentalStudy& study,const StudySummary& summary) {
    if(study.configurations[summary.configurationIndex].engine==Engine::Sequential) return "not_applicable";
    if(!study.cleanupConfirmed) return "cleanup_unconfirmed";
    if(!study.complete) return "incomplete_study";
    if(!summary.equivalent) return "non_equivalent";
    if(!summary.valid) return "invalid_observations_or_reference";
    if(std::none_of(study.configurations.begin(),study.configurations.end(),[](const auto& c){return c.engine==Engine::Sequential;}))
        return "no_sequential_participant";
    return summary.speedup?"available":"zero_median_or_unrepresentable";
}
std::string rankThreadCounts(const std::vector<mpi::RankThreads>& observed) {
    std::string counts;
    for(std::size_t rank=0;rank<observed.size();++rank) {
        const auto& threads=observed[rank];
        if(rank>0) counts+=" ";
        counts+=integer(rank)+"="+integer(threads.minimum);
        if(threads.maximum!=threads.minimum) counts+="-"+integer(threads.maximum);
    }
    return counts;
}
void serializeStudy(const ExperimentalStudy& study,const ExperimentMetadata& metadata,
                    std::ostream& samples,std::ostream& summary,std::ostream& meta) {
    validateStudy(study);
    const bool hasCUDA=std::any_of(study.configurations.begin(),study.configurations.end(),[](const auto& c){return c.engine==Engine::CUDA;});
    const bool hasHybrid=std::any_of(study.configurations.begin(),study.configurations.end(),[](const auto& c){return c.isHybrid();});
    const std::string schema=hasHybrid?"4":hasCUDA?"3":"2";
    const bool includeCudaColumns=hasCUDA || hasHybrid;
    auto engineName=[](const ExecutionConfiguration& c) {
        if(c.isHybrid()) return "mpi_openmp";
        return c.engine==Engine::CUDA?"cuda":c.engine==Engine::MPI?"mpi":c.engine==Engine::OpenMP?"openmp":"sequential";
    };
    const bool distributed = !study.distributedRanks.empty();
    auto scope=[distributed](Engine engine){return engine==Engine::CUDA?"cuda_resident_batch_wall":
        engine==Engine::MPI?(distributed?"mpi_distributed_rank_max_batch":"mpi_rank_max_batch"):"local_batch";};
    Row sampleHeader{"schema_version","study_id","experiment_type","configuration_id","engine","requested_threads",
        "requested_processes","effective_threads_min","effective_threads_max","observed_processes",
        "round","position","execution_order","sequential_reference_sample","generations","elapsed_ms",
        "timing_scope","session_index","load_ms","batch_request_ms","snapshot_ms","warmups_in_session","equivalent","valid","study_complete","cleanup_confirmed","session_cleanup_confirmed"};
    if(includeCudaColumns)for(const auto* key:{"cuda_block_x","cuda_block_y","cuda_device_ms","cuda_prepare_ms","cuda_snapshot_ms","cuda_total_operation_ms","cuda_grid_x","cuda_grid_y","cuda_cleanup_confirmed"})sampleHeader.push_back(key);
    if(hasHybrid) sampleHeader.push_back("effective_threads_by_rank");
    row(samples,sampleHeader);
    Row summaryHeader{"schema_version","study_id","experiment_type","configuration_id","engine","requested_threads","requested_processes","timing_scope","sample_count","min_ms","max_ms",
        "mean_ms","median_ms","stddev_population_ms","resources_min","resources_max","speedup","efficiency","equivalent","valid","speedup_status","efficiency_status","study_complete","cleanup_confirmed","diagnostic"};
    if(includeCudaColumns) {summaryHeader.push_back("cuda_block_x");summaryHeader.push_back("cuda_block_y");}
    if(hasHybrid) summaryHeader.push_back("effective_threads_by_rank");
    row(summary,summaryHeader);
    row(meta,{"study_id","key","value","source","detail"});
    std::vector<std::string> references(std::max<std::size_t>(study.repetitions,
        (study.samples.size()+study.configurations.size()-1)/study.configurations.size()));
    for (std::size_t i=0; i<study.samples.size(); ++i)
        if (study.configurations[study.samples[i].configurationIndex].engine==Engine::Sequential)
            references[study.samples[i].round] = integer(i);
    for(const auto& sample:study.samples) {
        const auto& c=study.configurations[sample.configurationIndex];
        const auto& reference = references[sample.round];
        Row sampleRow{schema,metadata.studyId,metadata.experimentType,configurationName(c,distributed),
            engineName(c),
            optionalInt(c.requestedThreads),optionalInt(c.requestedProcesses),
            optionalInt(sample.minEffectiveThreads),optionalInt(sample.maxEffectiveThreads),optionalInt(sample.observedProcesses),
            integer(sample.round),integer(sample.position),integer(sample.executionIndex),reference,integer(study.generations),
            number(sample.elapsedMs),scope(c.engine),
            sample.sessionIndex?integer(*sample.sessionIndex):"",optionalDouble(sample.loadMs),optionalDouble(sample.requestMs),
            optionalDouble(sample.snapshotMs),integer(sample.completedWarmups),boolean(sample.equivalent),boolean(sample.valid),
            boolean(study.complete),boolean(study.cleanupConfirmed),
            sample.sessionIndex?boolean(study.sessions[*sample.sessionIndex].cleanupConfirmed):""};
        if(includeCudaColumns) {
            sampleRow.push_back(c.cudaBlock?integer(c.cudaBlock->x):"");sampleRow.push_back(c.cudaBlock?integer(c.cudaBlock->y):"");
            if(sample.cuda) {
                const auto& m=*sample.cuda;
                for(auto v:{m.deviceMs,m.prepareMs,m.snapshotMs,m.totalMs})sampleRow.push_back(number(v));
                sampleRow.push_back(integer(m.gridX));sampleRow.push_back(integer(m.gridY));sampleRow.push_back(boolean(m.cleanupConfirmed));
            } else sampleRow.insert(sampleRow.end(),7,"");
        }
        if(hasHybrid) sampleRow.push_back(rankThreadCounts(sample.threadsByRank));
        row(samples,sampleRow);
    }
    for(const auto& s:study.summaries) {
        const auto& v=s.statistics;
        const auto& config=study.configurations[s.configurationIndex];
        const auto speedupStatus=studySpeedupStatus(study,s);
        const auto efficiencyStatus=config.engine==Engine::CUDA?"not_applicable_cuda":s.efficiency?"available":speedupStatus!="available"?speedupStatus:"variable_effective_resources";
        Row summaryRow{schema,metadata.studyId,metadata.experimentType,configurationName(config,distributed),
            engineName(config),
            optionalInt(config.requestedThreads),optionalInt(config.requestedProcesses),
            study.sequentialEstimate && config.engine==Engine::Sequential?"estimated_from_reference_board":scope(config.engine),
            integer(s.sampleCount),v?number(v->minimumMs):"",v?number(v->maximumMs):"",v?number(v->meanMs):"",
            v?number(v->medianMs):"",v?number(v->populationStddevMs):"",optionalInt(s.minimumResources),optionalInt(s.maximumResources),
            optionalDouble(s.speedup),optionalDouble(s.efficiency),boolean(s.equivalent),boolean(s.valid),
            speedupStatus,efficiencyStatus,boolean(study.complete),boolean(study.cleanupConfirmed),study.diagnostic};
        if(includeCudaColumns) {summaryRow.push_back(config.cudaBlock?integer(config.cudaBlock->x):"");summaryRow.push_back(config.cudaBlock?integer(config.cudaBlock->y):"");}
        if(hasHybrid) summaryRow.push_back(rankThreadCounts(s.threadsByRank));
        row(summary,summaryRow);
    }
    metadataRows(meta,metadata); finish(samples,summary,meta);
}
void serialize(const ExperimentResult& result,const ExperimentMetadata& metadata,
               std::ostream& samples,std::ostream& summary,std::ostream& meta) {
    if(result.study) {validateResult(result);serializeStudy(*result.study,metadata,samples,summary,meta);return;}
    const auto references=validateResult(result);
    headers(samples,summary,meta);
    SeriesState sequential,parallel;
    for(const auto& sample : result.samples) {
        sampleRow(samples,metadata,sample,references[static_cast<std::size_t>(sample.roundIndex)],
                  sample.validForComparison(),invalidReason(sample));
        (sample.measurement.engine==Engine::Sequential ? sequential : parallel).observe(sample);
    }
    summaryRow(summary,metadata,std::nullopt,sequential.minimum,sequential.maximum,sequential.count,
               result.summary.sequentialStatistics,sequential.equivalent,sequential.valid,nullptr);
    summaryRow(summary,metadata,result.config.requestedThreads,result.summary.minEffectiveThreads,result.summary.maxEffectiveThreads,
               parallel.count,result.summary.openMPStatistics,result.summary.equivalent,result.summary.validForComparison,&result.summary);
    metadataRows(meta,metadata); finish(samples,summary,meta);
}
void serialize(const ScalingResult& result,const ExperimentMetadata& metadata,
               std::ostream& samples,std::ostream& summary,std::ostream& meta) {
    if(result.study) {validateResult(result);serializeStudy(*result.study,metadata,samples,summary,meta);return;}
    validateResult(result);
    headers(samples,summary,meta);
    SeriesState sequential;
    for(const auto& sample : result.samples) {
        const auto& reference=result.samples[sample.sequentialReferenceIndex];
        auto reason=invalidReason(sample.execution);
        if(reason.empty() && !reference.execution.validForComparison()) reason="invalid_sequential_reference";
        sampleRow(samples,metadata,sample.execution,sample.sequentialReferenceIndex,sample.validForComparison(reference),reason);
        if(!sample.configurationIndex) sequential.observe(sample.execution);
    }
    summaryRow(summary,metadata,std::nullopt,sequential.minimum,sequential.maximum,sequential.count,
               result.summary.sequentialStatistics,sequential.equivalent,sequential.valid,nullptr);
    for(const auto& point : result.summary.points)
        summaryRow(summary,metadata,point.requestedThreads,point.summary.minEffectiveThreads,point.summary.maxEffectiveThreads,
                   static_cast<std::size_t>(result.config.repetitions),point.summary.openMPStatistics,
                   point.summary.equivalent,point.summary.validForComparison,&point.summary);
    metadataRows(meta,metadata); finish(samples,summary,meta);
}
bool hasRankTimings(const ExperimentalStudy& study) {
    return !study.distributedRanks.empty() &&
        std::any_of(study.samples.begin(),study.samples.end(),[](const auto& s){return !s.rankTimings.empty();});
}
const ExperimentalStudy* studyOf(const ExperimentResult& result) { return result.study ? &*result.study : nullptr; }
const ExperimentalStudy* studyOf(const ScalingResult& result) { return result.study ? &*result.study : nullptr; }
template<class Result>
CsvExportPaths exportFiles(const Result& result,const ExperimentContext& context,const std::filesystem::path& directory) {
    (void)validateResult(result);
    const auto metadata=describeExperiment(context,result);
    validateMetadata(metadata);
    if(!std::filesystem::create_directory(directory))
        throw std::filesystem::filesystem_error("Export destination already exists",directory,std::make_error_code(std::errc::file_exists));
    CsvExportPaths paths{directory/"samples.csv",directory/"summary.csv",directory/"metadata.csv",{}};
    try {
        std::ofstream samples(paths.samples,std::ios::binary),summary(paths.summary,std::ios::binary),meta(paths.metadata,std::ios::binary);
        if(!samples || !summary || !meta) throw std::ios_base::failure("Cannot open experimental CSV output");
        serialize(result,metadata,samples,summary,meta);
        samples.close(); summary.close(); meta.close();
        if(!samples || !summary || !meta) throw std::ios_base::failure("Cannot close experimental CSV output");
        if(const auto* study=studyOf(result); study && hasRankTimings(*study)) {
            paths.ranks=directory/"ranks.csv";
            std::ofstream ranks(paths.ranks,std::ios::binary);
            if(!ranks) throw std::ios_base::failure("Cannot open experimental CSV output");
            writeRankTimingsCsv(*study,metadata.studyId,ranks);
            ranks.close();
            if(!ranks) throw std::ios_base::failure("Cannot close experimental CSV output");
        }
    } catch(...) {
        std::error_code ignored;
        for(const auto& path : {paths.samples,paths.summary,paths.metadata,paths.ranks})
            if(!path.empty()) std::filesystem::remove(path,ignored);
        std::filesystem::remove(directory,ignored);
        throw;
    }
    return paths;
}
}

bool writeRankTimingsCsv(const ExperimentalStudy& study,const std::string& studyId,std::ostream& output) {
    if(!hasRankTimings(study)) return false;
    row(output,{"study_id","round","position","execution_order","processes","generations","width","height",
        "rank","hostname","ip","rows","compute_ms","halo_ms","transfer_ms","rank_distribution_ms","rank_collection_ms",
        "rank_total_ms","sample_distribution_ms","sample_simulation_ms","sample_collection_ms","equivalent"});
    for(const auto& sample:study.samples) {
        if(sample.rankTimings.size()!=study.distributedRanks.size()) continue;
        for(const auto& t:sample.rankTimings) {
            const auto& member=study.distributedRanks.at(static_cast<std::size_t>(t.rank));
            row(output,{studyId,integer(sample.round),integer(sample.position),integer(sample.executionIndex),
                integer(study.distributedRanks.size()),integer(study.generations),integer(study.width),integer(study.height),
                integer(t.rank),member.hostname,member.ip,integer(t.rows),number(t.computeMs),number(t.haloMs),
                number(t.transferMs()),number(t.prepareMs),number(t.collectMs),number(t.totalMs),
                optionalDouble(sample.loadMs),number(sample.elapsedMs),optionalDouble(sample.snapshotMs),boolean(sample.equivalent)});
        }
    }
    output.flush();
    if(!output) throw std::ios_base::failure("Failed to flush experimental CSV");
    return true;
}

void writeExperimentCsv(const ExperimentResult& result,const ExperimentContext& context,
                        std::ostream& samples,std::ostream& summary,std::ostream& metadata) {
    const auto description=describeExperiment(context,result); validateMetadata(description);
    serialize(result,description,samples,summary,metadata);
}
void writeExperimentCsv(const ScalingResult& result,const ExperimentContext& context,
                        std::ostream& samples,std::ostream& summary,std::ostream& metadata) {
    const auto description=describeExperiment(context,result); validateMetadata(description);
    serialize(result,description,samples,summary,metadata);
}
CsvExportPaths exportExperimentCsv(const ExperimentResult& result,const ExperimentContext& context,const std::filesystem::path& directory) {
    return exportFiles(result,context,directory);
}
CsvExportPaths exportExperimentCsv(const ScalingResult& result,const ExperimentContext& context,const std::filesystem::path& directory) {
    return exportFiles(result,context,directory);
}
}
