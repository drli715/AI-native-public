#include "native_agent/c_api.h"
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>
int main() {
    na_runtime_config config{sizeof(config),1,0,64};
    na_handle runtime=0;
    if (na_runtime_create(&config,&runtime)) return 1;
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int t=0;t<8;++t) workers.emplace_back([&] {
        for (int i=0;i<500;++i) {
            na_handle agent=0;
            if (na_agent_reserve(runtime,&agent)!=NA_OK || na_agent_release(runtime,agent)!=NA_OK) ++failures;
        }
    });
    for (auto& worker:workers) worker.join();
    workers.clear();
    std::atomic<bool> start{false};
    for (int t=0;t<8;++t) workers.emplace_back([&] {
        while (!start.load()) std::this_thread::yield();
        for (int i=0;i<500;++i) {
            na_runtime_info info{sizeof(info),0,0};
            auto status=na_runtime_get_info(runtime,&info);
            if (status!=NA_OK && status!=NA_INVALID_HANDLE) ++failures;
        }
    });
    start=true;
    if (na_runtime_destroy(runtime)!=NA_OK) ++failures;
    for (auto& worker:workers) worker.join();
    na_runtime_info info{sizeof(info),0,0};
    if (na_runtime_get_info(runtime,&info)!=NA_INVALID_HANDLE) ++failures;
    std::cout << "8x500 concurrent lifecycle operations and 8x500 destroy-race queries; failures=" << failures << '\n';
    return failures ? 1 : 0;
}
