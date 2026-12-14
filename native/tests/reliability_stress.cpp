// Repeated real acceptance assertions in ONE instrumented process; no retries.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include "../../tools/native/n26/allocation_tracker.hpp"
#include "lifecycle_fixture.hpp"
#include "memory.hpp"
#include <array>
#include <cstring>
#include <vector>
#include <thread>
#ifndef N26_MAX_PRESSURE_SECONDS
#define N26_MAX_PRESSURE_SECONDS 1800
#endif
int n26_scheduler_submission_race_entry();
int n26_scheduler_retirement_entry();
int n26_memory_api_entry();
int n26_cooperation_entry();
int n26_debug_entry();
int n26_learning_entry();
int n26_recovery_entry();
int n26_lifecycle_entry();
namespace {
using Clock=std::chrono::steady_clock;
namespace fs=std::filesystem;
struct Case { const char* name; int (*run)(); };
const Case cases[]={
    {"scheduler_submission_race",n26_scheduler_submission_race_entry},
    {"scheduler_retirement",n26_scheduler_retirement_entry},
    {"memory_api",n26_memory_api_entry},{"cooperation",n26_cooperation_entry},
    {"debug",n26_debug_entry},{"learning",n26_learning_entry},
    {"recovery",n26_recovery_entry},{"lifecycle",n26_lifecycle_entry}};
std::uint64_t allocated_bytes() {
    return n26_allocations::live_bytes.load();
}
struct Resources { std::uint64_t bytes; DWORD handles; unsigned threads; std::uint64_t allocated; };
Resources resources() {
    PROCESS_MEMORY_COUNTERS_EX m{};m.cb=sizeof(m);DWORD handles=0;
    if(!K32GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m),sizeof(m))||!GetProcessHandleCount(GetCurrentProcess(),&handles)) throw std::runtime_error("resource query");
    auto h=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    if(h==INVALID_HANDLE_VALUE) throw std::runtime_error("thread snapshot");
    THREADENTRY32 t{};t.dwSize=sizeof(t);unsigned threads=0;
    if(Thread32First(h,&t)) do {if(t.th32OwnerProcessID==GetCurrentProcessId())++threads;}while(Thread32Next(h,&t));
    CloseHandle(h);return {static_cast<std::uint64_t>(m.PrivateUsage),handles,threads,allocated_bytes()};
}
int persistent_pressure(const fs::path& root,Clock::time_point start,unsigned seconds){
    using namespace native_agent_c;
    Runtime rt(32);Lifecycle life(rt);Memory memory(rt);auto hc=lifecycle_config();hc.entity_count=16;
    for(unsigned i=0;i<16;++i)hc.entities[i]={101+i,1+i};
    const auto host=life.attach(hc);std::array<na_handle,16> agents{};
    for(unsigned s=0;s<4;++s){const auto session=life.session(host,{sizeof(na_session_config),NA_GAMER_DIRECTION,3,0,20+s});for(unsigned j=0;j<4;++j)agents[s*4+j]=life.bind(session,{sizeof(na_agent_binding),3,101+s*4+j,1+s*4+j});}
    na_memory_config config{};config.struct_size=sizeof(config);config.max_entries=128;
    const auto directory=(root/"persistent-memory").u8string();if(directory.size()>=sizeof(config.directory))throw std::runtime_error("memory path");std::strcpy(config.directory,directory.c_str());memory.open(host,config);
    for(unsigned i=0;i<16;++i)memory.bind(agents[i],{sizeof(na_memory_identity),0,100+i/4,1000+i});
    auto query=[](const char* key,unsigned scope){na_memory_query q{};q.struct_size=sizeof(q);q.scope=scope;std::strcpy(q.key,key);return q;};
    auto update=[](const char* key,unsigned scope,std::uint64_t version,std::uint64_t value){na_memory_update u{};u.struct_size=sizeof(u);u.scope=scope;u.expected_version=version;u.value_size=8;std::strcpy(u.key,key);std::memcpy(u.data,&value,8);return u;};
    std::array<std::array<char,32>,8> private_keys{};
    for(unsigned s=0;s<4;++s){memory.put(agents[s*4],update("cas",NA_MEMORY_SESSION,0,0));memory.put(agents[s*4],update("marker",NA_MEMORY_SESSION,0,0x4e323600ULL+s));}
    for(unsigned w=0;w<8;++w){const auto key="private-"+std::to_string(w);std::strcpy(private_keys[w].data(),key.c_str());memory.put(agents[w],update(private_keys[w].data(),NA_MEMORY_ACTOR,0,w));}
    std::atomic<bool> stop{false};std::atomic<unsigned> failure{0};std::atomic<std::uint64_t> commits{0},reads{0},conflicts{0};std::vector<std::thread> workers;
    auto fail=[&](unsigned code){unsigned empty=0;failure.compare_exchange_strong(empty,code);stop=true;};
    for(unsigned w=0;w<8;++w)workers.emplace_back([&,w]{unsigned step=0;while(!stop.load()){const auto s=(step++)%4;const auto a=agents[s*4+w%4];auto q=query("cas",NA_MEMORY_SESSION);na_memory_value v{};v.struct_size=sizeof(v);auto rc=na_memory_get(rt.handle(),a,&q,&v);if(rc){fail(100+rc);break;}std::uint64_t count=0;std::memcpy(&count,v.data,8);if(v.value_size!=8||count+1!=v.version){fail(201);break;}auto u=update("cas",NA_MEMORY_SESSION,v.version,count+1);na_memory_receipt receipt{};receipt.struct_size=sizeof(receipt);rc=na_memory_put(rt.handle(),a,&u,&receipt);if(rc==NA_OK){if(receipt.version!=v.version+1){fail(202);break;}++commits;}else if(rc==NA_CONFLICT)++conflicts;else{fail(300+rc);break;}}});
    for(unsigned w=0;w<4;++w)workers.emplace_back([&,w]{while(!stop.load()){for(unsigned s=0;s<4&&!stop.load();++s){auto q=query("marker",NA_MEMORY_SESSION);na_memory_value v{};v.struct_size=sizeof(v);auto rc=na_memory_get(rt.handle(),agents[s*4+w],&q,&v);std::uint64_t marker=0;std::memcpy(&marker,v.data,8);if(rc||v.value_size!=8||marker!=0x4e323600ULL+s){fail(401);break;}q=query(private_keys[0].data(),NA_MEMORY_ACTOR);v.struct_size=sizeof(v);if(na_memory_get(rt.handle(),agents[1],&q,&v)!=NA_NOT_FOUND){fail(402);break;}++reads;}}});
    Resources low{};bool baseline=false;unsigned pbad=0,hbad=0,tbad=0,samples=0;auto next=Clock::now();
    try{while(!stop.load()&&Clock::now()-start<std::chrono::seconds(seconds)){
        if(Clock::now()>=next){next=Clock::now()+std::chrono::seconds(1);const auto v=resources();const auto elapsed=std::chrono::duration<double>(Clock::now()-start).count();
            if(elapsed>=60){if(!baseline){low=v;baseline=true;}low.bytes=std::min(low.bytes,v.bytes);low.handles=std::min(low.handles,v.handles);low.threads=std::min(low.threads,v.threads);pbad=v.bytes>low.bytes+67108864ULL?pbad+1:0;hbad=v.handles>low.handles+8?hbad+1:0;tbad=v.threads>low.threads+8?tbad+1:0;}
            ++samples;std::cout<<"N26 {\"event\":\"resources\",\"phase\":\"persistent\",\"sample\":"<<samples<<",\"elapsed_seconds\":"<<elapsed<<",\"private_bytes\":"<<v.bytes<<",\"tracked_live_bytes\":"<<v.allocated<<",\"tracked_live_count\":"<<n26_allocations::live_count.load()<<",\"tracking_overflow\":"<<n26_allocations::overflow.load()<<",\"handles\":"<<v.handles<<",\"threads\":"<<v.threads<<",\"commits\":"<<commits.load()<<",\"reads\":"<<reads.load()<<",\"conflicts\":"<<conflicts.load()<<",\"private_growth_strikes\":"<<pbad<<",\"handle_growth_strikes\":"<<hbad<<",\"thread_growth_strikes\":"<<tbad<<"}"<<std::endl;
            if(pbad>=3||hbad>=3||tbad>=3||n26_allocations::overflow.load())fail(501);
        }std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }}catch(...){stop=true;for(auto& t:workers)t.join();throw;}
    stop=true;for(auto& t:workers)t.join();
    if(failure.load()){std::cout<<"N26 {\"event\":\"failure\",\"reason\":\"persistent_assertion_or_growth\",\"code\":"<<failure.load()<<"}"<<std::endl;return 20;}
    std::uint64_t sum=0;for(unsigned s=0;s<4;++s){const auto value=memory.get(agents[s*4],query("cas",NA_MEMORY_SESSION));sum+=value.version-1;}
    if(sum!=commits.load())throw std::runtime_error("lost or duplicated committed CAS effects");
    memory.close(host);life.detach(host);
    std::cout<<"N26 {\"event\":\"persistent_complete\",\"confirmed_commits\":"<<sum<<",\"reads\":"<<reads.load()<<",\"conflicts\":"<<conflicts.load()<<",\"duplicate_or_lost_effects\":0,\"failure\":0}"<<std::endl;return 0;
}
}
int wmain(int argc,wchar_t** argv) {try {
    if(argc==2&&std::wstring(argv[1])==L"--capabilities"){
        std::cout<<"{\"tool_version\":\"0.26.3\",\"max_seconds\":"<<N26_MAX_PRESSURE_SECONDS<<",\"cases\":8,\"asan_loaded\":"<<(GetModuleHandleW(L"clang_rt.asan_dynamic-x86_64.dll")?"true":"false")<<"}"<<std::endl;return 0;
    }
#ifdef N26_ENABLE_SUPERVISOR_PROBES
    if(argc==3&&std::wstring(argv[1])==L"--watchdog-probe"){
        const auto delay=std::stoul(argv[2]);if(delay>10)return 2;
        std::this_thread::sleep_for(std::chrono::seconds(delay));return 0;
    }
    if(argc==3&&std::wstring(argv[1])==L"--exit-probe"){
        const auto code=std::stoul(argv[2]);return code>=10&&code<=64?static_cast<int>(code):2;
    }
#endif
    if(argc!=3&&argc!=4)return 2;
    const bool legacy=argc==4&&std::wstring(argv[3])==L"legacy";
    const auto seconds=std::stoul(argv[1]);
    if(!seconds||seconds>N26_MAX_PRESSURE_SECONDS)throw std::runtime_error("duration must be 1.."+std::to_string(N26_MAX_PRESSURE_SECONDS)+" seconds");
    const auto root=fs::weakly_canonical(fs::absolute(argv[2]));
    fs::create_directories(root);if(!fs::is_empty(root))throw std::runtime_error("fresh owned directory required");
    const auto start=Clock::now();unsigned sweep=0,completed=0,pbad=0,hbad=0,tbad=0;Resources low{};bool baseline=false;
    n26_allocations::install();
    do {
        ++sweep;
        for(const auto& item:cases) {
            const auto work=root/(std::to_string(sweep)+"-"+item.name);
            if(!fs::create_directory(work))throw std::runtime_error("fresh case required");
            fs::current_path(work);
            std::cout<<"N26 {\"event\":\"case_begin\",\"sweep\":"<<sweep<<",\"case\":\""<<item.name<<"\"}"<<std::endl;
            const auto heap_before=allocated_bytes();
            const auto code=item.run();fs::current_path(root);
            std::cout<<"N26 {\"event\":\"case_end\",\"sweep\":"<<sweep<<",\"case\":\""<<item.name<<"\",\"exit_code\":"<<code<<"}"<<std::endl;
            if(code)return 10; // Preserve failure data and never start another case.
            ++completed;
            // Only this successful disposable case; resolved absolute parent
            // must equal the fresh run root. Never delete a failed case/root.
            if(fs::weakly_canonical(work).parent_path()!=root||work==root)throw std::runtime_error("cleanup containment");
            fs::remove_all(work);
            std::cout<<"N26 {\"event\":\"case_heap\",\"sweep\":"<<sweep<<",\"case\":\""<<item.name<<"\",\"allocated_before\":"<<heap_before<<",\"allocated_after\":"<<allocated_bytes()<<"}"<<std::endl;
        }
        const auto v=resources();const auto elapsed=std::chrono::duration<double>(Clock::now()-start).count();
        if(elapsed>=60) {
            if(!baseline){low=v;baseline=true;}
            low.bytes=std::min(low.bytes,v.bytes);low.handles=std::min(low.handles,v.handles);low.threads=std::min(low.threads,v.threads);
            pbad=v.bytes>low.bytes+67108864ULL?pbad+1:0;hbad=v.handles>low.handles+8?hbad+1:0;tbad=v.threads>low.threads+8?tbad+1:0;
        }
        std::cout<<"N26 {\"event\":\"resources\",\"sweep\":"<<sweep<<",\"elapsed_seconds\":"<<elapsed<<",\"completed_cases\":"<<completed<<",\"private_bytes\":"<<v.bytes<<",\"asan_allocated_bytes\":"<<v.allocated<<",\"handles\":"<<v.handles<<",\"threads\":"<<v.threads<<",\"private_growth_strikes\":"<<pbad<<",\"handle_growth_strikes\":"<<hbad<<",\"thread_growth_strikes\":"<<tbad<<"}"<<std::endl;
        if(pbad>=3||hbad>=3||tbad>=3){std::cout<<"N26 {\"event\":\"failure\",\"reason\":\"sustained_resource_growth\"}"<<std::endl;return 11;}
        if(!legacy)break;
    }while(Clock::now()-start<std::chrono::seconds(seconds));
    if(!legacy){
        const auto before=allocated_bytes();const auto rc=persistent_pressure(root,start,seconds);if(rc)return rc;
        const auto after=allocated_bytes();
        std::cout<<"N26 {\"event\":\"teardown\",\"tracked_live_before\":"<<before<<",\"tracked_live_after\":"<<after<<",\"tracking_overflow\":"<<n26_allocations::overflow.load()<<"}"<<std::endl;
        if(after>before+4096||n26_allocations::overflow.load())throw std::runtime_error("post-teardown tracked allocation growth");
    }
    std::cout<<"N26 {\"event\":\"complete\",\"sweeps\":"<<sweep<<",\"completed_cases\":"<<completed<<",\"elapsed_seconds\":"<<std::chrono::duration<double>(Clock::now()-start).count()<<"}"<<std::endl;return 0;
}catch(const std::exception& e){std::cerr<<"N26 driver failure: "<<e.what()<<std::endl;return 12;}}
