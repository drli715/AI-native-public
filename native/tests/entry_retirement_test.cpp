#include "native_agent/c_api.h"
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>
int main() {
    std::atomic<unsigned> failures{0};
    unsigned checked=0;
    for(unsigned round=0;round<32;++round) {
        na_runtime_config config{sizeof(config),1,0,64}; na_handle old=0;
        if(na_runtime_create(&config,&old)!=NA_OK) return 1;
        std::atomic<unsigned> ready{0},destroyed{0}; std::atomic<bool> go{false}; std::vector<std::thread> readers;
        for(unsigned t=0;t<8;++t) readers.emplace_back([&] {
            ++ready; while(!go.load()) { std::this_thread::yield(); }
            for(unsigned i=0;i<1000;++i) {
                na_runtime_info info{sizeof(info),0,0}; const auto code=na_runtime_get_info(old,&info);
                if((code!=NA_OK&&code!=NA_INVALID_HANDLE)||(code==NA_OK&&info.capacity!=64)) ++failures;
            }
        });
        while(ready.load()!=8) { std::this_thread::yield(); } go=true;
        auto destroy=[&] { const auto code=na_runtime_destroy(old); if(code==NA_OK) ++destroyed; else if(code!=NA_INVALID_HANDLE) ++failures; };
        std::thread first(destroy),second(destroy); first.join(); second.join();
        for(unsigned i=0;i<64;++i) {
            config.max_agents=17+i%13; na_handle current=0;
            if(na_runtime_create(&config,&current)!=NA_OK||current==old) { ++failures; continue; }
            na_runtime_info info{sizeof(info),0,0};
            if(na_runtime_get_info(current,&info)!=NA_OK||info.capacity!=config.max_agents||na_runtime_destroy(current)!=NA_OK) ++failures;
            ++checked;
        }
        for(auto& reader:readers) { reader.join(); }
        na_runtime_info stale{sizeof(stale),0,0};
        if(destroyed.load()!=1||na_runtime_get_info(old,&stale)!=NA_INVALID_HANDLE) ++failures;
    }
    std::cout<<"{\"status\":\""<<(failures?"failed":"passed")<<"\",\"reader_queries\":256000,\"fresh_runtime_checks\":"<<checked<<",\"failures\":"<<failures<<"}\n";
    return failures?1:0;
}
