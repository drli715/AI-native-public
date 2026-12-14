#include "scheduler.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace native_agent::scheduling;
namespace {
unsigned checks=0;
std::vector<std::string> passed;
void require(bool value,const char* label) {
    ++checks; if(!value) throw std::runtime_error(label); passed.emplace_back(label);
}
template<class F> void until(F predicate,const char* label,std::uint64_t timeout=2000000000ULL) {
    const auto end=now_ns()+timeout;
    while(!predicate()) {
        if(now_ns()>=end) throw std::runtime_error(label);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
bool terminal(State state) { return state!=State::free&&state!=State::queued&&state!=State::running&&state!=State::ready; }
Context context(std::uint64_t agent=1,std::uint64_t host=1) { return {host,host*100,agent,3,1,1}; }
Request request(std::uint64_t agent=1,std::uint8_t op=0,std::uint8_t key=0,Lane lane=Lane::cpu,std::uint32_t priority=1) {
    Request r; r.agent=agent; r.observation=1; r.deadline_ns=now_ns()+5000000000ULL; r.budget_ns=500000000;
    r.lane=lane; r.priority=priority; r.input.size=16; r.input.bytes[0]=op; r.input.bytes[1]=key; return r;
}
std::uint64_t hash(const Buffer& input) {
    std::uint64_t value=1469598103934665603ULL;
    for(unsigned round=0;round<16;++round) for(std::uint32_t i=0;i<input.size;++i) { value^=input.bytes[i]; value*=1099511628211ULL; }
    return value;
}
struct Backend : Executor {
    std::array<std::atomic<bool>,256> gates{};
    std::array<std::atomic<unsigned>,256> entered{};
    std::atomic<Scheduler*> scheduler{nullptr};
    std::atomic<bool> replenish{false};
    std::atomic<unsigned> replenished{0};
    std::mutex mutex;
    std::vector<Work> starts;
    std::vector<std::thread::id> threads;
    std::vector<std::uint64_t> spawned;
    std::uint32_t running[65][2]{},per_agent_peak=0;
    Code execute(const Work& work,const StopToken& token,Buffer& output) override {
        const auto key=work.request.input.bytes[1],op=work.request.input.bytes[0];
        {
            std::lock_guard<std::mutex> lock(mutex); starts.push_back(work); threads.push_back(std::this_thread::get_id());
            if(work.context.agent<=64) per_agent_peak=std::max(per_agent_peak,++running[work.context.agent][static_cast<unsigned>(work.request.lane)]);
        }
        ++entered[key];
        // Reentrant metadata read proves backend execution is outside the kernel lock.
        if(auto* s=scheduler.load()) (void)s->stats();
        struct Exit {
            Backend& backend; const Work& work;
            ~Exit() { std::lock_guard<std::mutex> lock(backend.mutex); if(work.context.agent<=64) --backend.running[work.context.agent][static_cast<unsigned>(work.request.lane)]; }
        } exit{*this,work};
        if(op==6&&replenish.load()) {
            auto r=work.request; r.deadline_ns=now_ns()+5000000000ULL;
            std::uint64_t id=0;
            if(auto* s=scheduler.load(); s&&s->submit(r,id)==Code::ok) {
                { std::lock_guard<std::mutex> lock(mutex); spawned.push_back(id); }
                ++replenished;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if(op==1||op==5) {
            const auto safety_end=now_ns()+2000000000ULL;
            while(!gates[key].load()&&now_ns()<safety_end) {
                if(op==1&&token.stop_requested()) return token.reason();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if(op==2) throw std::runtime_error("injected executor failure");
        if(op==3) { output.size=1025; return Code::ok; }
        output=work.request.input;
        if(op==4) { const auto value=hash(work.request.input); output={}; output.size=8; std::memcpy(output.bytes.data(),&value,8); }
        return Code::ok;
    }
};
std::uint64_t submit(Scheduler& scheduler,const Request& r) {
    std::uint64_t id=0; if(scheduler.submit(r,id)!=Code::ok||!id) throw std::runtime_error("submit fixture"); return id;
}
Snapshot snapshot(Scheduler& scheduler,std::uint64_t id) {
    Snapshot result; if(scheduler.inspect(id,result)!=Code::ok) throw std::runtime_error("inspect fixture"); return result;
}
void ready(Scheduler& scheduler,std::uint64_t id) {
    until([&] { return snapshot(scheduler,id).state==State::ready; },"task did not become ready");
}
void finished(Scheduler& scheduler,std::uint64_t id) {
    until([&] { return terminal(snapshot(scheduler,id).state); },"task did not terminate");
}
void bind(Scheduler& scheduler,std::uint64_t agent=1,std::uint64_t host=1) {
    if(scheduler.bind(context(agent,host))!=Code::ok) throw std::runtime_error("bind fixture");
}
void config_and_copy() {
    Backend backend;
    std::vector<Config> bad(12);
    bad[0].cpu_workers=0; bad[1].cpu_workers=17; bad[2].inference_slots=0; bad[3].inference_workers=0;
    bad[4].cpu_slots=4096; bad[5].agents=0; bad[6].hosts=9; bad[7].per_agent_limit=0;
    bad[8].host_ready_limit=161; bad[9].max_execution_ns=0; bad[10].max_execution_ns=60000000001ULL; bad[11].cpu_slots=1;
    for(const auto& config:bad) {
        bool rejected=false; try { Scheduler scheduler(config,backend); } catch(const std::invalid_argument&) { rejected=true; }
        require(rejected,"invalid configuration rejected before worker creation");
    }
    Scheduler scheduler({},backend); backend.scheduler=&scheduler; bind(scheduler);
    require(scheduler.pause(1,true)==Code::ok,"owner pauses host");
    auto r=request(); r.input.size=1024;
    for(std::size_t i=2;i<1024;++i) r.input.bytes[i]=static_cast<std::uint8_t>(i);
    const Buffer expected=r.input; const auto id=submit(scheduler,r); r.input.bytes.fill(255);
    require(scheduler.release(id)==Code::busy,"queued release is busy");
    require(scheduler.pause(1,false)==Code::ok,"owner resumes host"); ready(scheduler,id);
    Completion completion; require(scheduler.take(1,completion)==Code::ok,"owner receives completed plan");
    require(completion.output.size==1024&&completion.output.bytes==expected.bytes,"input and result buffers are deep copies");
    require(completion.work.context.session==100&&completion.work.context.world==3&&completion.work.context.entity_generation==1,"full lifecycle context copied into work");
    require(completion.snapshot.started_ns>=completion.snapshot.submitted_ns&&completion.snapshot.finished_ns>=completion.snapshot.started_ns,"monotonic queue and execution timestamps");
    require(backend.threads.size()==1&&backend.threads[0]!=std::this_thread::get_id(),"executor runs on real background worker");
    require(scheduler.release(id)==Code::ok,"explicit release reclaims terminal slot"); Snapshot old;
    require(scheduler.inspect(id,old)==Code::invalid_handle,"released handle cannot address reused slot");
    std::uint64_t rejected=99; r=request(); r.input.size=1025;
    require(scheduler.submit(r,rejected)==Code::invalid_argument&&rejected==0,"oversized input rejected and handle cleared");
    r=request(); r.priority=3; require(scheduler.submit(r,rejected)==Code::invalid_argument,"priority bounds checked");
    r=request(); r.lane=static_cast<Lane>(2); require(scheduler.submit(r,rejected)==Code::invalid_argument,"lane bounds checked");
    r=request(); r.budget_ns=500000001; require(scheduler.submit(r,rejected)==Code::invalid_argument,"execution budget bounds checked");
    r=request(); r.deadline_ns=now_ns(); require(scheduler.submit(r,rejected)==Code::deadline,"already expired submission rejected");
    r=request(); r.observation=0; require(scheduler.submit(r,rejected)==Code::stale,"obsolete observation rejected at admission");
    r=request(999); require(scheduler.submit(r,rejected)==Code::invalid_handle,"unbound Agent cannot submit");
    require(scheduler.stats().reserved_bytes<32u*1024*1024,"bounded default kernel allocation below 32 MiB");
}
void capacity() {
    Backend backend; Config config; config.cpu_workers=1; config.cpu_slots=2; config.inference_slots=1; config.per_agent_limit=3; config.host_ready_limit=2;
    Scheduler scheduler(config,backend); for(unsigned i=1;i<=3;++i) bind(scheduler,i);
    scheduler.pause(1,true); const auto first=submit(scheduler,request(1)),second=submit(scheduler,request(2));
    std::uint64_t rejected=0; require(scheduler.submit(request(3),rejected)==Code::backpressure&&!rejected,"CPU capacity produces explicit backpressure");
    const auto infer=submit(scheduler,request(3,0,0,Lane::inference));
    require(scheduler.stats().outstanding==3&&scheduler.stats().queued==3,"separate inference capacity remains available");
    scheduler.cancel(first); scheduler.cancel(second); scheduler.cancel(infer);
    require(scheduler.release(first)==Code::ok&&scheduler.release(second)==Code::ok&&scheduler.release(infer)==Code::ok,"cancelled queued tasks release bounded storage");
    require(backend.starts.empty(),"paused and cancelled work never executes");

    Backend other; config={}; config.per_agent_limit=1; Scheduler quota(config,other); bind(quota); quota.pause(1,true);
    const auto one=submit(quota,request());
    require(quota.submit(request(1,0,0,Lane::inference),rejected)==Code::backpressure,"per Agent outstanding budget spans both lanes");
    quota.cancel(one); require(quota.release(one)==Code::ok,"Agent quota reclaimed after explicit release");

    Backend full; config={}; config.host_ready_limit=1; Scheduler results(config,full); bind(results,1); bind(results,2);
    const auto a=submit(results,request(1)),b=submit(results,request(2));
    until([&] { const auto sa=snapshot(results,a).state,sb=snapshot(results,b).state; return sa!=State::running&&sa!=State::queued&&sb!=State::running&&sb!=State::queued; },"ready capacity");
    const auto sa=snapshot(results,a),sb=snapshot(results,b);
    require((sa.state==State::ready&&sb.code==Code::backpressure)||(sb.state==State::ready&&sa.code==Code::backpressure),"full host queue reports failure without silently dropping task");
    require(results.stats().ready_peak==1&&results.stats().outstanding==2,"terminal outcomes continue occupying bounded slots");
    Completion c; require(results.take(1,c)==Code::ok,"retained success survives another result rejection");
    require(results.release(a)==Code::ok&&results.release(b)==Code::ok,"all outcomes explicitly reaped");
}
void isolation() {
    Backend backend; Scheduler scheduler({},backend); backend.scheduler=&scheduler;
    for(unsigned i=1;i<=4;++i) bind(scheduler,i);
    const auto slow=submit(scheduler,request(1,1,10)); until([&] { return backend.entered[10].load()==1; },"slow worker admission");
    const auto same=submit(scheduler,request(1,1,11));
    const auto fast=submit(scheduler,request(2)); ready(scheduler,fast);
    require(snapshot(scheduler,slow).state==State::running&&snapshot(scheduler,same).state==State::queued,"one slow Agent cannot consume both CPU workers");
    Completion c; require(scheduler.take(1,c)==Code::ok&&c.work.ticket==fast,"other Agent plan delivered while slow policy runs");
    scheduler.release(fast); scheduler.cancel(slow); finished(scheduler,slow);
    until([&] { return backend.entered[11].load()==1; },"same Agent next task");
    require(backend.per_agent_peak==1,"per Agent per lane concurrency never exceeds one");
    scheduler.cancel(same); finished(scheduler,same); scheduler.release(slow); scheduler.release(same);
    const auto infer=submit(scheduler,request(3,1,12,Lane::inference));
    until([&] { return backend.entered[12].load()==1; },"inference worker admission");
    const auto cpu=submit(scheduler,request(4)); ready(scheduler,cpu);
    require(snapshot(scheduler,infer).state==State::running,"inference saturation leaves CPU lane responsive");
    scheduler.take(1,c); scheduler.release(cpu); scheduler.cancel(infer); finished(scheduler,infer); scheduler.release(infer);
    const auto fault=submit(scheduler,request(1,2)); finished(scheduler,fault);
    require(snapshot(scheduler,fault).code==Code::execution_failed,"executor exception isolated to one task"); scheduler.release(fault);
    const auto invalid=submit(scheduler,request(1,3)); finished(scheduler,invalid);
    require(snapshot(scheduler,invalid).code==Code::invalid_argument,"oversized backend output rejected"); scheduler.release(invalid);
    const auto after=submit(scheduler,request(1)); ready(scheduler,after); scheduler.take(1,c); scheduler.release(after);
    require(scheduler.stats().running_peak<=3,"worker concurrency respects configured budget after failures");
}
void fairness() {
    Backend backend; Config config; config.cpu_workers=1; config.inference_workers=config.inference_slots=0;
    Scheduler scheduler(config,backend); backend.scheduler=&scheduler;
    for(unsigned i=1;i<=18;++i) bind(scheduler,i);
    const auto gate=submit(scheduler,request(1,1,20,Lane::cpu,2));
    until([&] { return backend.entered[20].load()==1; },"fairness gate");
    std::vector<std::uint64_t> high,all{gate};
    for(unsigned i=2;i<=13;++i) { const auto id=submit(scheduler,request(i,6,0,Lane::cpu,2)); high.push_back(id); all.push_back(id); }
    for(unsigned i=14;i<=17;++i) all.push_back(submit(scheduler,request(i,0,0,Lane::cpu,1)));
    const auto low=submit(scheduler,request(18,0,0,Lane::cpu,0)); all.push_back(low); backend.replenish=true; backend.gates[20]=true;
    ready(scheduler,low); backend.replenish=false;
    until([&] { const auto s=scheduler.stats(); return !s.queued&&!s.running; },"replenished fairness tasks complete");
    { std::lock_guard<std::mutex> lock(backend.mutex); all.insert(all.end(),backend.spawned.begin(),backend.spawned.end()); }
    for(auto id:all) ready(scheduler,id);
    std::vector<std::uint64_t> order,high_order;
    { std::lock_guard<std::mutex> lock(backend.mutex); for(const auto& w:backend.starts) { order.push_back(w.ticket); if(w.request.priority==2&&w.ticket!=gate) high_order.push_back(w.ticket); } }
    const auto position=static_cast<unsigned>(std::find(order.begin(),order.end(),low)-order.begin());
    require(position>=1&&position<=7,"low priority starts within seven dispatches despite persistent high backlog");
    require(high_order.size()>=high.size()&&std::equal(high.begin(),high.end(),high_order.begin())&&std::is_sorted(high_order.begin(),high_order.end()),"equal priority runnable tasks preserve admission FIFO");
    require(backend.replenished.load()>0,"high priority work is replenished while low priority waits");
    std::cout<<"{\"measurement\":\"fairness\",\"low_dispatch_position\":"<<position<<",\"bound\":7,\"high_replenished\":"<<backend.replenished.load()<<"}\n";
    Completion completion; while(scheduler.take(1,completion)==Code::ok) {}
    for(auto id:all) require(scheduler.release(id)==Code::ok,"fairness results explicitly released");
}
void cancellation_deadline() {
    Backend backend; Scheduler scheduler({},backend); bind(scheduler);
    scheduler.pause(1,true); const auto queued=submit(scheduler,request(1,0,30)); scheduler.cancel(queued);
    require(snapshot(scheduler,queued).state==State::cancelled&&!backend.entered[30].load(),"queued cancellation prevents backend execution"); scheduler.release(queued);
    auto r=request(1,0,31); r.deadline_ns=now_ns()+10000000; const auto expired=submit(scheduler,r);
    finished(scheduler,expired);
    require(snapshot(scheduler,expired).code==Code::deadline&&!backend.entered[31].load(),"paused queued task expires without running"); scheduler.release(expired); scheduler.pause(1,false);
    r=request(1,1,32); r.budget_ns=10000000; const auto running=submit(scheduler,r); finished(scheduler,running);
    require(snapshot(scheduler,running).state==State::expired&&backend.entered[32].load()==1,"execution budget cooperatively terminates running backend"); scheduler.release(running);
    const auto noncoop=submit(scheduler,request(1,5,33)); until([&] { return backend.entered[33].load()==1; },"noncooperative backend start");
    scheduler.cancel(noncoop); const auto pending=snapshot(scheduler,noncoop);
    require(pending.state==State::running&&pending.cancel_requested&&scheduler.release(noncoop)==Code::busy,"cancel request does not falsely claim noncooperative callback stopped");
    scheduler.request_stop(); std::uint64_t id=0;
    require(scheduler.stats().stopping&&scheduler.stats().running==1&&scheduler.submit(request(),id)==Code::stopped,"shutdown request returns while backend is still running and rejects admission");
    backend.gates[33]=true; finished(scheduler,noncoop);
    require(snapshot(scheduler,noncoop).state==State::cancelled,"late callback cannot overwrite cancellation terminal"); scheduler.release(noncoop);
}
void freshness() {
    Backend backend; Scheduler scheduler({},backend); bind(scheduler);
    scheduler.pause(1,true); const auto queued=submit(scheduler,request());
    require(scheduler.advance(1,2)==Code::ok&&snapshot(scheduler,queued).state==State::stale,"new observation invalidates queued old work"); scheduler.release(queued); scheduler.pause(1,false);
    auto r=request(); r.observation=2; const auto ready_old=submit(scheduler,r); ready(scheduler,ready_old);
    scheduler.advance(1,3); require(snapshot(scheduler,ready_old).state==State::stale,"new observation invalidates ready old result"); scheduler.release(ready_old);
    r=request(1,5,40); r.observation=3; const auto old=submit(scheduler,r); until([&] { return backend.entered[40].load()==1; },"old plan running");
    scheduler.advance(1,4); r=request(1,0,0,Lane::inference); r.observation=4; const auto newer=submit(scheduler,r); ready(scheduler,newer);
    Completion c; require(scheduler.take(1,c)==Code::ok&&c.work.ticket==newer&&c.work.context.observation==4,"new observation plan delivered before stale slow policy returns");
    backend.gates[40]=true; finished(scheduler,old); require(snapshot(scheduler,old).state==State::stale,"late old observation cannot replace newer plan"); scheduler.release(old); scheduler.release(newer);
    r=request(1,5,41); r.observation=4; const auto older=submit(scheduler,r); until([&] { return backend.entered[41].load()==1; },"same observation running");
    r=request(1,0,0,Lane::inference); r.observation=4; const auto latest=submit(scheduler,r); ready(scheduler,latest); scheduler.take(1,c);
    backend.gates[41]=true; finished(scheduler,older);
    require(snapshot(scheduler,older).state==State::stale&&c.work.ticket==latest,"older revision on same observation cannot overwrite delivered newer revision"); scheduler.release(older); scheduler.release(latest);
    r=request(1,5,42); r.observation=4; const auto retired=submit(scheduler,r); until([&] { return backend.entered[42].load()==1; },"retiring running Agent");
    require(scheduler.retire(1)==Code::ok&&scheduler.bind(context())==Code::busy,"retired Agent id cannot rebind over outstanding work");
    auto replacement=context(2); replacement.world=4; replacement.entity_generation=2;
    require(scheduler.bind(replacement)==Code::ok,"new generation gets independent Agent context");
    backend.gates[42]=true; finished(scheduler,retired);
    require(snapshot(scheduler,retired).state==State::invalidated&&scheduler.take(1,c)==Code::busy,"destroyed identity result never handed to replacement"); scheduler.release(retired);
    const auto paused=submit(scheduler,request(2)); ready(scheduler,paused); scheduler.pause(1,true);
    require(scheduler.take(1,c)==Code::paused,"pause blocks host submission of already ready plan"); scheduler.pause(1,false);
    require(scheduler.take(1,c)==Code::ok,"resume permits valid ready plan"); scheduler.release(paused);
    require(scheduler.detach(1)==Code::ok&&scheduler.take(1,c)==Code::invalid_handle,"detached host cannot retrieve former plans");
    require(scheduler.bind(context(3,2))==Code::ok,"host capacity is reclaimed after detach");
}
void owner_and_races() {
    Backend backend; Scheduler scheduler({},backend); bind(scheduler);
    const auto first=submit(scheduler,request()); ready(scheduler,first);
    std::atomic<bool> thread_checks{false};
    std::thread worker([&] {
        Completion c;
        bool good=scheduler.take(1,c)==Code::wrong_thread&&scheduler.pause(1,true)==Code::wrong_thread&&scheduler.retire(1)==Code::wrong_thread&&scheduler.detach(1)==Code::wrong_thread&&scheduler.bind(context(2))==Code::wrong_thread;
        good=good&&scheduler.bind(context(20,2))==Code::ok;
        const auto second=submit(scheduler,request(20)); ready(scheduler,second);
        good=good&&scheduler.take(2,c)==Code::ok&&c.work.context.host==2&&c.work.context.agent==20;
        scheduler.release(second); good=good&&scheduler.detach(2)==Code::ok; thread_checks=good;
    }); worker.join();
    require(thread_checks.load(),"two actual owners isolated and wrong thread cannot retrieve or mutate host lifecycle");
    Completion c; require(scheduler.take(1,c)==Code::ok&&c.work.ticket==first,"second host leaves first host result intact"); scheduler.release(first);
    for(unsigned i=0;i<100;++i) {
        const auto id=submit(scheduler,request());
        std::thread cancel([&] { scheduler.cancel(id); });
        cancel.join(); auto s=snapshot(scheduler,id);
        if(s.state==State::running||s.state==State::queued) finished(scheduler,id);
        if(snapshot(scheduler,id).state==State::ready) scheduler.take(1,c);
        s=snapshot(scheduler,id); scheduler.cancel(id); const auto again=snapshot(scheduler,id);
        require(terminal(s.state)&&s.state==again.state&&s.code==again.code,"cancel completion race preserves exactly one terminal outcome");
        require(scheduler.release(id)==Code::ok,"race outcome remains releasable");
    }
    require(scheduler.stats().outstanding==0,"all race slots reclaimed");
}
void stress() {
    constexpr unsigned producers=8,iterations=250,total=producers*iterations;
    Backend backend; Scheduler scheduler({},backend); backend.scheduler=&scheduler;
    for(unsigned i=1;i<=producers;++i) bind(scheduler,i);
    std::array<std::atomic<unsigned>,producers> acknowledged{};
    std::atomic<unsigned> failures{0},finished_producers{0},retries{0}; std::atomic<bool> abort{false};
    std::vector<std::thread> threads; const auto start=now_ns();
    for(unsigned p=0;p<producers;++p) threads.emplace_back([&,p] {
        for(unsigned n=0;n<iterations&&!abort.load();++n) {
            auto r=request(p+1,4,static_cast<std::uint8_t>(p),n%5==0?Lane::inference:Lane::cpu,n%3);
            r.input.size=1024; const std::uint64_t serial=std::uint64_t(p)*iterations+n; std::memcpy(r.input.bytes.data()+8,&serial,8);
            std::uint64_t id=0;
            for(;;) {
                const auto code=scheduler.submit(r,id);
                if(code==Code::ok) break;
                if(code!=Code::backpressure||abort.load()) { ++failures; ++finished_producers; return; }
                ++retries; std::this_thread::yield();
            }
            r.input.bytes.fill(255);
            while(acknowledged[p].load()<=n&&!abort.load()) std::this_thread::yield();
        }
        ++finished_producers;
    });
    std::array<bool,total> seen{}; unsigned completed=0;
    while(completed<total&&failures.load()==0&&now_ns()-start<55000000000ULL) {
        Completion c; const auto code=scheduler.take(1,c);
        if(code==Code::busy) { std::this_thread::yield(); continue; }
        if(code!=Code::ok) { ++failures; break; }
        std::uint64_t serial=total,value=0; std::memcpy(&serial,c.work.request.input.bytes.data()+8,8); std::memcpy(&value,c.output.bytes.data(),8);
        if(serial>=total||seen[serial]||c.output.size!=8||value!=hash(c.work.request.input)||c.work.context.agent!=serial/iterations+1||c.work.context.host!=1) { ++failures; break; }
        seen[serial]=true;
        if(scheduler.release(c.work.ticket)!=Code::ok) { ++failures; break; }
        Snapshot stale; if(scheduler.inspect(c.work.ticket,stale)!=Code::invalid_handle) { ++failures; break; }
        ++completed; acknowledged[serial/iterations].fetch_add(1);
    }
    abort=true; for(auto& thread:threads) thread.join();
    require(failures.load()==0&&completed==total&&finished_producers.load()==producers,"eight concurrent producers yield 2000 unique verified owner-thread results");
    const auto stats=scheduler.stats();
    require(stats.admitted==total&&stats.released==total&&stats.outstanding==0,"stress admission result and release counts match exactly");
    require(stats.outstanding_peak<=8&&stats.running_peak<=3&&stats.ready_peak<=32&&backend.per_agent_peak<=1,"stress queues and worker and Agent budgets remain bounded");
    std::cout<<"{\"measurement\":\"stress\",\"producers\":8,\"jobs\":"<<total<<",\"completed\":"<<completed<<",\"elapsed_ms\":"<<double(now_ns()-start)/1000000<<",\"retries\":"<<retries.load()<<",\"outstanding_peak\":"<<stats.outstanding_peak<<",\"running_peak\":"<<stats.running_peak<<",\"ready_peak\":"<<stats.ready_peak<<",\"reserved_bytes\":"<<stats.reserved_bytes<<"}\n";
}
}
int main(int argc,char** argv) {
    try {
        if(argc!=2) throw std::runtime_error("usage: scheduler_test unit|stress");
        const std::string mode=argv[1];
        if(mode=="unit") { config_and_copy(); capacity(); isolation(); fairness(); cancellation_deadline(); freshness(); owner_and_races(); }
        else if(mode=="stress") stress();
        else throw std::runtime_error("unknown test mode");
        std::cout<<"{\"status\":\"passed\",\"mode\":\""<<mode<<"\",\"checks\":"<<checks<<",\"passed_checks\":[";
        for(std::size_t i=0;i<passed.size();++i) { if(i) std::cout<<','; std::cout<<'"'<<passed[i]<<'"'; }
        std::cout<<"]}\n"; return 0;
    } catch(const std::exception& e) { std::cout<<"{\"status\":\"failed\",\"checks\":"<<checks<<",\"error\":\""<<e.what()<<"\"}\n"; return 1; }
}
