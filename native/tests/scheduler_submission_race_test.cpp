#include "lifecycle_fixture.hpp"
#include "scheduler.hpp"
#include <atomic>
#include <iostream>
#include <thread>

using namespace native_agent_c;
int main() {
    try {
        Runtime runtime{64}; Lifecycle life{runtime}; Scheduler scheduler{runtime};
        const auto host=life.attach(lifecycle_config());
        const auto session=life.session(host,{sizeof(na_session_config),NA_GAMER_DIRECTION,NA_PLAYER,0,1});
        const auto agent=life.bind(session,{sizeof(na_agent_binding),NA_PLAYER,101,1});
        life.observe(agent,lifecycle_observation(runtime.handle(),agent,1)); scheduler.open(host,scheduler_defaults());
        auto request=[&](std::uint64_t sequence) {
            na_schedule_request r{}; r.struct_size=sizeof(r); r.priority=1; r.input_size=1; r.input[0]=42;
            r.observation_sequence=sequence; check(na_monotonic_ns(&r.deadline_monotonic_ns));
            r.deadline_monotonic_ns+=5000000000ULL; r.budget_ns=500000000; return r;
        };
        // Establish the already-registered submission path before the races.
        auto first=request(1); const auto seed=scheduler.submit(agent,first); scheduler.cancel(seed); scheduler.release(seed);
        unsigned races=0,accepted=0;
        for(unsigned sequence=1;sequence<=256;++sequence) {
            auto r=request(sequence); std::atomic<bool> go{false}; na_handle task=0; na_status code=NA_INTERNAL_ERROR;
            std::thread submitter([&] { while(!go.load()) std::this_thread::yield(); code=na_schedule_submit(runtime.handle(),agent,&r,&task); });
            auto observe=[&] { life.observe(agent,lifecycle_observation(runtime.handle(),agent,sequence+1)); };
            // Exercise both completed orders as well as genuinely competing
            // calls; a scheduler that always lets the owner win is insufficient.
            if(sequence%4==0) { observe(); go=true; submitter.join(); }
            else if(sequence%4==1) { go=true; submitter.join(); observe(); }
            else { go=true; observe(); submitter.join(); }
            if((sequence%4==0&&code!=NA_STALE_OBSERVATION)||(sequence%4==1&&code!=NA_OK)) return 1;
            if(code==NA_OK) {
                const auto state=scheduler.get(task);
                if(state.state!=NA_TASK_STALE||state.result_status!=NA_STALE_OBSERVATION) return 1;
                scheduler.release(task); ++accepted;
            } else if(code!=NA_STALE_OBSERVATION||task) return 1;
            na_task_completion completion{}; if(scheduler.take(host,completion)!=NA_BUSY) return 1;
            ++races;
        }
        auto r=request(257); std::atomic<bool> go{false}; na_handle task=0; na_status code=NA_INTERNAL_ERROR;
        std::thread submitter([&] { while(!go.load()) std::this_thread::yield(); code=na_schedule_submit(runtime.handle(),agent,&r,&task); });
        go=true; life.event(host,lifecycle_event(NA_HOST_WORLD_CHANGED,1,4)); submitter.join();
        if(code==NA_OK) { if(scheduler.get(task).state!=NA_TASK_INVALIDATED) return 1; scheduler.release(task); }
        else if(code!=NA_INVALID_HANDLE||task) return 1;
        na_task_completion completion{}; if(scheduler.take(host,completion)!=NA_BUSY) return 1;
        scheduler.close(host);
        std::cout<<"{\"status\":\"passed\",\"observation_cases\":"<<races<<",\"simultaneous_races\":128,\"ordered_cases\":128,\"accepted_then_staled\":"<<accepted<<",\"world_races\":1,\"failures\":0}\n";
        return 0;
    } catch(const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; }
}
