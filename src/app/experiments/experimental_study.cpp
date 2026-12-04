#include "app/experiments/benchmark_live.hpp"
#include "app/experiments/experimental_study.hpp"
#include "benchmark_detail.hpp"
#include "experiment_input_detail.hpp"
#include "mpi/counts.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>

namespace conway::app {
namespace {
using Clock=std::chrono::steady_clock;
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
bool timeValid(double value) {return std::isfinite(value) && value>=0;}
std::size_t at(bool right,std::size_t round,std::size_t position,std::size_t count) {
    return right?(position+count-round%count)%count:(position+round)%count;
}
void validateConfiguration(const ExecutionConfiguration& c) {
    if(c.engine!=Engine::CUDA && c.cudaBlock)throw std::invalid_argument("CUDA block supplied to another engine");
    if(c.engine==Engine::CUDA && c.cudaBlock && !c.requestedThreads && !c.requestedProcesses) {core::validateCudaBlock(*c.cudaBlock);return;}
    if(c.engine==Engine::Sequential && !c.requestedThreads && !c.requestedProcesses) return;
    if(c.engine==Engine::OpenMP && c.requestedThreads && *c.requestedThreads>0 && !c.requestedProcesses) return;
    if(c.engine==Engine::MPI && (!c.requestedThreads || *c.requestedThreads>0) && c.requestedProcesses &&
       *c.requestedProcesses>0 && *c.requestedProcesses<=1024) return;
    throw std::invalid_argument("Invalid engine/resource configuration");
}
bool equivalent(const mpi::RemoteSnapshot& snapshot,const Game& reference) {
    if(snapshot.input.width!=reference.width() || snapshot.input.height!=reference.height() ||
       snapshot.generation!=reference.generation() || snapshot.aliveCount!=reference.aliveCount()) return false;
    for(std::size_t r=0;r<reference.height();++r)
        for(std::size_t c=0;c<reference.width();++c)
            if(snapshot.input.cells[r*reference.width()+c]!=reference.isAlive(r,c)) return false;
    return true;
}
bool validSample(const StudySample& s,const ExecutionConfiguration& c,std::size_t width=0,std::size_t height=0,bool distributed=false) {
    if(!s.equivalent || !timeValid(s.elapsedMs)) return false;
    if(c.isHybrid()) {
        if(s.threadsByRank.size()!=static_cast<std::size_t>(*c.requestedProcesses) ||
           !std::all_of(s.threadsByRank.begin(),s.threadsByRank.end(),[&](const auto& threads) {
               return threads.minimum>0 && threads.maximum>=threads.minimum && threads.maximum<=*c.requestedThreads;
           })) return false;
    } else if(!s.threadsByRank.empty()) return false;
    if(c.engine==Engine::CUDA) {
        if(!s.cuda || s.minEffectiveThreads || s.maxEffectiveThreads || s.observedProcesses || s.sessionIndex || s.loadMs || s.snapshotMs || s.requestMs)return false;
        if(!width || !height)return false;
        const auto geometry=core::planCudaLaunch(width,height,*c.cudaBlock);
        const auto& m=*s.cuda;
        return m.cleanupConfirmed && timeValid(m.deviceMs) && timeValid(m.prepareMs) && timeValid(m.snapshotMs) && timeValid(m.totalMs) &&
            m.totalMs>=s.elapsedMs && m.totalMs>=m.prepareMs && m.totalMs>=m.snapshotMs &&
            !m.deviceName.empty() && !m.nvccVersion.empty() && m.runtimeVersion>0 && m.driverApiVersion>0 && m.device==0 &&
            m.totalMemoryBytes>0 && m.major>0 && m.minor>=0 && m.gridX==geometry.gridX && m.gridY==geometry.gridY &&
            m.outsidePositions==geometry.outsidePositions && m.threadsPerBlock==geometry.threadsPerBlock;
    }
    if(s.cuda)return false;
    if(c.engine==Engine::MPI) return !s.minEffectiveThreads && !s.maxEffectiveThreads &&
        s.observedProcesses==c.requestedProcesses && (distributed ? !s.sessionIndex : s.sessionIndex.has_value()) && s.loadMs && s.snapshotMs && s.requestMs &&
        timeValid(*s.loadMs) && timeValid(*s.snapshotMs) && timeValid(*s.requestMs);
    if(s.observedProcesses || s.sessionIndex || s.loadMs || s.snapshotMs || s.requestMs ||
       !s.minEffectiveThreads || !s.maxEffectiveThreads || *s.minEffectiveThreads<1 ||
       *s.maxEffectiveThreads<*s.minEffectiveThreads) return false;
    return c.engine==Engine::OpenMP || (*s.minEffectiveThreads==1 && *s.maxEffectiveThreads==1);
}
bool validSession(const ExperimentalStudy& study,const StudySample& sample) {
    if(!sample.sessionIndex || *sample.sessionIndex>=study.sessions.size()) return false;
    const auto& session=study.sessions[*sample.sessionIndex];
    const auto& config=study.configurations[sample.configurationIndex];
    return config.engine==Engine::MPI && config.requestedProcesses &&
        session.configurationIndex==sample.configurationIndex && session.round==sample.round &&
        session.cleanupConfirmed && session.diagnostic.empty() &&
        session.workerPids.size()==static_cast<std::size_t>(*config.requestedProcesses) &&
        session.completedWarmups==static_cast<std::size_t>(study.warmups) &&
        sample.completedWarmups==session.completedWarmups;
}

void mergeRankThreads(std::vector<mpi::RankThreads>& merged,const std::vector<mpi::RankThreads>& observed) {
    if(merged.empty()) merged=observed;
    else if(merged.size()==observed.size()) {
        for(std::size_t rank=0;rank<merged.size();++rank) {
            merged[rank].minimum=std::min(merged[rank].minimum,observed[rank].minimum);
            merged[rank].maximum=std::max(merged[rank].maximum,observed[rank].maximum);
        }
    }
}

std::optional<double> efficiencyResources(const StudySummary& summary,const ExecutionConfiguration& config,
                                          const std::vector<DistributedRank>& ranks) {
    if(config.engine==Engine::CUDA) return std::nullopt;
    // A distributed cluster computes with every thread of every node.
    if(config.engine==Engine::MPI && !ranks.empty() &&
       std::all_of(ranks.begin(),ranks.end(),[](const auto& rank) {return rank.threads>0;}))
        return std::accumulate(ranks.begin(),ranks.end(),0.0,
            [](double total,const auto& rank) {return total+rank.threads;});
    if(!config.isHybrid()) {
        if(summary.minimumResources==summary.maximumResources) return summary.minimumResources;
        return std::nullopt;
    }
    if(summary.threadsByRank.empty() ||
       std::any_of(summary.threadsByRank.begin(),summary.threadsByRank.end(),[](const auto& threads) {
           return threads.minimum!=threads.maximum;
       })) return std::nullopt;
    return std::accumulate(summary.threadsByRank.begin(),summary.threadsByRank.end(),0.0,
        [](double total,const auto& threads) {return total+threads.minimum;});
}

}
mpi::ClientOptions experimentalMPIOptions() {
    mpi::ClientOptions options;
    options.launcher=CONWAY_EXPERIMENT_MPI_LAUNCHER;
    std::error_code error;
    const auto executable=std::filesystem::read_symlink("/proc/self/exe",error);
    options.worker=(error?std::filesystem::path("conway_mpi_worker"):executable.parent_path()/"conway_mpi_worker").string();
    return options;
}
std::string configurationName(const ExecutionConfiguration& c, bool distributed) {
    validateConfiguration(c);
    if(c.engine==Engine::CUDA)return "cuda:"+std::to_string(c.cudaBlock->x)+"x"+std::to_string(c.cudaBlock->y);
    if(c.engine==Engine::Sequential) return "sequential";
    if(c.isHybrid()) return "mpi_openmp:"+std::to_string(*c.requestedProcesses)+"x"+std::to_string(*c.requestedThreads);
    return c.engine==Engine::OpenMP?"openmp:"+std::to_string(*c.requestedThreads):(distributed?"mpi-distributed:":"mpi:")+std::to_string(*c.requestedProcesses);
}
ExperimentalStudy runExperimentalStudy(const InputData& input,std::vector<ExecutionConfiguration> configurations,
        int generations,int warmups,int repetitions,bool right,mpi::ClientOptions options,std::size_t budget,const BenchmarkProgressCallback& progress,
        LocalBenchmarkLive* live) {
    (void)detail::validateInput(input);
    if(configurations.size()<2 || generations<1 || warmups<0 || repetitions<1)
        throw std::invalid_argument("Invalid experimental study dimensions/counts");
    std::set<std::string> names;
    bool hasMPI=false,hasCUDA=false;
    std::size_t maximumProcesses=0;
    for(const auto& c:configurations) {
        if(!names.insert(configurationName(c)).second) throw std::invalid_argument("Duplicate experimental configuration");
        hasMPI=hasMPI || c.engine==Engine::MPI;hasCUDA=hasCUDA || c.engine==Engine::CUDA;
        if(c.engine==Engine::CUDA)validateCudaBenchmark(input.width,input.height,*c.cudaBlock);
        if(c.engine==Engine::MPI) maximumProcesses=std::max(maximumProcesses,static_cast<std::size_t>(*c.requestedProcesses));
    }
    if(hasMPI && (generations>100000 || mpi::checked_cell_count(input.width,input.height)>mpi::wire::maxPayload-32))
        throw std::invalid_argument("MPI batch/input exceeds worker limits");
    if(options.startupTimeout.count()<=0 || options.operationTimeout.count()<=0 || options.closeTimeout.count()<=0)
        throw std::invalid_argument("Invalid experimental MPI timeout");
    auto defaults=experimentalMPIOptions();
    if(options.launcher.empty()) options.launcher=defaults.launcher;
    if(options.worker.empty()) options.worker=defaults.worker;
    const auto count=detail::checkedMultiply(configurations.size(),static_cast<std::size_t>(repetitions));
    const auto warming=detail::checkedMultiply(count,static_cast<std::size_t>(warmups));
    (void)detail::checkedAdd(1,detail::checkedAdd(count,warming));
    const auto padded=detail::checkedMultiply(detail::checkedAdd(input.width,2),detail::checkedAdd(input.height,2));
    auto bytes=detail::checkedAdd(input.cells.capacity(),detail::checkedMultiply(6,padded));
    bytes=detail::checkedAdd(bytes,detail::checkedMultiply(count,sizeof(StudySample)+sizeof(StudySession)+8192+1024*sizeof(int)));
    for(const auto& c:configurations) if(c.isHybrid())
        bytes=detail::checkedAdd(bytes,detail::checkedMultiply(detail::checkedAdd(repetitions,1),
            detail::checkedMultiply(*c.requestedProcesses,sizeof(mpi::RankThreads))));
    // Worker double buffers include halos on empty ranks too. Runtime/allocator
    // overhead remains outside this payload policy; sessions never overlap.
    if(hasMPI) {
        const auto rows=detail::checkedAdd(input.height,detail::checkedMultiply(2,maximumProcesses));
        const auto workerBuffers=detail::checkedMultiply(2,detail::checkedMultiply(rows,detail::checkedAdd(input.width,2)));
        bytes=detail::checkedAdd(bytes,workerBuffers);
        bytes=detail::checkedAdd(bytes,detail::checkedMultiply(2,input.cells.size()));
    }
    const auto deviceBytes=hasCUDA?detail::checkedAdd(detail::checkedMultiply(2,padded),sizeof(unsigned long long)):0;
    if(deviceBytes>budget)throw std::length_error("CUDA device payload exceeds experimental budget");
    // CUDA final snapshot, metadata strings and staging allocations are bounded
    // separately from the two resident device boards.
    if(hasCUDA)bytes=detail::checkedAdd(bytes,detail::checkedMultiply(2,padded));
    bytes=detail::checkedAdd(bytes,128u*1024u); // Bounded failure diagnostics and duplicate context.
    if(bytes>budget) throw std::length_error("Experimental study exceeds payload budget");
    ExperimentalStudy study;
    study.configurations=std::move(configurations); study.generations=generations; study.warmups=warmups;
    study.repetitions=repetitions; study.rotateRight=right; study.mpiOptions=options;
    study.estimatedDeviceBytes=deviceBytes;study.width=input.width;study.height=input.height;
    study.estimatedPeakBytes=bytes; study.maxMemoryBytes=budget;
    study.samples.reserve(count); study.sessions.reserve(count);
    detail::OpenMPSettingsGuard settings; omp_set_dynamic(0);
    const auto mpiConfigurations=static_cast<std::size_t>(std::count_if(study.configurations.begin(),study.configurations.end(),[](const auto& c){return c.engine==Engine::MPI;}));
    const auto localWarmups=detail::checkedMultiply(study.configurations.size()-mpiConfigurations,static_cast<std::size_t>(warmups));
    const auto mpiWarmups=detail::checkedMultiply(detail::checkedMultiply(mpiConfigurations,static_cast<std::size_t>(repetitions)),static_cast<std::size_t>(warmups));
    detail::BenchmarkProgressCounter work(detail::checkedAdd(2,detail::checkedAdd(count,detail::checkedAdd(localWarmups,mpiWarmups))),progress);
    auto* counter=live?&live->generations:nullptr;
    if(live) {
        live->begin(input.width,input.height,generations,warmups,repetitions,study.configurations);
        live->startReference();
    }
    auto reference=detail::runOnce(input,Engine::Sequential,1,generations,counter);
    if(live)live->finish(reference.elapsedMs);
    work.advance();
    std::size_t execution=1;
    try {
    auto cudaEquivalent=[&](const core::GameState& state) {
        if(state.width!=reference.finalGame.width() || state.height!=reference.finalGame.height() ||
            state.generation!=reference.finalGame.generation() || state.aliveCount!=reference.finalGame.aliveCount())return false;
        for(std::size_t r=0;r<state.height;++r)for(std::size_t col=0;col<state.width;++col)
            if(bool(state.current[(r+1)*state.stride+col+1])!=reference.finalGame.isAlive(r,col))return false;
        return true;
    };
    // Local warmups are per configuration, MPI warmups per freshly created session.
    for(std::size_t round=0;round<static_cast<std::size_t>(warmups);++round)
        for(std::size_t pos=0;pos<study.configurations.size();++pos) {
            const auto index=at(right,round,pos,study.configurations.size());
            const auto& c=study.configurations[index];
            if(c.engine==Engine::MPI) continue;
            if(live)live->start(index,true,static_cast<int>(round));
            bool same;
            if(c.engine==Engine::CUDA) {auto run=runCudaBenchmark(input,generations,*c.cudaBlock);if(live)live->finish(run.elapsedMs);same=cudaEquivalent(run.finalState);}
            else {auto run=detail::runOnce(input,c.engine,c.requestedThreads.value_or(1),generations,counter);if(live)live->finish(run.elapsedMs);same=detail::sameState(run.finalGame,reference.finalGame);}
            ++study.completedWarmupRuns; ++study.completedLocalWarmups; ++execution;
            if(!same) {
                study.diagnostic="Local warmup is not equivalent to sequential oracle";
                study.summaries=summarizeStudy(study); return study;
            }
            work.advance();
        }
    for(int round=0;round<repetitions;++round) {
        for(std::size_t pos=0;pos<study.configurations.size();++pos) {
            const auto index=at(right,round,pos,study.configurations.size());
            const auto& c=study.configurations[index];
            StudySample sample; sample.configurationIndex=index; sample.round=round; sample.position=static_cast<int>(pos);
            if(live && c.engine!=Engine::MPI)live->start(index,false,round);
            if(c.engine==Engine::CUDA) {
                auto run=runCudaBenchmark(input,generations,*c.cudaBlock);
                if(live)live->finish(run.elapsedMs);
                sample.executionIndex=execution++;sample.elapsedMs=run.elapsedMs;
                sample.equivalent=cudaEquivalent(run.finalState);sample.cuda=std::move(run.observed);
                sample.valid=validSample(sample,c,input.width,input.height);study.samples.push_back(std::move(sample));
            } else if(c.engine!=Engine::MPI) {
                auto run=detail::runOnce(input,c.engine,c.requestedThreads.value_or(1),generations,counter);
                if(live)live->finish(run.elapsedMs);
                sample.executionIndex=execution++; sample.elapsedMs=run.elapsedMs;
                sample.minEffectiveThreads=run.minEffectiveThreads; sample.maxEffectiveThreads=run.maxEffectiveThreads;
                sample.equivalent=detail::sameState(run.finalGame,reference.finalGame);
                sample.valid=validSample(sample,c,input.width,input.height); study.samples.push_back(sample);
            } else {
                const auto sessionIndex=study.sessions.size();
                study.sessions.emplace_back(); auto& session=study.sessions.back();
                session.configurationIndex=index; session.round=round;
                std::unique_ptr<mpi::Client> client;
                const auto startupStart=Clock::now();
                try {
                    auto launch=options; launch.processes=*c.requestedProcesses;
                    launch.openMPThreads=c.requestedThreads.value_or(0);
                    if(live)live->start(index,warmups>0,round,LocalPhase::StartingProcesses);
                    auto start=Clock::now(); client=std::make_unique<mpi::Client>(launch); session.startupMs=elapsed(start);
                    session.workerPids=client->workerPids(); session.declaredSlots=client->declaredSlots();
                    for(std::size_t attempt=0;attempt<=static_cast<std::size_t>(warmups);++attempt) {
                        if(live) {
                            if(attempt>0)live->start(index,attempt<static_cast<std::size_t>(warmups),round,LocalPhase::Loading);
                            else live->phase(LocalPhase::Loading);
                        }
                        start=Clock::now(); client->load(input,0); const double load=elapsed(start);
                        if(live)live->phase(LocalPhase::Computing);
                        start=Clock::now(); auto batch=client->runBatch(generations,0); const double request=elapsed(start);
                        if(live)live->phase(LocalPhase::Collecting);
                        start=Clock::now(); auto snapshot=client->snapshot(); const double snapshotTime=elapsed(start);
                        if(live)live->finish(batch.maximumMs);
                        session.runtime=batch.runtime;
                        const bool same=equivalent(snapshot,reference.finalGame);
                        if(attempt<static_cast<std::size_t>(warmups)) {
                            ++session.completedWarmups; ++study.completedWarmupRuns; ++execution;
                            if(!same) throw std::runtime_error("MPI warmup is not equivalent to sequential oracle");
                            work.advance();
                        } else {
                            sample.executionIndex=execution++; sample.completedWarmups=session.completedWarmups;
                            sample.elapsedMs=batch.maximumMs; sample.observedProcesses=batch.processes;
                            sample.threadsByRank=std::move(batch.threadsByRank);
                            sample.sessionIndex=sessionIndex; sample.loadMs=load; sample.requestMs=request; sample.snapshotMs=snapshotTime;
                            sample.equivalent=same; sample.valid=validSample(sample,c,input.width,input.height);
                            study.samples.push_back(std::move(sample));
                        }
                    }
                    start=Clock::now(); client->close(); session.closeMs=elapsed(start);
                    session.cleanupConfirmed=client->cleanupConfirmed();
                    if(!session.cleanupConfirmed) throw std::runtime_error("MPI cleanup could not be confirmed");
                } catch(const std::exception& error) {
                    session.diagnostic=error.what();
                    if(!client) session.startupMs=elapsed(startupStart);
                    if(client) {
                        try {client->close();} catch(const std::exception& closing) {session.diagnostic+="; close: "+std::string(closing.what());}
                        session.cleanupConfirmed=client->cleanupConfirmed();
                    } else if(const auto* failure=dynamic_cast<const mpi::ClientError*>(&error))
                        session.cleanupConfirmed=failure->cleanupConfirmed;
                    study.cleanupConfirmed=session.cleanupConfirmed;
                    study.diagnostic="MPI configuration "+configurationName(c)+", round "+std::to_string(round)+": "+session.diagnostic;
                    study.summaries=summarizeStudy(study); return study; // No retries or later participants.
                }
            }
            work.advance();
        }
    }
    } catch(const std::exception& error) {
        if(const auto* cuda=dynamic_cast<const CudaBenchmarkError*>(&error))study.cleanupConfirmed=cuda->cleanupConfirmed;
        study.diagnostic="Local experimental execution: "+std::string(error.what());
        study.summaries=summarizeStudy(study); return study;
    }
    study.complete=true; study.summaries=summarizeStudy(study); work.advance(); return study;
}
std::vector<StudySummary> summarizeStudy(const ExperimentalStudy& study) {
    std::vector<StudySummary> summaries;
    std::optional<std::size_t> sequential;
    for(std::size_t index=0;index<study.configurations.size();++index) {
        const auto& c=study.configurations[index]; validateConfiguration(c);
        StudySummary summary; summary.configurationIndex=index; summary.equivalent=true;
        summary.valid=study.complete && study.cleanupConfirmed;
        std::vector<double> times;
        bool validTimes=true;
        if(c.engine==Engine::Sequential) sequential=index;
        for(const auto& s:study.samples) if(s.configurationIndex==index) {
            ++summary.sampleCount; summary.equivalent=summary.equivalent && s.equivalent;
            summary.valid=summary.valid && s.valid && validSample(s,c,study.width,study.height,!study.distributedRanks.empty());
            if(c.engine==Engine::MPI && study.distributedRanks.empty()) summary.valid=summary.valid && validSession(study,s);
            if(c.isHybrid()) mergeRankThreads(summary.threadsByRank,s.threadsByRank);
            validTimes=validTimes && timeValid(s.elapsedMs); times.push_back(s.elapsedMs);
            const auto minimum=c.engine==Engine::MPI?s.observedProcesses:s.minEffectiveThreads;
            const auto maximum=c.engine==Engine::MPI?s.observedProcesses:s.maxEffectiveThreads;
            if(minimum) summary.minimumResources=summary.minimumResources?std::min(*summary.minimumResources,*minimum):minimum;
            if(maximum) summary.maximumResources=summary.maximumResources?std::max(*summary.maximumResources,*maximum):maximum;
        }
        summary.equivalent=summary.equivalent && summary.sampleCount>0;
        summary.valid=summary.valid && summary.sampleCount==static_cast<std::size_t>(study.repetitions);
        if(study.sequentialEstimate && c.engine==Engine::Sequential) {
            summary.equivalent=true;
            summary.valid=study.complete && study.cleanupConfirmed;
            summary.minimumResources=summary.maximumResources=1;
            times={study.sequentialEstimate->milliseconds};
        }
        if(validTimes) summary.statistics=calculateBenchmarkStatistics(times);
        summaries.push_back(summary);
    }
    if(sequential) {
        const auto& ref=summaries[*sequential];
        for(auto& summary:summaries) if(summary.configurationIndex!=*sequential) {
            summary.valid=summary.valid && ref.valid;
            if(summary.valid && ref.statistics && summary.statistics && ref.statistics->medianMs>0 && summary.statistics->medianMs>0) {
                const double speedup=ref.statistics->medianMs/summary.statistics->medianMs;
                if(std::isfinite(speedup) && speedup>0) summary.speedup=speedup;
                const auto effective=efficiencyResources(summary,study.configurations[summary.configurationIndex],study.distributedRanks);
                if(summary.speedup && effective && *effective>0) {
                    const bool packed=study.packedSequentialMs &&
                        study.configurations[summary.configurationIndex].engine==Engine::MPI;
                    const double parallel=packed?*study.packedSequentialMs/summary.statistics->medianMs:speedup;
                    const double efficiency=parallel / *effective;
                    if(std::isfinite(efficiency) && efficiency>0) summary.efficiency=efficiency;
                }
            }
        }
    }
    return summaries;
}
void validateStudy(const ExperimentalStudy& study) {
    if(study.configurations.size()<2 || study.repetitions<1 || study.generations<1 || study.warmups<0)
        throw std::invalid_argument("Malformed study");
    if(!study.complete && study.diagnostic.empty()) throw std::invalid_argument("Incomplete study has no diagnostic");
    const bool hasCUDA=std::any_of(study.configurations.begin(),study.configurations.end(),[](const auto& c){return c.engine==Engine::CUDA;});
    if(hasCUDA) {
        (void)core::planCudaLaunch(study.width,study.height);
        const auto padded=detail::checkedMultiply(detail::checkedAdd(study.width,2),detail::checkedAdd(study.height,2));
        const auto expected=detail::checkedAdd(detail::checkedMultiply(2,padded),sizeof(unsigned long long));
        if(study.estimatedDeviceBytes!=expected || expected>study.maxMemoryBytes)throw std::invalid_argument("CUDA payload audit is inconsistent");
    }
    std::set<std::string> names;
    for(const auto& c:study.configurations) if(!names.insert(configurationName(c)).second)
        throw std::invalid_argument("Duplicate study configuration");
    const bool distributed = !study.distributedRanks.empty();
    const bool estimated = study.sequentialEstimate.has_value();
    // Samples per round and warm-up attempts per warm-up.
    const std::size_t perRound = estimated ? 1 : study.configurations.size();
    const std::size_t engines = estimated ? 1u : 2u;
    if (estimated && (!distributed || !timeValid(study.sequentialEstimate->referenceMs) ||
        !timeValid(study.sequentialEstimate->milliseconds) || study.completedLocalWarmups))
        throw std::invalid_argument("Invalid sequential estimate");
    if (study.packedSequentialMs && (!distributed || !timeValid(*study.packedSequentialMs)))
        throw std::invalid_argument("Invalid packed sequential reference");
    if (distributed && (study.distributedRanks.size()<2 || !study.sessions.empty() ||
        study.configurations != std::vector<ExecutionConfiguration>{{Engine::Sequential},
            {Engine::MPI, {}, static_cast<int>(study.distributedRanks.size())}} ||
        study.completedLocalWarmups > static_cast<std::size_t>(study.warmups) ||
        study.completedWarmupRuns < study.completedLocalWarmups ||
        study.completedWarmupRuns - study.completedLocalWarmups > static_cast<std::size_t>(study.warmups) ||
        (study.complete && study.completedWarmupRuns != engines * static_cast<std::size_t>(study.warmups))))
        throw std::invalid_argument("Invalid distributed study topology or warmups");
    for (const auto& sample : study.samples) {
        if (sample.rankTimings.empty()) continue;
        const bool mpiSample = sample.configurationIndex < study.configurations.size() &&
            study.configurations[sample.configurationIndex].engine == Engine::MPI;
        if (!distributed || !mpiSample || sample.rankTimings.size() != study.distributedRanks.size())
            throw std::invalid_argument("Per-rank timings need a distributed MPI sample with every rank");
        for (std::size_t rank = 0; rank < sample.rankTimings.size(); ++rank) {
            const auto& t = sample.rankTimings[rank];
            if (t.rank != static_cast<int>(rank))
                throw std::invalid_argument("Per-rank timings out of rank order");
            for (const double value : {t.computeMs, t.haloMs, t.totalMs, t.prepareMs, t.collectMs})
                if (!std::isfinite(value) || value < 0) throw std::invalid_argument("Invalid per-rank timing");
        }
    }
    std::size_t previous=0, execution=1+(distributed?study.completedWarmupRuns:study.completedLocalWarmups);
    std::size_t completed=study.completedLocalWarmups, nextSession=0;
    for(const auto& session:study.sessions) completed+=session.completedWarmups;
    if(!distributed && completed!=study.completedWarmupRuns) throw std::invalid_argument("Invalid study warmup count");
    const auto locals=std::count_if(study.configurations.begin(),study.configurations.end(),[](const auto& c){return c.engine!=Engine::MPI;});
    if(study.complete && !estimated && study.completedLocalWarmups!=static_cast<std::size_t>(locals)*study.warmups)
        throw std::invalid_argument("Invalid local warmup count");
    for(std::size_t i=0;i<study.samples.size();++i) {
        const auto& sample=study.samples[i];
        const auto round=i/perRound,position=i%perRound;
        if(sample.round!=static_cast<int>(round) || sample.position!=static_cast<int>(position) ||
           round>=static_cast<std::size_t>(study.repetitions) || sample.configurationIndex!=(estimated?1:at(study.rotateRight,round,position,study.configurations.size())) ||
           sample.executionIndex<=previous || sample.valid!=validSample(sample,study.configurations[sample.configurationIndex],study.width,study.height,distributed))
            throw std::invalid_argument("Study acquisition audit is inconsistent");
        const bool mpi=study.configurations[sample.configurationIndex].engine==Engine::MPI;
        if((mpi && !distributed)!=sample.sessionIndex.has_value())
            throw std::invalid_argument("Sample session does not match its engine");
        if(mpi && !distributed) execution+=study.warmups;
        if(distributed && mpi && sample.completedWarmups!=static_cast<std::size_t>(study.warmups))
            throw std::invalid_argument("Invalid distributed sample warmup count");
        if(sample.executionIndex!=execution++) throw std::invalid_argument("Invalid sample execution order");
        previous=sample.executionIndex;
        if(sample.sessionIndex) {
            if(*sample.sessionIndex!=nextSession++ || *sample.sessionIndex>=study.sessions.size()) throw std::invalid_argument("Missing MPI session");
            const auto& session=study.sessions[*sample.sessionIndex];
            if(session.configurationIndex!=sample.configurationIndex || session.round!=sample.round ||
               session.workerPids.size()!=static_cast<std::size_t>(*study.configurations[sample.configurationIndex].requestedProcesses) ||
               sample.completedWarmups!=session.completedWarmups || session.completedWarmups!=static_cast<std::size_t>(study.warmups))
                throw std::invalid_argument("MPI session audit is inconsistent");
        }
    }
    if(study.complete && nextSession!=study.sessions.size()) throw std::invalid_argument("Unreferenced MPI session");
    if(study.complete && (study.samples.size()!=perRound*study.repetitions || !study.diagnostic.empty() || !study.cleanupConfirmed))
        throw std::invalid_argument("Malformed completed study");
    for(const auto& session:study.sessions)
        if(!timeValid(session.startupMs) || !timeValid(session.closeMs) ||
           session.configurationIndex>=study.configurations.size() || study.configurations[session.configurationIndex].engine!=Engine::MPI ||
           (study.complete && (!session.cleanupConfirmed || !session.diagnostic.empty() || session.runtime.empty())))
            throw std::invalid_argument("Malformed MPI session");
    const auto expected=summarizeStudy(study);
    if(expected.size()!=study.summaries.size()) throw std::invalid_argument("Missing study summary");
    auto sameStatistics=[](const std::optional<BenchmarkStatistics>& a,const std::optional<BenchmarkStatistics>& b) {
        if(a.has_value()!=b.has_value()) return false;
        return !a || (a->minimumMs==b->minimumMs && a->maximumMs==b->maximumMs &&
            a->meanMs==b->meanMs && a->medianMs==b->medianMs && a->populationStddevMs==b->populationStddevMs);
    };
    for(std::size_t i=0;i<expected.size();++i) {
        const auto& a=expected[i];const auto& b=study.summaries[i];
        if(a.configurationIndex!=b.configurationIndex || a.sampleCount!=b.sampleCount ||
           a.equivalent!=b.equivalent || a.valid!=b.valid || a.minimumResources!=b.minimumResources ||
           a.maximumResources!=b.maximumResources || a.speedup!=b.speedup || a.efficiency!=b.efficiency || a.threadsByRank!=b.threadsByRank ||
           !sameStatistics(a.statistics,b.statistics)) throw std::invalid_argument("Stale study summary");
    }

}
}
