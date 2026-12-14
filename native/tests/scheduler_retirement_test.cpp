#include "lifecycle_fixture.hpp"
#include "scheduler.hpp"
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

// Public callers race endpoint close/reopen and Runtime retirement. No private
// queue hooks or relaxed legacy assertions are used to coordinate admission.
int main() {
    std::atomic<unsigned> failures{0},queries{0};
    unsigned reopened=0,fresh=0;
    for(unsigned round=0;round<32;++round) {
        na_runtime_config config{sizeof(config),1,4,64}; na_handle runtime=0,host=0;
        auto hc=lifecycle_config(); const auto sc=native_agent_c::scheduler_defaults();
        if(na_runtime_create(&config,&runtime)||na_host_attach(runtime,&hc,&host)||na_scheduler_open(runtime,host,&sc)) return 1;
        std::atomic<unsigned> ready{0},progress{0}; std::atomic<bool> go{false};
        std::vector<std::thread> readers;
        for(unsigned t=0;t<4;++t) readers.emplace_back([&] {
            ++ready; while(!go.load()) std::this_thread::yield();
            for(unsigned i=0;i<2000;++i) {
                na_scheduler_stats_data stats{}; stats.struct_size=sizeof(stats);
                const auto status=na_scheduler_stats(runtime,host,&stats);
                if((status!=NA_OK&&status!=NA_INVALID_HANDLE)||(status==NA_OK&&(stats.host_count!=1||stats.outstanding))) ++failures;
                na_task_work work{}; work.struct_size=sizeof(work);
                const auto claim=na_schedule_claim(runtime,NA_CPU_LANE,&work);
                if(claim!=NA_BUSY&&claim!=NA_INVALID_HANDLE&&claim!=NA_OPERATION_CANCELLED) ++failures;
                ++queries; ++progress;
            }
        });
        while(ready.load()!=4) std::this_thread::yield();
        go=true; while(progress.load()<100) std::this_thread::yield();
        for(unsigned i=0;i<8;++i) {
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            na_status code=NA_BUSY;
            while((code=na_scheduler_close(runtime,host))==NA_BUSY&&std::chrono::steady_clock::now()<deadline) std::this_thread::yield();
            if(code!=NA_OK||na_scheduler_open(runtime,host,&sc)!=NA_OK) ++failures;
            else ++reopened;
        }
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        na_status code=NA_BUSY;
        while((code=na_runtime_destroy(runtime))==NA_BUSY&&std::chrono::steady_clock::now()<deadline) std::this_thread::yield();
        if(code!=NA_OK) ++failures;
        // Old endpoint callers may still be returning, while fresh identities
        // are installed. They must never see or decrement another generation.
        for(unsigned i=0;i<16;++i) {
            na_handle current=0; config.max_agents=17+i;
            if(na_runtime_create(&config,&current)!=NA_OK||current==runtime) { ++failures; continue; }
            na_runtime_info info{sizeof(info),0,0};
            if(na_runtime_get_info(current,&info)!=NA_OK||info.capacity!=config.max_agents||na_runtime_destroy(current)!=NA_OK) ++failures;
            ++fresh;
        }
        for(auto& reader:readers) reader.join();
        na_scheduler_stats_data stale{}; stale.struct_size=sizeof(stale);
        if(na_scheduler_stats(runtime,host,&stale)!=NA_INVALID_HANDLE) ++failures;
    }
    std::cout<<"{\"status\":\""<<(failures?"failed":"passed")<<"\",\"reader_pairs\":"<<queries
             <<",\"endpoint_reopens\":"<<reopened<<",\"fresh_runtime_checks\":"<<fresh<<",\"failures\":"<<failures<<"}\n";
    return failures?1:0;
}
