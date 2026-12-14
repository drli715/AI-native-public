#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#include "lifecycle.hpp"
#include "scheduler.hpp"
#include "action.hpp"
#include "game.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <windows.h>
#include <psapi.h>
using Clock=std::chrono::steady_clock;
using namespace native_agent_c;
namespace {
std::uint64_t nanos(Clock::duration d) { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()); }
std::uint64_t now() { std::uint64_t value=0; check(na_monotonic_ns(&value)); return value; }
void must(bool value,const char* text) { if(!value) throw std::runtime_error(text); }
struct Barrier {
    std::mutex mutex; std::condition_variable cv; unsigned count=0,epoch=0; bool aborted=false;
    void wait() { std::unique_lock<std::mutex> lock(mutex); const auto old=epoch; if(aborted) throw std::runtime_error("barrier aborted"); if(++count==3) { count=0; ++epoch; cv.notify_all(); } else cv.wait(lock,[&] { return aborted||epoch!=old; }); if(aborted) throw std::runtime_error("barrier aborted"); }
    void cancel() { std::lock_guard<std::mutex> lock(mutex); aborted=true; cv.notify_all(); }
};
struct Payload { std::uint32_t legal=0,selector=0,slow=0,reserved=0; std::uint8_t padding[1008]{}; };
struct Output { std::uint32_t direction=0,legal=0,selector=0,slow=0; };
struct FrameRecord { std::uint64_t frame,core_ns,baseline_ns,game_ns,total_ns,wakeup_late_ns; };
struct TaskRecord { std::uint64_t task,agent,host,event_ns,submitted_ns,started_ns,finished_ns,accept_ns,slow; };
static_assert(sizeof(Payload)==1024&&sizeof(FrameRecord)==48&&sizeof(TaskRecord)==72);
unsigned select(unsigned legal,unsigned selector) { unsigned d=selector%4; if(legal) for(unsigned i=0;i<4&&!(legal&(1u<<d));++i) d=(d+1)%4; return d; }
void execute(const na_task_work& work,const WorkStopToken& stop,na_task_result& result) {
    must(work.input_size==sizeof(Payload),"bad copied policy input"); Payload p; std::memcpy(&p,work.input,sizeof(p));
    if(p.slow) { const auto end=Clock::now()+std::chrono::milliseconds(100); while(Clock::now()<end&&!stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    if(stop.stop_requested()) { result.result_status=NA_INTERNAL_ERROR; return; }
    const Output output{select(p.legal,p.selector),p.legal,p.selector,p.slow}; result.output_size=sizeof(output); std::memcpy(result.output,&output,sizeof(output));
}
struct OwnerResult {
    std::uint64_t accepted=0,slow=0,wait_frames=0,callback_errors=0,pair_mismatches=0;
    std::array<std::uint64_t,8> actions{},fingerprints{},scores{},episodes{};
};
struct Shared {
    Runtime runtime{64}; Barrier barrier; std::atomic<bool> failed{false}; std::array<std::atomic<bool>,2> done{};
    std::array<std::atomic<std::uint64_t>,2> progress{}; std::array<std::atomic<bool>,2> drained{}; std::array<na_handle,2> hosts{}; std::array<OwnerResult,2> result{};
    std::mutex mutex; std::string error; Clock::time_point start; std::filesystem::path output; unsigned warmup=0,seconds=0;
    void fail(const std::string& value) { { std::lock_guard<std::mutex> lock(mutex); if(error.empty()) error=value; } failed=true; barrier.cancel(); }
};
na_adapter_request request(const na_identity& identity,std::uint64_t sequence,unsigned operation,std::uint64_t number) {
    na_adapter_request r{}; r.struct_size=sizeof(r); r.operation=operation; r.direction=2; r.request_id=number; r.deadline_monotonic_ns=now()+1000000000ULL;
    r.action.struct_size=sizeof(r.action); r.action.protocol={1,0,0,0}; r.action.identity=identity; r.action.action_id=number; r.action.observation_sequence=sequence; r.action.deadline_monotonic_ns=r.deadline_monotonic_ns; r.action.valid_until_tick=~std::uint64_t{0}; return r;
}
void owner(Shared& shared,unsigned h) {
    try {
        const auto thread=std::this_thread::get_id(); oss2048::game_srand(20261019+h);
        std::array<oss2048::Game,8> games; auto control=games;
        std::array<std::uint32_t,8> rng{},control_rng{}; for(unsigned i=0;i<8;++i) rng[i]=control_rng[i]=20261019+h*65537+i*997;
        Lifecycle life(shared.runtime); Scheduler scheduler(shared.runtime); ActionCycleBuffer action_buffer(shared.runtime); const auto host=life.attach(oss2048::config(h+1)); shared.hosts[h]=host;
        const auto session=life.session(host,{sizeof(na_session_config),2,1,0,0}); std::array<na_handle,8> agents{}; std::array<na_identity,8> identities{};
        for(unsigned i=0;i<8;++i) { agents[i]=life.bind(session,{sizeof(na_agent_binding),1,101+i,1+i}); identities[i]=life.agent_info(agents[i]).identity; }
        scheduler.open(host,scheduler_defaults());
        std::ofstream frames(shared.output/('h'+std::to_string(h)+"-frames.bin"),std::ios::binary);
        std::ofstream tasks(shared.output/('h'+std::to_string(h)+"-tasks.bin"),std::ios::binary);
        std::ofstream state(shared.output/('h'+std::to_string(h)+"-state.csv"));
        must(frames.good()&&tasks.good()&&state.good(),"open evidence files");
        state<<"frame,agent,actions,fingerprint,score,episodes\n";
        struct Pending { na_handle task=0; std::uint64_t event=0,frame=0; Payload payload; };
        std::array<Pending,8> pending{}; std::uint64_t number=0; auto& result=shared.result[h];
        shared.barrier.wait(); shared.barrier.wait(); const std::uint64_t warm=std::uint64_t(shared.warmup)*60,total=std::uint64_t(shared.warmup+shared.seconds)*60;
        std::uint64_t next_slow=warm+h*300;
        std::uint64_t core_ns=0,game_ns=0,baseline_ns=0;
        auto core=[&](auto operation) { const auto t=Clock::now(); operation(); core_ns+=nanos(Clock::now()-t); };
        auto observe_state=[&](unsigned i) {
            const auto start=Clock::now(),query=Clock::now(); const auto state=games[i].snapshot(); const auto game=nanos(Clock::now()-query);
            // Building/returning the complete semantic POD is adapter work and is
            // counted, rather than hidden in the game-query subtraction.
            auto observation=oss2048::semantic_observation(identities[i],state); life.observe(agents[i],observation);
            const auto elapsed=nanos(Clock::now()-start); must(elapsed>=game,"semantic timing"); core_ns+=elapsed-game; game_ns+=game; return observation;
        };
        auto execute_action=[&](unsigned i,const na_adapter_request& r) {
            const auto start=Clock::now(); check(action_buffer.begin(agents[i],r.action,r.deadline_monotonic_ns));
            const auto& admitted=action_buffer.begun(); must(admitted.items[0].action==admitted.items[1].action,"SDK duplicate changed identity");
            const auto& d=admitted.items[2].output.dispatch;
            const auto begin=Clock::now(); must(std::this_thread::get_id()==thread&&d.entity_id==101+i&&d.packet.identity.host_id==h+1,"action owner identity");
            na_command_reply reply; oss2048::random_state=rng[i]; reply.transport_status=games[i].exchange(d.packet,reply); rng[i]=oss2048::random_state;
            const auto exchange=nanos(Clock::now()-begin); check(action_buffer.finish(d.lease,&reply));
            const auto& confirmed=action_buffer.finished(); must(confirmed.completed==5&&confirmed.items[3].info.state==NA_SUCCEEDED&&confirmed.items[3].info.attempts==1,"SDK batch lost terminal or budget");
            const auto elapsed=nanos(Clock::now()-start); must(elapsed>=exchange,"action timing"); core_ns+=elapsed-exchange; game_ns+=exchange;
        };
        na_schedule_batch_request take_batch{},release_batch{},submit_batch{};
        na_schedule_batch_result take_results,release_results,submit_results;
        take_batch.struct_size=sizeof(take_batch); take_batch.operation=NA_SCHEDULE_BATCH_TAKE;
        release_batch.struct_size=sizeof(release_batch); release_batch.operation=NA_SCHEDULE_BATCH_RELEASE;
        submit_batch.struct_size=sizeof(submit_batch); submit_batch.operation=NA_SCHEDULE_BATCH_SUBMIT;
        for(unsigned i=0;i<8;++i) take_batch.targets[i]=host;
        auto collect=[&](std::uint64_t frame) {
            take_batch.count=8; release_batch.count=0;
            core([&] { check(scheduler.batch(take_batch,take_results)); });
            for(unsigned item=0;item<take_results.completed;++item) {
                if(take_results.items[item].status==NA_BUSY) continue;
                check(take_results.items[item].status); const auto& completion=take_results.items[item].completion;
                const auto found=std::find(agents.begin(),agents.end(),completion.info.identity.agent_id); must(found!=agents.end(),"cross host Agent result"); const auto i=static_cast<unsigned>(found-agents.begin());
                auto& p=pending[i]; must(p.task==completion.info.task&&p.task!=0&&completion.info.host==host&&completion.output_size==sizeof(Output),"duplicate or unowned task result");
                Output output; std::memcpy(&output,completion.output,sizeof(output)); must(output.legal==p.payload.legal&&output.selector==p.payload.selector&&output.slow==p.payload.slow,"result does not match copied input");
                const auto b=Clock::now(); const auto legal=control[i].legal(); must(legal==p.payload.legal&&select(legal,p.payload.selector)==output.direction,"paired policy mismatch");
                oss2048::random_state=control_rng[i]; if(legal) must(control[i].step(output.direction),"control move rejected"); else control[i].restart(); control_rng[i]=oss2048::random_state;
                baseline_ns+=nanos(Clock::now()-b);
                auto r=request(identities[i],completion.info.observation_sequence,NA_ADAPTER_EXECUTE,++number); std::strcpy(r.action.capability,legal?"tiles.move":"tiles.restart"); r.action.parameter_count=legal?1:0;
                if(legal) { std::strcpy(r.action.parameters[0].name,"direction"); r.action.parameters[0].value.kind=NA_INT; r.action.parameters[0].value.integer=output.direction; }
                execute_action(i,r); const auto accepted=now(); ++result.actions[i];
                if(games[i].fingerprint()!=control[i].fingerprint()||games[i].score!=control[i].score||games[i].moves!=control[i].moves||games[i].episodes!=control[i].episodes||rng[i]!=control_rng[i]) { ++result.pair_mismatches; throw std::runtime_error("game/control state diverged"); }
                if(p.frame>=warm) {
                    const TaskRecord record{p.task,agents[i],host,p.event,completion.info.submitted_monotonic_ns,completion.info.started_monotonic_ns,completion.info.finished_monotonic_ns,accepted,p.payload.slow};
                    tasks.write(reinterpret_cast<const char*>(&record),sizeof(record)); ++result.accepted; result.slow+=p.payload.slow;
                }
                release_batch.targets[release_batch.count++]=p.task; p.task=0;
                if(frame%60==0) state<<frame<<','<<i<<','<<result.actions[i]<<','<<games[i].fingerprint()<<','<<games[i].score<<','<<games[i].episodes<<'\n';
            }
            if(release_batch.count) {
                core([&] { check(scheduler.batch(release_batch,release_results)); });
                for(unsigned i=0;i<release_results.completed;++i) check(release_results.items[i].status);
            }
        };
        for(std::uint64_t frame=0;frame<total&&!shared.failed;++frame) {
            const auto scheduled=shared.start+std::chrono::nanoseconds(frame*1000000000/60); std::this_thread::sleep_until(scheduled); const auto begin=Clock::now(); core_ns=game_ns=baseline_ns=0;
            na_host_event_data e{}; e.struct_size=sizeof(e); e.type=NA_HOST_FRAME; e.sequence=frame+1; e.world_generation=3; e.host_tick=frame+1; e.simulation_ns=(frame+1)*1000000000/60;
            core([&] { life.event(host,e); }); collect(frame); submit_batch.count=0; std::array<unsigned,8> submitted_agents{};
            for(unsigned i=0;i<8;++i) {
                auto& p=pending[i]; if(p.task) {
                    na_task_info info{}; core([&] { info=scheduler.get(p.task); });
                    must(info.state==NA_TASK_QUEUED||info.state==NA_TASK_RUNNING||info.state==NA_TASK_READY,"pending policy ended without deliverable result");
                    if(frame>=warm) ++result.wait_frames;
                    continue;
                }
                ++number; const auto observed=observe_state(i);
                p.payload={}; p.payload.legal=static_cast<std::uint32_t>(observed.state[1].value.integer); p.payload.selector=static_cast<std::uint32_t>(frame%4);
                p.payload.slow=(i==0&&frame>=next_slow)?1u:0u; if(p.payload.slow) next_slow+=600;
                p.event=observed.sampled_monotonic_ns; p.frame=frame;
                na_schedule_request task{}; task.struct_size=sizeof(task); task.priority=1; task.input_size=sizeof(Payload); task.observation_sequence=observed.sequence; task.deadline_monotonic_ns=p.event+1000000000ULL; task.budget_ns=p.payload.slow?200000000:20000000; std::memcpy(task.input,&p.payload,sizeof(p.payload));
                const auto slot=submit_batch.count++; submit_batch.targets[slot]=agents[i]; submit_batch.requests[slot]=task; submitted_agents[slot]=i;
            }
            if(submit_batch.count) {
                core([&] { check(scheduler.batch(submit_batch,submit_results)); });
                for(unsigned i=0;i<submit_results.completed;++i) { check(submit_results.items[i].status); pending[submitted_agents[i]].task=submit_results.items[i].task; }
            }
            if(frame>=warm) {
                const auto full=nanos(Clock::now()-begin),late=begin>scheduled?nanos(begin-scheduled):0;
                const FrameRecord record{frame-warm,core_ns,baseline_ns,game_ns,full,late}; frames.write(reinterpret_cast<const char*>(&record),sizeof(record));
            }
            shared.progress[h]=frame+1;
        }
        const auto end=Clock::now()+std::chrono::seconds(3);
        while(!shared.failed&&std::any_of(pending.begin(),pending.end(),[](const auto& p) { return p.task!=0; })) { must(Clock::now()<end,"final work drain timed out"); collect(total); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        if(!shared.failed) {
            const auto stats=scheduler.stats(host); must(stats.running<=3&&stats.outstanding_peak<=160&&stats.ready_peak<=64,"scheduler resource exceeded");
            shared.drained[h]=true; shared.barrier.wait(); // main stops/joins SDK workers before last-host close
            scheduler.close(host); life.close_session(session); life.detach(host);
            for(unsigned i=0;i<8;++i) { result.fingerprints[i]=games[i].fingerprint(); result.scores[i]=games[i].score; result.episodes[i]=games[i].episodes; }
            frames.close(); tasks.close(); state.close(); must(frames.good()&&tasks.good()&&state.good(),"evidence write failed");
        }
    } catch(const std::exception& e) { shared.fail(e.what()); }
    shared.done[h]=true;
}
}
int wmain(int argc,wchar_t** argv) {
    if(argc!=4) return 2;
    Shared shared; shared.output=std::filesystem::absolute(argv[1]); shared.warmup=static_cast<unsigned>(std::stoul(argv[2])); shared.seconds=static_cast<unsigned>(std::stoul(argv[3]));
    oss2048::prime(); std::array<std::thread,2> owners{std::thread(owner,std::ref(shared),0),std::thread(owner,std::ref(shared),1)}; std::unique_ptr<WorkerPool> pool;
    std::uint64_t peak_private=0,peak_core_owned=0; unsigned outstanding_peak=0,running_peak=0,ready_peak=0;
    try {
        shared.barrier.wait(); pool=std::make_unique<WorkerPool>(shared.runtime,scheduler_defaults(),execute); shared.start=Clock::now()+std::chrono::milliseconds(100); shared.barrier.wait();
        std::ofstream resource(shared.output/"resource.csv"); resource<<"elapsed_ms,private_usage,peak_pagefile,working_set,core_owned,outstanding,running,ready\n";
        unsigned samples=0;
        while(!shared.failed&&(!shared.drained[0].load()||!shared.drained[1].load())) {
            PROCESS_MEMORY_COUNTERS_EX m{}; m.cb=sizeof(m); must(K32GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m),sizeof(m))!=0,"query process memory");
            peak_private=std::max<std::uint64_t>(peak_private,std::max<std::uint64_t>(m.PrivateUsage,m.PeakPagefileUsage));
            const auto info=shared.runtime.info(); peak_core_owned=std::max(peak_core_owned,info.reserved_storage_bytes);
            na_scheduler_stats_data stats{}; stats.struct_size=sizeof(stats); const auto code=na_scheduler_stats(shared.runtime.handle(),shared.hosts[0],&stats);
            if(code!=NA_OK&&code!=NA_INVALID_HANDLE) check(code);
            outstanding_peak=std::max(outstanding_peak,stats.outstanding_peak); running_peak=std::max(running_peak,stats.running_peak); ready_peak=std::max(ready_peak,stats.ready_peak);
            const auto sampled=Clock::now(); const auto elapsed=sampled>shared.start?nanos(sampled-shared.start)/1000000:0;
            resource<<elapsed<<','<<m.PrivateUsage<<','<<m.PeakPagefileUsage<<','<<m.WorkingSetSize<<','<<info.reserved_storage_bytes<<','<<stats.outstanding<<','<<stats.running<<','<<stats.ready<<'\n';
            if(samples++%10==0) std::cout<<"{\"progress\":true,\"frames0\":"<<shared.progress[0]<<",\"frames1\":"<<shared.progress[1]<<",\"private_peak\":"<<peak_private<<"}\n"<<std::flush;
            must(Clock::now()<shared.start+std::chrono::seconds(shared.warmup+shared.seconds+10),"host load wall timeout"); std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        resource.close(); must(resource.good(),"resource evidence write failed");
    } catch(const std::exception& e) { shared.fail(e.what()); }
    if(pool) { pool->stop(); pool->join(); }
    if(!shared.failed) { try { shared.barrier.wait(); } catch(const std::exception& e) { shared.fail(e.what()); } }
    for(auto& thread:owners) thread.join();
    const auto accepted=shared.result[0].accepted+shared.result[1].accepted,slow=shared.result[0].slow+shared.result[1].slow;
    const auto owner_errors=shared.result[0].callback_errors+shared.result[1].callback_errors,mismatch=shared.result[0].pair_mismatches+shared.result[1].pair_mismatches;
    std::cout<<"{\"status\":\""<<(shared.failed?"failed":"passed")<<"\",\"warmup_seconds\":"<<shared.warmup<<",\"measure_seconds\":"<<shared.seconds<<",\"accepted\":"<<accepted<<",\"slow\":"<<slow<<",\"owner_errors\":"<<owner_errors<<",\"pair_mismatches\":"<<mismatch<<",\"private_peak\":"<<peak_private<<",\"core_owned_peak\":"<<peak_core_owned<<",\"outstanding_peak\":"<<outstanding_peak<<",\"running_peak\":"<<running_peak<<",\"ready_peak\":"<<ready_peak<<",\"error\":\""<<shared.error<<"\"}\n";
    return shared.failed?1:0;
}
