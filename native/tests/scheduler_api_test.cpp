#include "lifecycle_fixture.hpp"
#include "scheduler.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <thread>
#include <vector>
using namespace native_agent_c;
namespace {
unsigned checks=0;
const char* last_check="initialization";
void require(bool value,const char* label) { ++checks; if(!value) throw std::runtime_error(label); last_check=label; }
std::uint64_t now() { std::uint64_t value=0; check(na_monotonic_ns(&value)); return value; }
template<class F> void until(F f) {
    const auto end=now()+3000000000ULL;
    while(!f()) { if(now()>=end) throw std::runtime_error("public scheduler wait timeout"); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
}
struct Fixture {
    Runtime runtime{64}; Lifecycle life{runtime}; Scheduler scheduler{runtime};
    na_handle host=0,session=0; std::vector<na_handle> agents; std::uint64_t sequence=0;
    explicit Fixture(const na_scheduler_config& c=scheduler_defaults()) {
        auto hc=lifecycle_config(); hc.entity_count=16;
        for(unsigned i=0;i<16;++i) hc.entities[i]={101+i,1+i};
        host=life.attach(hc); session=life.session(host,{sizeof(na_session_config),NA_GAMER_DIRECTION,NA_PLAYER,0,1});
        for(unsigned i=0;i<16;++i) {
            const auto a=life.bind(session,{sizeof(na_agent_binding),NA_PLAYER,101+i,1+i}); agents.push_back(a);
            life.observe(a,lifecycle_observation(runtime.handle(),a,1));
        }
        scheduler.open(host,c);
    }
    na_schedule_request request(unsigned agent=0,unsigned lane=0) {
        na_schedule_request r{}; r.struct_size=sizeof(r); r.lane=lane; r.priority=1; r.input_size=16;
        r.observation_sequence=life.agent_info(agents[agent]).observation_sequence; r.deadline_monotonic_ns=now()+5000000000ULL; r.budget_ns=500000000; r.input[0]=42; return r;
    }
    na_task_work claim(unsigned lane=0) { na_task_work w{}; check(scheduler.claim(lane,w)); return w; }
    void complete(const na_task_work& w) { na_task_result result{}; result.struct_size=sizeof(result); result.output_size=w.input_size; std::copy_n(w.input,w.input_size,result.output); scheduler.complete(w.lease,result); }
    void event(unsigned type,unsigned world=3) { life.event(host,lifecycle_event(type,++sequence,world)); }
};
void layout_and_protocol() {
    static_assert(sizeof(na_scheduler_config)==48&&sizeof(na_schedule_request)==1064&&sizeof(na_task_info)==152);
    static_assert(sizeof(na_task_work)==1192&&sizeof(na_task_result)==1040&&sizeof(na_task_completion)==1184&&sizeof(na_scheduler_stats_data)==80);
    static_assert(offsetof(na_schedule_request,input)==40&&offsetof(na_task_info,identity)==48&&offsetof(na_task_work,input)==168&&offsetof(na_task_completion,output)==160);
    Fixture f; const auto runtime=f.runtime.handle(); auto r=f.request(); r.input_size=1024;
    for(unsigned i=0;i<1024;++i) r.input[i]=static_cast<std::uint8_t>(i);
    const auto task=f.scheduler.submit(f.agents[0],r); r.input[0]=255;
    require((task>>56)==7&&f.scheduler.get(task).state==NA_TASK_QUEUED,"typed task identity and queued state");
    auto work=f.claim(); require((work.lease>>56)==8&&work.lease!=task&&work.info.task==task,"work lease differs from task identity");
    require(work.input_size==1024&&work.input[0]==0&&work.input[511]==255,"public input is copied and bounded");
    require(work.info.host==f.host&&work.info.identity.host_id==1&&work.info.identity.instance_id==2&&work.info.identity.agent_id==f.agents[0]&&work.info.entity_id==101,"public work stamped with authoritative identity");
    require(f.scheduler.check_work(work.lease)==NA_OK&&f.scheduler.check_work(task)==NA_INVALID_HANDLE,"only live work lease can be checked");
    require(na_runtime_destroy(runtime)==NA_BUSY&&na_schedule_release(runtime,task)==NA_BUSY,"leased work prevents runtime destruction and slot release");
    na_task_result malformed{}; malformed.struct_size=sizeof(malformed); malformed.output_size=1025;
    require(na_schedule_complete(runtime,work.lease,&malformed)==NA_INVALID_ARGUMENT&&f.scheduler.check_work(work.lease)==NA_OK,"bad result rejected without losing worker lease");
    f.complete(work); require(f.scheduler.get(task).state==NA_TASK_READY,"complete acknowledges result ready for owner");
    na_task_result repeat{}; repeat.struct_size=sizeof(repeat);
    require(na_schedule_complete(runtime,work.lease,&repeat)==NA_INVALID_HANDLE,"duplicate worker completion is rejected");
    std::atomic<na_status> wrong{0}; std::thread other([&] { na_task_completion c{}; wrong=f.scheduler.take(f.host,c); }); other.join();
    require(wrong.load()==NA_WRONG_THREAD,"worker cannot retrieve owner engine submission");
    na_task_completion completion{}; require(f.scheduler.take(f.host,completion)==NA_OK&&completion.info.task==task&&completion.output[511]==255,"owner gets exact copied result");
    require(f.scheduler.get(task).state==NA_TASK_DELIVERED,"handoff is recorded independently of game action success");
    f.scheduler.cancel(task); require(f.scheduler.get(task).state==NA_TASK_DELIVERED,"late cancellation cannot overwrite delivered terminal");
    f.scheduler.release(task); na_task_info info{}; info.struct_size=sizeof(info);
    require(na_schedule_get(runtime,task,&info)==NA_INVALID_HANDLE&&info.task==0,"released task invalid and output cleared");
    Runtime separate(64); require(na_schedule_check(separate.handle(),work.lease)==NA_INVALID_HANDLE,"runtime cannot consume other runtime work lease");
    f.scheduler.close(f.host); f.scheduler.open(f.host,scheduler_defaults());
    const auto next=f.scheduler.submit(f.agents[0],f.request()); require(next!=task,"reopen never reuses former task handle");
    f.scheduler.cancel(next); f.scheduler.release(next); f.scheduler.close(f.host);
}
void invalid_and_capacity() {
    Fixture f; const auto runtime=f.runtime.handle(); auto c=scheduler_defaults(); c.reserved0=1;
    require(na_scheduler_open(runtime,f.host,&c)==NA_INVALID_ARGUMENT,"reserved config is rejected");
    c=scheduler_defaults(); c.cpu_workers=3; require(na_scheduler_open(runtime,f.host,&c)==NA_CONFLICT,"shared endpoint configuration cannot change in place");
    f.scheduler.close(f.host); c=scheduler_defaults(); c.cpu_workers=0;
    require(na_scheduler_open(runtime,f.host,&c)==NA_INVALID_ARGUMENT,"invalid worker budget maps to argument error");
    c=scheduler_defaults(); c.cpu_slots=2; c.inference_slots=1; c.per_agent_limit=3; c.host_ready_limit=2; f.scheduler.open(f.host,c);
    auto r=f.request(); std::uint64_t rejected=55; r.input_size=1025;
    require(na_schedule_submit(runtime,f.agents[0],&r,&rejected)==NA_INVALID_ARGUMENT&&!rejected,"oversized request rejected with cleared task");
    r=f.request(); r.observation_sequence=0; require(na_schedule_submit(runtime,f.agents[0],&r,&rejected)==NA_STALE_OBSERVATION,"caller cannot submit stale observation");
    r=f.request(); r.deadline_monotonic_ns=now(); require(na_schedule_submit(runtime,f.agents[0],&r,&rejected)==NA_DEADLINE_EXCEEDED,"expired admission refused");
    f.event(NA_HOST_PAUSE);
    const auto one=f.scheduler.submit(f.agents[0],f.request()),two=f.scheduler.submit(f.agents[1],f.request(1));
    r=f.request(2); require(na_schedule_submit(runtime,f.agents[2],&r,&rejected)==NA_BACKPRESSURE,"public CPU queue full explicitly backpressures");
    const auto inf=f.scheduler.submit(f.agents[2],f.request(2,1)); na_task_work w{};
    require(f.scheduler.claim(0,w)==NA_BUSY&&f.scheduler.claim(1,w)==NA_BUSY,"pause prevents either lane starting");
    for(auto task:{one,two,inf}) { f.scheduler.cancel(task); require(f.scheduler.get(task).state==NA_TASK_CANCELLED,"queued cancelled state"); f.scheduler.release(task); }
    f.event(NA_HOST_RESUME); f.scheduler.close(f.host);
    c=scheduler_defaults(); c.per_agent_limit=1; f.scheduler.open(f.host,c);
    const auto limited=f.scheduler.submit(f.agents[0],f.request()); r=f.request(0,1);
    require(na_schedule_submit(runtime,f.agents[0],&r,&rejected)==NA_BACKPRESSURE,"per Agent quota covers both lanes");
    f.scheduler.cancel(limited); f.scheduler.release(limited); f.scheduler.close(f.host);
    c=scheduler_defaults(); c.host_ready_limit=1; f.scheduler.open(f.host,c);
    const auto a=f.scheduler.submit(f.agents[0],f.request()),b=f.scheduler.submit(f.agents[1],f.request(1));
    auto wa=f.claim(),wb=f.claim(); na_task_work blocked{};
    require(f.scheduler.claim(0,blocked)==NA_BUSY,"CPU running quota strictly bounded");
    f.complete(wa); f.complete(wb);
    require(f.scheduler.get(a).state==NA_TASK_READY&&f.scheduler.get(b).result_status==NA_BACKPRESSURE,"owner queue full preserves explicit per-task failure");
    f.scheduler.release(a); f.scheduler.release(b); f.scheduler.close(f.host);
}
void freshness_and_close() {
    Fixture f; const auto runtime=f.runtime.handle();
    const auto old=f.scheduler.submit(f.agents[0],f.request()); const auto wo=f.claim();
    f.life.observe(f.agents[0],lifecycle_observation(runtime,f.agents[0],2));
    require(f.scheduler.check_work(wo.lease)==NA_STALE_OBSERVATION,"observation publication cancels running obsolete work");
    const auto fresh=f.scheduler.submit(f.agents[0],f.request(0,1)); const auto wn=f.claim(1); f.complete(wn);
    na_task_completion result{}; require(f.scheduler.take(f.host,result)==NA_OK&&result.info.task==fresh,"new observation result can overtake slow old work");
    f.complete(wo); require(f.scheduler.get(old).state==NA_TASK_STALE,"late old worker acknowledgement cannot replace new plan"); f.scheduler.release(old); f.scheduler.release(fresh);
    const auto previous=f.scheduler.submit(f.agents[0],f.request()); const auto wp=f.claim();
    const auto latest=f.scheduler.submit(f.agents[0],f.request(0,1)); const auto wl=f.claim(1); f.complete(wl); f.scheduler.take(f.host,result);
    require(f.scheduler.check_work(wp.lease)==NA_STALE_OBSERVATION,"new revision on same observation stops older plan");
    f.complete(wp); require(f.scheduler.get(previous).state==NA_TASK_STALE,"same observation revision ordering is preserved"); f.scheduler.release(previous); f.scheduler.release(latest);
    const auto paused=f.scheduler.submit(f.agents[1],f.request(1)); auto w=f.claim(); f.complete(w); f.event(NA_HOST_PAUSE);
    require(f.scheduler.take(f.host,result)==NA_PAUSED,"paused host cannot receive ready result"); f.event(NA_HOST_RESUME); check(f.scheduler.take(f.host,result)); f.scheduler.release(paused);
    const auto active=f.scheduler.submit(f.agents[0],f.request()); w=f.claim();
    require(na_scheduler_close(runtime,f.host)==NA_BUSY&&f.scheduler.check_work(w.lease)==NA_OPERATION_CANCELLED,"close requests cancellation without claiming backend stopped");
    require(na_runtime_destroy(runtime)==NA_BUSY,"destroy cannot bypass unfinished close work");
    auto r=f.request(); na_handle rejected=0; require(na_schedule_submit(runtime,f.agents[0],&r,&rejected)==NA_OPERATION_CANCELLED,"closing host refuses fresh work");
    f.complete(w); require(f.scheduler.get(active).state==NA_TASK_CANCELLED,"late success after close becomes cancellation");
    f.scheduler.close(f.host); f.scheduler.open(f.host,scheduler_defaults());
    auto queued=f.request(1); queued.deadline_monotonic_ns=now()+10000000; f.event(NA_HOST_PAUSE); const auto expired=f.scheduler.submit(f.agents[1],queued);
    until([&] { return f.scheduler.get(expired).state==NA_TASK_EXPIRED; }); f.scheduler.release(expired); f.event(NA_HOST_RESUME);
    auto short_work=f.request(1); short_work.budget_ns=1000000; const auto budget=f.scheduler.submit(f.agents[1],short_work); w=f.claim();
    until([&] { return f.scheduler.check_work(w.lease)==NA_DEADLINE_EXCEEDED; });
    require(f.scheduler.get(budget).state==NA_TASK_RUNNING&&na_schedule_release(runtime,budget)==NA_BUSY,"deadline requests stop while lease remains outstanding");
    f.complete(w); require(f.scheduler.get(budget).state==NA_TASK_EXPIRED,"expired running work ends only after completion acknowledgement"); f.scheduler.release(budget); f.scheduler.close(f.host);
}
void lifetime() {
    for(unsigned kind=0;kind<5;++kind) {
        Fixture f; const auto task=f.scheduler.submit(f.agents[0],f.request()); const auto work=f.claim();
        if(kind==0) f.life.unbind(f.agents[0]);
        if(kind==1) f.life.close_session(f.session);
        if(kind==2) f.event(NA_HOST_WORLD_CHANGED,4);
        if(kind==3) f.event(NA_HOST_DISCONNECTED);
        if(kind==4) { auto e=lifecycle_event(NA_HOST_ENTITY_DESTROYED,1,3); e.entity_id=101; e.entity_generation=1; f.life.event(f.host,e); }
        require(f.scheduler.check_work(work.lease)==NA_INVALID_HANDLE,"lifecycle invalidation reaches active worker token");
        f.complete(work); require(f.scheduler.get(task).state==NA_TASK_INVALIDATED,"retired lifetime cannot publish result");
        na_task_completion out{}; require(f.scheduler.take(f.host,out)==NA_BUSY,"invalidated task not handed to host"); f.scheduler.release(task);
        f.scheduler.close(f.host);
    }
    Fixture f; const auto task=f.scheduler.submit(f.agents[0],f.request()); const auto work=f.claim(); f.life.detach(f.host);
    f.complete(work); require(f.scheduler.get(task).state==NA_TASK_INVALIDATED,"host detach invalidates remaining work"); f.scheduler.close(f.host);
}
void native_pool_and_hosts() {
    Fixture f; const auto owner=std::this_thread::get_id(); std::atomic<unsigned> entered{0}; std::atomic<bool> gate{false},wrong_thread{true};
    WorkerPool pool(f.runtime,scheduler_defaults(),[&](const na_task_work& work,const WorkStopToken& token,na_task_result& result) {
        if(std::this_thread::get_id()==owner) wrong_thread=false;
        const auto e=lifecycle_event(NA_HOST_FRAME,1,3);
        if(na_host_event(f.runtime.handle(),f.host,&e)!=NA_WRONG_THREAD) wrong_thread=false;
        if(work.input[1]==1) { ++entered; while(!gate.load()&&!token.stop_requested()) std::this_thread::yield(); }
        result.output_size=work.input_size; std::copy_n(work.input,work.input_size,result.output);
    });
    auto slow=f.request(); slow.input[1]=1; const auto blocked=f.scheduler.submit(f.agents[0],slow); until([&] { return entered.load()==1; });
    const auto fast=f.scheduler.submit(f.agents[1],f.request(1)); until([&] { return f.scheduler.get(fast).state==NA_TASK_READY; });
    require(f.scheduler.get(blocked).state==NA_TASK_RUNNING,"native pool slow Agent leaves other Agent responsive");
    na_task_completion out{}; check(f.scheduler.take(f.host,out)); require(out.info.task==fast&&wrong_thread.load(),"native pool uses copied work and cannot operate engine owner API"); f.scheduler.release(fast);
    auto second=std::async(std::launch::async,[&] {
        Lifecycle life(f.runtime); Scheduler scheduler(f.runtime); auto hc=lifecycle_config(11,12,13); auto host=life.attach(hc);
        const auto session=life.session(host,{sizeof(na_session_config),NA_GAMER_DIRECTION,NA_PLAYER,0,1}); const auto agent=life.bind(session,{sizeof(na_agent_binding),NA_PLAYER,101,1});
        life.observe(agent,lifecycle_observation(f.runtime.handle(),agent,1)); scheduler.open(host,scheduler_defaults());
        auto request=f.request(1); request.observation_sequence=1;
        const auto task=scheduler.submit(agent,request); until([&] { return scheduler.get(task).state==NA_TASK_READY; });
        na_task_completion result{}; const bool good=scheduler.take(host,result)==NA_OK&&result.info.host==host&&result.info.identity.host_id==11;
        scheduler.release(task); scheduler.close(host); life.close_session(session); life.detach(host); return good;
    });
    require(second.get(),"second host owner receives own plans while first host policy is slow");
    gate=true; until([&] { return f.scheduler.get(blocked).state==NA_TASK_READY; }); f.scheduler.take(f.host,out); f.scheduler.release(blocked);
    std::vector<na_handle> tasks;
    for(unsigned i=0;i<16;++i) tasks.push_back(f.scheduler.submit(f.agents[i],f.request(i,i%3==0?1:0)));
    until([&] { for(auto task:tasks) if(f.scheduler.get(task).state!=NA_TASK_READY) return false; return true; });
    unsigned received=0; while(f.scheduler.take(f.host,out)==NA_OK) { require(out.output_size==16&&out.output[0]==42,"sixteen Agent native pool results copied intact"); ++received; }
    require(received==16&&f.scheduler.stats(f.host).running_peak<=3,"sixteen Agents share bounded native CPU and inference workers");
    for(auto task:tasks) f.scheduler.release(task);
    pool.stop(); pool.join(); f.scheduler.close(f.host);
}
void notification_wait() {
    Fixture f; std::atomic<unsigned> entered{0}; std::vector<std::future<bool>> workers;
    for(unsigned i=0;i<8;++i) workers.push_back(std::async(std::launch::async,[&] {
        ++entered; na_task_work work{}; work.struct_size=sizeof(work);
        const auto end=now()+1000000000ULL; na_status code=NA_BUSY;
        while(code==NA_BUSY&&now()<end) code=na_schedule_claim(f.runtime.handle(),NA_SCHEDULE_WAIT,&work);
        if(code!=NA_OK) return false;
        f.complete(work); return true;
    }));
    until([&] { return entered.load()==8; }); std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(na_runtime_destroy(f.runtime.handle())==NA_BUSY,"inflight notification wait pins runtime lifetime");
    Runtime independent(8); require(independent.info().capacity==8,"notification wait does not hold global registry lock");
    std::vector<na_handle> tasks;
    for(unsigned i=0;i<8;++i) tasks.push_back(f.scheduler.submit(f.agents[i],f.request(i)));
    for(auto& worker:workers) require(worker.get(),"submit notification wakes external work claim");
    na_task_completion c{}; unsigned count=0; while(f.scheduler.take(f.host,c)==NA_OK) ++count;
    require(count==8,"all notification workers complete distinct tasks"); for(auto task:tasks) f.scheduler.release(task);
    na_task_work empty{}; empty.struct_size=sizeof(empty);
    require(na_schedule_claim(f.runtime.handle(),NA_SCHEDULE_WAIT,&empty)==NA_BUSY,"idle notification claim has bounded timeout");
    std::promise<void> waiting; auto waiter=std::async(std::launch::async,[&] {
        na_task_work work{}; work.struct_size=sizeof(work); waiting.set_value(); na_status code=NA_BUSY;
        const auto end=now()+1000000000ULL;
        while(code==NA_BUSY&&now()<end) code=na_schedule_claim(f.runtime.handle(),NA_SCHEDULE_WAIT,&work);
        return code;
    });
    waiting.get_future().wait(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
    f.event(NA_HOST_WORLD_CHANGED,4);
    const auto closed=na_scheduler_close(f.runtime.handle(),f.host);
    require(closed==NA_BUSY||closed==NA_OK,"last host close either retires before admission or respects waiting pin");
    const auto stopped=waiter.get();
    require((closed==NA_BUSY&&stopped==NA_OPERATION_CANCELLED)||(closed==NA_OK&&stopped==NA_INVALID_HANDLE),"closing last host wakes or rejects notification waiter safely");
    if(closed==NA_BUSY) f.scheduler.close(f.host);
}
}
void lane_notification_wait() {
    Fixture f; std::atomic<unsigned> entered{0};
    auto run=[&](unsigned lane) {
        ++entered; na_task_work work{}; work.struct_size=sizeof(work); na_status code=NA_BUSY;
        const auto end=now()+1000000000ULL;
        while(code==NA_BUSY&&now()<end) code=na_schedule_claim(f.runtime.handle(),NA_SCHEDULE_WAIT|lane,&work);
        if(code!=NA_OK||work.info.lane!=lane) return false;
        f.complete(work); return true;
    };
    auto cpu=std::async(std::launch::async,[&] { return run(0); });
    auto inference=std::async(std::launch::async,[&] { return run(1); });
    until([&] { return entered.load()==2; });
    const auto one=f.scheduler.submit(f.agents[1],f.request(1,1));
    require(inference.get(),"inference notification reaches its own waiting lane");
    require(cpu.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready,"inference submission does not consume CPU waiting work");
    const auto two=f.scheduler.submit(f.agents[0],f.request());
    require(cpu.get(),"CPU notification reaches its own waiting lane");
    na_task_completion c{}; unsigned results=0; while(f.scheduler.take(f.host,c)==NA_OK) ++results;
    require(results==2,"both lane notifications preserve distinct owner results"); f.scheduler.release(one); f.scheduler.release(two);
    entered=0;
    auto wait_stop=[&](unsigned lane) {
        ++entered; na_task_work work{}; work.struct_size=sizeof(work); na_status code=NA_BUSY;
        const auto end=now()+1000000000ULL;
        while(code==NA_BUSY&&now()<end) code=na_schedule_claim(f.runtime.handle(),NA_SCHEDULE_WAIT|lane,&work);
        return code;
    };
    auto stop_cpu=std::async(std::launch::async,[&] { return wait_stop(0); });
    auto stop_inference=std::async(std::launch::async,[&] { return wait_stop(1); });
    until([&] { return entered.load()==2; }); std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto closed=na_scheduler_close(f.runtime.handle(),f.host);
    require(closed==NA_OK||closed==NA_BUSY,"two lane close respects active waiting pins");
    const na_status expected=closed==NA_BUSY?NA_OPERATION_CANCELLED:NA_INVALID_HANDLE;
    require(stop_cpu.get()==expected&&stop_inference.get()==expected,"last host close stops waiters in both lanes");
    if(closed==NA_BUSY) f.scheduler.close(f.host);
}
void batch_api() {
    static_assert(sizeof(na_schedule_batch_request)==8592&&sizeof(na_schedule_batch_item)==1200&&sizeof(na_schedule_batch_result)==9616);
    Fixture f; na_schedule_batch_request q{}; q.struct_size=sizeof(q); q.operation=NA_SCHEDULE_BATCH_SUBMIT; q.count=3;
    q.targets[0]=f.agents[0]; q.targets[1]=f.agents[1]; q.targets[2]=0; q.requests[0]=f.request(); q.requests[1]=f.request(1); q.requests[2]=f.request();
    na_schedule_batch_result result{}; require(f.scheduler.batch(q,result)==NA_OK&&result.completed==3&&result.items[0].status==NA_OK&&result.items[1].status==NA_OK&&result.items[2].status==NA_INVALID_HANDLE,"batch per-item admission failure preserves successful copied tasks");
    const auto first=result.items[0].task,second=result.items[1].task; auto a=f.claim(),b=f.claim(); f.complete(a); f.complete(b);
    q={}; q.struct_size=sizeof(q); q.operation=NA_SCHEDULE_BATCH_TAKE; q.count=3; for(unsigned i=0;i<3;++i) q.targets[i]=f.host;
    require(f.scheduler.batch(q,result)==NA_OK&&result.items[0].status==NA_OK&&result.items[1].status==NA_OK&&result.items[2].status==NA_BUSY,"batch owner takes each result exactly once and marks empty items");
    require(result.items[0].completion.output_size==16&&result.items[0].completion.output[0]==42&&result.items[0].task!=result.items[1].task,"batch completion typed payload and identity preserved");
    q={}; q.struct_size=sizeof(q); q.operation=NA_SCHEDULE_BATCH_RELEASE; q.count=3; q.targets[0]=first; q.targets[1]=second; q.targets[2]=first;
    require(f.scheduler.batch(q,result)==NA_OK&&result.items[0].status==NA_OK&&result.items[1].status==NA_OK&&result.items[2].status==NA_INVALID_HANDLE,"batch release reports duplicate item failure without duplicate effect");
    q.operation=NA_SCHEDULE_BATCH_SUBMIT; q.count=1; q.targets[0]=f.agents[0]; q.requests[0]=f.request(); q.requests[0].observation_sequence=0;
    require(f.scheduler.batch(q,result)==NA_OK&&result.items[0].status==NA_STALE_OBSERVATION&&!result.items[0].task,"batch stale observation cannot enqueue");
    q.requests[0]=f.request(); q.requests[0].deadline_monotonic_ns=1;
    require(f.scheduler.batch(q,result)==NA_OK&&result.items[0].status==NA_DEADLINE_EXCEEDED,"batch expired input rejected");
    q.operation=NA_SCHEDULE_BATCH_TAKE; q.targets[0]=f.host; na_status wrong=0; std::thread worker([&]{ na_schedule_batch_result output{}; output.struct_size=sizeof(output); wrong=na_schedule_batch(f.runtime.handle(),&q,&output); if(!wrong) wrong=output.items[0].status; }); worker.join();
    require(wrong==NA_WRONG_THREAD,"batch worker cannot take owner engine results");
    q.count=9; require(f.scheduler.batch(q,result)==NA_INVALID_ARGUMENT&&!result.completed,"oversized scheduling batch rejected before work");
    // Sleeping workers must be awakened after the coalesced batch notification.
    WorkerPool pool(f.runtime,scheduler_defaults(),[](const na_task_work&,const WorkStopToken&,na_task_result& out){ out.output_size=1; out.output[0]=77; });
    q={}; q.struct_size=sizeof(q); q.operation=NA_SCHEDULE_BATCH_SUBMIT; q.count=8;
    for(unsigned i=0;i<8;++i) { q.targets[i]=f.agents[i]; q.requests[i]=f.request(i); }
    require(f.scheduler.batch(q,result)==NA_OK,"notification batch accepted"); std::array<na_handle,8> tasks{};
    for(unsigned i=0;i<8;++i) { require(result.items[i].status==NA_OK,"all notification batch items queued"); tasks[i]=result.items[i].task; }
    until([&]{ for(auto task:tasks) if(f.scheduler.get(task).state!=NA_TASK_READY) return false; return true; });
    q.operation=NA_SCHEDULE_BATCH_TAKE; for(unsigned i=0;i<8;++i) q.targets[i]=f.host;
    check(f.scheduler.batch(q,result)); for(unsigned i=0;i<8;++i) require(result.items[i].status==NA_OK&&result.items[i].completion.output[0]==77,"coalesced notification loses no work");
    q.operation=NA_SCHEDULE_BATCH_RELEASE; for(unsigned i=0;i<8;++i) q.targets[i]=tasks[i]; check(f.scheduler.batch(q,result));
    require(f.scheduler.stats(f.host).outstanding==0,"batch tasks completely reaped"); pool.stop(); pool.join();
}
int main() {
    try { layout_and_protocol(); invalid_and_capacity(); freshness_and_close(); lifetime(); native_pool_and_hosts(); notification_wait(); lane_notification_wait(); batch_api(); std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<"}\n"; return 0; }
    catch(const std::exception& e) { std::cout<<"{\"status\":\"failed\",\"checks\":"<<checks<<",\"after\":\""<<last_check<<"\",\"error\":\""<<e.what()<<"\"}\n"; return 1; }
}
