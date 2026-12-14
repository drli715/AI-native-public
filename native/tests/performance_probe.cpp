// N25 public-SDK probes. This executable is a measuring host, not a game/VR claim.
#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#include "lifecycle_fixture.hpp"
#include "scheduler.hpp"
#include "memory.hpp"
#include "training_fixture.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
using namespace native_agent_c;
using Clock=std::chrono::steady_clock;
static std::uint64_t ns(Clock::duration d){return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();}
static std::uint64_t tick(){std::uint64_t n=0;check(na_monotonic_ns(&n));return n;}
static void must(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
static std::uint64_t memory(){PROCESS_MEMORY_COUNTERS_EX m{};m.cb=sizeof(m);must(K32GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m),sizeof(m))!=0,"process memory");return m.PrivateUsage;}
static unsigned threads(){unsigned n=0;const auto s=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);must(s!=INVALID_HANDLE_VALUE,"thread snapshot");THREADENTRY32 t{};t.dwSize=sizeof(t);if(Thread32First(s,&t))do{if(t.th32OwnerProcessID==GetCurrentProcessId())++n;}while(Thread32Next(s,&t));CloseHandle(s);return n;}
static void summary(std::vector<std::uint64_t> v,std::uint64_t limit=0){
    must(!v.empty(),"empty measurements");std::sort(v.begin(),v.end());const auto at=[&](double q){return v[static_cast<std::size_t>(std::ceil(v.size()*q))-1];};
    std::cout<<"{\"samples\":"<<v.size()<<",\"p50\":"<<at(.5)<<",\"p95\":"<<at(.95)<<",\"p99\":"<<at(.99)<<",\"max\":"<<v.back();
    if(limit){const auto failed=std::count_if(v.begin(),v.end(),[&](auto n){return n>limit;});std::cout<<",\"deadline\":"<<limit<<",\"deadline_violations\":"<<failed<<",\"deadline_violation_rate\":"<<double(failed)/v.size();}std::cout<<'}';
}
static std::vector<na_handle> setup(Runtime& r,Lifecycle& life,na_handle& host,unsigned count,unsigned sessions,std::vector<na_handle>& ss){
    (void)r;auto cfg=lifecycle_config();cfg.entity_count=count;for(unsigned i=0;i<count;++i)cfg.entities[i]={101+i,1+i};cfg.manifest.max_observation_age_ns=600000000000ULL;host=life.attach(cfg);
    for(unsigned i=0;i<sessions;++i)ss.push_back(life.session(host,{sizeof(na_session_config),2,1,0,i+1}));
    std::vector<na_handle> aa;for(unsigned i=0;i<count;++i){auto a=life.bind(ss[i%sessions],{sizeof(na_agent_binding),1,101+i,1+i});life.observe(a,lifecycle_observation(r.handle(),a,1));aa.push_back(a);}return aa;
}
static void minimal(){
    const auto b=memory();const auto tb=threads();const auto t=Clock::now();Runtime r(64);const auto elapsed=ns(Clock::now()-t);const auto info=r.info();const auto after=memory();const auto ta=threads();
    must(info.reserved_storage_bytes<=33554432,"core memory >32MiB");must(ta==tb,"runtime started background threads by default");
    std::cout<<"{\"status\":\"passed\",\"capacity\":64,\"initialized_core_owned_bytes\":"<<info.reserved_storage_bytes<<",\"initialize_ns\":"<<elapsed<<",\"private_before\":"<<b<<",\"private_after\":"<<after<<",\"threads_before\":"<<tb<<",\"threads_after\":"<<ta<<",\"network_observation\":\"not captured by this probe; startup source/dependency audit required\"}\n";
}
static void turn(const std::filesystem::path& out){
    Runtime r(64);Lifecycle life(r);Scheduler scheduler(r);na_handle host=0;std::vector<na_handle> ss;auto aa=setup(r,life,host,64,16,ss);
    auto cfg=scheduler_defaults();cfg.host_ready_limit=128;scheduler.open(host,cfg);
    WorkerPool pool(r,cfg,[](const na_task_work& w,const WorkStopToken&,na_task_result& result){result.output_size=w.input_size;std::memcpy(result.output,w.input,w.input_size);});
    auto event=lifecycle_event(NA_HOST_PAUSE,1,3);life.event(host,event);na_schedule_request request{};request.struct_size=sizeof(request);request.observation_sequence=1;request.deadline_monotonic_ns=tick()+1000000000ULL;request.budget_ns=20000000;
    const auto id=scheduler.submit(aa[0],request);na_task_completion paused{};
    must(scheduler.take(host,paused)==NA_PAUSED,"paused host received work");
    must(scheduler.get(id).state==NA_TASK_QUEUED,"paused task executed");scheduler.cancel(id);scheduler.release(id);
    event=lifecycle_event(NA_HOST_RESUME,2,3);life.event(host,event);
    std::ofstream raw(out/"turn.csv");raw<<"round,agent,event_ns,submitted_ns,started_ns,finished_ns,accepted_ns\n";
    std::vector<std::uint64_t> latency,queue,execution;unsigned qpeak=0;
    for(unsigned round=0;round<100;++round){
        event=lifecycle_event(NA_HOST_FRAME,round+3,3);event.host_tick=round+1;event.simulation_ns=(round+1)*1000000000ULL;life.event(host,event);const auto start=tick();
        for(unsigned i=0;i<64;++i){request.deadline_monotonic_ns=start+1000000000ULL;request.input_size=1024;std::memcpy(request.input,&i,sizeof(i));(void)scheduler.submit(aa[i],request);}
        unsigned done=0;while(done<64){must(tick()-start<2000000000ULL,"turn timeout");na_task_completion c{};auto code=scheduler.take(host,c);if(code==NA_BUSY){std::this_thread::yield();continue;}check(code);const auto accepted=tick();unsigned actor=999;std::memcpy(&actor,c.output,sizeof(actor));must(actor<64&&c.info.identity.agent_id==aa[actor]&&c.output_size==1024,"turn result mismatch");
            latency.push_back(accepted-start);queue.push_back(c.info.started_monotonic_ns-c.info.submitted_monotonic_ns);execution.push_back(c.info.finished_monotonic_ns-c.info.started_monotonic_ns);raw<<round<<','<<actor<<','<<start<<','<<c.info.submitted_monotonic_ns<<','<<c.info.started_monotonic_ns<<','<<c.info.finished_monotonic_ns<<','<<accepted<<'\n';scheduler.release(c.info.task);++done;}
        qpeak=std::max(qpeak,scheduler.stats(host).outstanding_peak);
    }
    must(life.host_info(host).simulation_ns==100000000000ULL,"simulation time step");pool.stop();pool.join();scheduler.close(host);for(auto s:ss)life.close_session(s);life.detach(host);
    auto sorted=latency;std::sort(sorted.begin(),sorted.end());const bool pass=sorted[6335]<=100000000;
    std::cout<<"{\"status\":\""<<(pass?"passed":"failed")<<"\",\"agents\":64,\"sessions\":16,\"rounds\":100,\"pause_step_simulation_time\":true,\"dispatch_ns\":";summary(latency,100000000);std::cout<<",\"queue_ns\":";summary(queue);std::cout<<",\"policy_execution_ns\":";summary(execution);std::cout<<",\"queue_peak\":"<<qpeak<<",\"failed\":0,\"dropped\":0}\n";
}
static na_memory_query query(){na_memory_query q{};q.struct_size=sizeof(q);q.scope=NA_MEMORY_SESSION;std::strcpy(q.key,"counter");return q;}
static void contention(const std::filesystem::path& out){
    std::ofstream raw(out/"contention.csv"),queue_raw(out/"queues.csv");raw<<"agents,sessions,tier,thread,iteration,read_ns,write_ns,lock_ns,status\n";queue_raw<<"agents,sessions,tier,monotonic_ns,ordinary_pending,critical_pending,oldest_unconfirmed_age_ns\n";std::mutex output_mutex;std::cout<<"{\"status\":\"passed\",\"classification\":\"public_ABI_CPU_memory_and_persistent_journal\",\"gradients\":[";bool first=true;
    for(unsigned count:{1u,4u,16u,64u})for(unsigned sessions:{1u,4u,16u})for(unsigned tier:{0u,2u}){
        // A live Agent belongs to one session. Measure the feasible gradients;
        // the requested agent counts never mean idle placeholder sessions.
        if(sessions>count){continue;}
        // A live Agent belongs to one session. Measure the feasible gradients;
        // the requested agent counts never mean idle placeholder sessions.
        if(sessions>count){continue;}
        Runtime r(64);Lifecycle life(r);Memory store(r);na_handle host=0;std::vector<na_handle> ss;auto aa=setup(r,life,host,count,sessions,ss);
        const auto path=out/(std::to_string(count)+"-"+std::to_string(sessions)+"-"+std::to_string(tier));na_memory_config mc{};mc.struct_size=sizeof(mc);std::strcpy(mc.directory,path.u8string().c_str());store.open(host,mc);
        // Every configured session is active, even when fewer workers than sessions.
        std::vector<na_handle> representatives;for(unsigned s=0;s<sessions;++s){na_handle a=0;if(s<count)a=aa[s];else{a=life.bind(ss[s],{sizeof(na_agent_binding),1,101,1});}representatives.push_back(a);store.bind(a,{sizeof(na_memory_identity),0,100+s,1000+s});na_memory_update u{};u.struct_size=sizeof(u);u.scope=2;u.tier=tier;u.value_size=8;std::strcpy(u.key,"counter");store.put(a,u);}
        for(unsigned i=sessions;i<count;++i)store.bind(aa[i],{sizeof(na_memory_identity),0,100+i%sessions,2000+i});
        std::vector<std::uint64_t> reads,writes,locks,queue_ages;std::vector<unsigned> done(count),conflicts(count),backpressure(count);std::atomic<unsigned> ready{0},errors{0};std::atomic<bool> go{false},monitor_done{false};std::vector<std::thread> workers;const auto started=Clock::now();
        std::thread monitor([&]{try{while(!monitor_done||queue_ages.empty()){const auto s=store.stats(host);queue_ages.push_back(s.oldest_pending_ns);queue_raw<<count<<','<<sessions<<','<<tier<<','<<tick()<<','<<s.ordinary_pending<<','<<s.critical_pending<<','<<s.oldest_pending_ns<<'\n';std::this_thread::sleep_for(std::chrono::milliseconds(1));}}catch(...){++errors;}});
        for(unsigned i=0;i<count;++i)workers.emplace_back([&,i]{++ready;while(!go)std::this_thread::yield();try{for(unsigned n=0;n<200;){auto t=Clock::now();auto v=store.get(aa[i],query());const auto read_ns=ns(Clock::now()-t);std::uint64_t value=0;std::memcpy(&value,v.data,8);++value;na_memory_update u{};u.struct_size=sizeof(u);u.scope=2;u.tier=tier;u.value_size=8;u.expected_version=v.version;std::strcpy(u.key,"counter");std::memcpy(u.data,&value,8);na_memory_receipt receipt{};receipt.struct_size=sizeof(receipt);t=Clock::now();auto code=na_memory_put(r.handle(),aa[i],&u,&receipt);const auto write_ns=ns(Clock::now()-t);
            {std::lock_guard<std::mutex> guard(output_mutex);raw<<count<<','<<sessions<<','<<tier<<','<<i<<','<<n<<','<<read_ns<<','<<write_ns<<','<<receipt.lock_wait_ns<<','<<code<<'\n';reads.push_back(read_ns);writes.push_back(write_ns);if(code==NA_OK)locks.push_back(receipt.lock_wait_ns);}
            if(code==NA_OK){++done[i];++n;}else if(code==NA_CONFLICT)++conflicts[i];else if(code==NA_BACKPRESSURE){++backpressure[i];std::this_thread::yield();}else{++errors;break;}}}catch(...){++errors;}});
        while(ready<count){std::this_thread::yield();}
        go=true;for(auto& t:workers)t.join();monitor_done=true;monitor.join();store.flush(host);const auto elapsed=ns(Clock::now()-started);must(errors==0,"contention error");for(auto n:done)must(n==200,"starved Agent");std::uint64_t total=0;for(auto a:representatives){const auto v=store.get(a,query());std::uint64_t n=0;std::memcpy(&n,v.data,8);total+=n;}must(total==count*200,"lost CAS writes");auto st=store.stats(host);store.close(host);const auto reopen_start=Clock::now();store.open(host,mc);const auto reopen_ns=ns(Clock::now()-reopen_start);std::vector<std::uint64_t> persisted_reads;std::uint64_t recovered=0;
        for(unsigned s=0;s<sessions;++s){auto a=representatives[s];store.bind(a,{sizeof(na_memory_identity),0,100+s,1000+s});na_memory_value v{};v.struct_size=sizeof(v);auto q=query();auto t=Clock::now();auto code=na_memory_get(r.handle(),a,&q,&v);persisted_reads.push_back(ns(Clock::now()-t));must(code==(tier?NA_OK:NA_NOT_FOUND),"persistent versus volatile restore");if(code==NA_OK){std::uint64_t n=0;std::memcpy(&n,v.data,8);recovered+=n;}}must(recovered==(tier?total:0),"confirmed data lost");
        if(!first){std::cout<<',';}
        first=false;std::cout<<"{\"agents\":"<<count<<",\"sessions\":"<<sessions<<",\"tier\":"<<tier<<",\"operations\":"<<total<<",\"wall_ns\":"<<elapsed<<",\"throughput_ops_s\":"<<double(total)*1e9/elapsed<<",\"fairness_min_completed\":200,\"fairness_max_completed\":200,\"memory_read_ns\":";summary(reads);std::cout<<",\"write_ns\":";summary(writes);std::cout<<",\"lock_wait_ns\":";summary(locks);std::cout<<",\"oldest_unconfirmed_age_ns\":";summary(queue_ages);std::cout<<",\"queue_sample_target_period_ns\":1000000,\"queue_age_scope\":\"oldest queued or flushing event until durable acknowledgement; includes disk IO, not pure CPU queue wait\",\"reopen_ns\":"<<reopen_ns<<",\"restored_lookup_ns\":";summary(persisted_reads);std::cout<<",\"recovered_total\":"<<recovered<<",\"ordinary_queue_peak\":"<<st.ordinary_peak<<",\"critical_queue_peak\":"<<st.critical_peak<<",\"conflicts\":";unsigned c=0,b=0;for(auto n:conflicts)c+=n;for(auto n:backpressure)b+=n;std::cout<<c<<",\"backpressure\":"<<b<<'}';store.close(host);for(auto s:ss)life.close_session(s);life.detach(host);
    }std::cout<<"],\"failed\":0,\"dropped\":0}\n";
}
static void inference(const std::filesystem::path& out){
    const auto start=Clock::now();const auto package=Learning::train(learning_example::request());const auto training_ns=ns(Clock::now()-start);learning_example::save((out/"trained.bin").string().c_str(),package);const auto t=Clock::now();const auto context=Learning::open(learning_example::config());Learning::add(context,learning_example::initial());auto info=Learning::activate(context,1,0);const auto report=Learning::add(context,package);must(report.accepted&&report.mse<=.001,"trained model quality");info=Learning::activate(context,2,info.generation);const auto cold_ns=ns(Clock::now()-t);
    std::vector<std::uint64_t> preprocessing,copying,predictions,output,switching;na_weight_input input{};input.struct_size=sizeof(input);input.feature_count=2;double sum=0;
    for(unsigned i=0;i<20000;++i){auto begin=Clock::now();const double x=double(i%8)/4-.863,y=double(i%4)/4-.739;preprocessing.push_back(ns(Clock::now()-begin));begin=Clock::now();input.features[0]=x;input.features[1]=y;copying.push_back(ns(Clock::now()-begin));begin=Clock::now();auto lease=Learning::acquire(context);auto result=Learning::predict(context,lease,input);Learning::release(context,lease);predictions.push_back(ns(Clock::now()-begin));begin=Clock::now();must(std::abs(result.value-(.7*x-.4*y+.2))<1e-6,"prediction not trained weights");sum+=result.value;output.push_back(ns(Clock::now()-begin));if(i%100==0){begin=Clock::now();info=Learning::activate(context,2,info.generation);switching.push_back(ns(Clock::now()-begin));}}
    Learning::close(context);std::cout<<"{\"status\":\"passed\",\"qualified_realtime_coexistence\":false,\"scope\":\"CPU trained-model numerical/stage pilot only; four 30-minute coexistence modes not executed\",\"model\":\"2-feature float64 trained linear model\",\"steps\":"<<package.training_steps<<",\"mse\":"<<report.mse<<",\"checksum\":"<<sum<<",\"training_ns\":"<<training_ns<<",\"cold_open_register_activate_ns\":"<<cold_ns<<",\"preprocess_ns\":";summary(preprocessing);std::cout<<",\"input_copy_ns\":";summary(copying);std::cout<<",\"inference_ns\":";summary(predictions,1000000);std::cout<<",\"output_ns\":";summary(output);std::cout<<",\"activation_ns\":";summary(switching);std::cout<<",\"VRAM_bytes\":0,\"GPU_used\":false,\"private_bytes\":"<<memory()<<"}\n";
}
int wmain(int argc,wchar_t** argv){try{if(argc!=3)return 2;const std::wstring mode=argv[1];const auto out=std::filesystem::absolute(argv[2]);if(mode==L"minimal")minimal();else if(mode==L"turn")turn(out);else if(mode==L"contention")contention(out);else if(mode==L"inference")inference(out);else return 2;return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
