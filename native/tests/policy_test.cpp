#include "policy.hpp"
#include "lifecycle_fixture.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
using namespace native_agent_c;
namespace {
unsigned checks=0;
std::vector<std::uint64_t> samples;
void require(bool ok,const char* text) { ++checks; if(!ok) throw std::runtime_error(text); }
#ifdef NA_TEST_POLICIES
na_policy_graph leaf(unsigned kind=NA_POLICY_ACTION,const char* key="counter.change") {
    na_policy_graph g{}; g.struct_size=sizeof(g); g.version=1; g.node_count=1;
    g.nodes[0].kind=kind; g.nodes[0].timeout_ns=30000000000ULL; std::strcpy(g.nodes[0].key,key); return g;
}
struct Fixture {
    Runtime runtime{128}; Lifecycle life{runtime}; Policy p{runtime}; na_handle host=0,session=0,agent=0;
    na_observation observation{};
    Fixture() {
        auto c=lifecycle_config(); c.manifest.max_observation_age_ns=60000000000ULL;
        host=life.attach(c); session=life.session(host,{sizeof(na_session_config),2,1,0,1}); agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});
        observation=lifecycle_observation(runtime.handle(),agent,1); observation.state_count=2;
        std::strcpy(observation.state[0].name,"ready"); observation.state[0].value.kind=NA_BOOL; observation.state[0].value.integer=1;
        std::strcpy(observation.state[1].name,"score"); observation.state[1].value.kind=NA_INT; observation.state[1].value.integer=42;
        life.observe(agent,observation);
    }
    na_policy_state tick(unsigned visits=64) { return p.tick(agent,observation,visits); }
    na_status load(const na_policy_graph& g) { return na_policy_load(runtime.handle(),agent,&g); }
    na_status resolve(std::uint64_t token,unsigned result) { return na_policy_resolve(runtime.handle(),agent,token,result); }
    void event(unsigned type,unsigned seq=1,unsigned world=3) { life.event(host,lifecycle_event(type,seq,world)); }
};
void semantics() {
    Fixture f;
    require(true,"fixture constructed");
    auto g=leaf(); g.node_count=5; g.nodes[0]={}; g.nodes[0].kind=NA_POLICY_SELECTOR; g.nodes[0].child_count=2; g.nodes[0].children[0]=1; g.nodes[0].children[1]=4;
    auto& seq=g.nodes[1]; seq.kind=NA_POLICY_SEQUENCE; seq.child_count=2; seq.children[0]=2; seq.children[1]=3;
    auto& c=g.nodes[2]; c.kind=NA_POLICY_CONDITION; c.expected_kind=NA_BOOL; c.expected=0; std::strcpy(c.key,"ready");
    g.nodes[3]=leaf().nodes[0]; std::strcpy(g.nodes[3].key,"skipped"); g.nodes[4]=leaf().nodes[0]; std::strcpy(g.nodes[4].key,"fallback");
    require(f.load(g)==NA_OK,"initial graph load"); auto s=f.tick(); require(s.node==4&&s.token&&s.state==NA_POLICY_RUNNING,"selector falls back after failed sequence guard");
    const auto token=s.token; for(unsigned i=0;i<100;++i) require(f.tick().token==token,"Running leaf retains unique token");
    require(f.resolve(token,NA_POLICY_SUCCEEDED)==NA_OK,"leaf feedback accepted");
    require(f.resolve(token,NA_POLICY_SUCCEEDED)==NA_CONFLICT,"duplicate feedback rejected");
    s=f.tick(); require(s.state==NA_POLICY_SUCCEEDED&&!s.token,"selector terminal success");
    const auto ticks=s.ticks; s=f.tick(); require(s.state==NA_POLICY_SUCCEEDED&&s.ticks==ticks+1,"terminal stable until restart");
    f.p.restart(f.agent); s=f.tick(); require(s.token!=token,"restart unique request"); f.p.resolve(f.agent,s.token,NA_POLICY_FAILED); require(f.tick().state==NA_POLICY_FAILED,"all selector branches fail");
    c.expected=1; f.p.load(f.agent,g); s=f.tick(); require(s.node==3,"sequence condition true reaches action");
    f.p.resolve(f.agent,s.token,NA_POLICY_SUCCEEDED); s=f.tick(); require(s.state==NA_POLICY_SUCCEEDED,"sequence success short circuits fallback");
    // All comparison operators, missing key and strict condition types.
    g=leaf(); g.nodes[0]={}; g.nodes[0].kind=NA_POLICY_CONDITION; std::strcpy(g.nodes[0].key,"score"); g.nodes[0].expected_kind=NA_INT;
    for(unsigned op=0;op<4;++op) {
        g.nodes[0].comparison=op; g.nodes[0].expected=op==1?43:(op==3?2:42); f.p.load(f.agent,g); require(f.tick().state==NA_POLICY_SUCCEEDED,"integer comparison");
        g.nodes[0].expected=op==1?42:99; f.p.load(f.agent,g); require(f.tick().state==NA_POLICY_FAILED,"integer comparison false");
    }
    std::strcpy(g.nodes[0].key,"absent"); f.p.load(f.agent,g); require(f.tick().state==NA_POLICY_FAILED,"missing condition fails closed");
    std::strcpy(g.nodes[0].key,"ready"); f.p.load(f.agent,g); require(f.tick().state==NA_POLICY_FAILED,"wrong typed condition fails closed");
    // Preserve traversal across bounded one-visit slices.
    g=leaf(); g.node_count=32;
    for(unsigned i=0;i<31;++i) { g.nodes[i]={}; g.nodes[i].kind=NA_POLICY_SEQUENCE; g.nodes[i].child_count=1; g.nodes[i].children[0]=i+1; }
    g.nodes[31]=leaf().nodes[0]; f.p.load(f.agent,g);
    unsigned slices=0;
    do { s=f.tick(1); require(s.visits<=1,"strict visit budget"); require(++slices<100,"deep tree progresses"); } while(!s.token);
    require(s.node==31&&slices==32,"maximum depth is supported");
    f.p.resolve(f.agent,s.token,NA_POLICY_SUCCEEDED);
    do { s=f.tick(1); require(s.visits<=1,"return path budget"); require(++slices<100,"return path progresses"); } while(s.state==NA_POLICY_RUNNING);
    require(s.state==NA_POLICY_SUCCEEDED,"resumed return path success"); f.p.clear(f.agent);
    g=leaf(); g.node_count=3; g.nodes[0]={}; g.nodes[0].kind=NA_POLICY_SEQUENCE; g.nodes[0].child_count=2; g.nodes[0].children[0]=1; g.nodes[0].children[1]=2;
    g.nodes[1]=leaf().nodes[0]; std::strcpy(g.nodes[1].key,"first"); g.nodes[2]=leaf().nodes[0]; std::strcpy(g.nodes[2].key,"second");
    f.p.load(f.agent,g); s=f.tick(); const auto first=s.token; require(s.node==1,"sequence starts first action");
    f.p.resolve(f.agent,s.token,NA_POLICY_SUCCEEDED); s=f.tick(); require(s.node==2&&s.token!=first,"sequence advances without restarting completed action");
    f.p.resolve(f.agent,s.token,NA_POLICY_FAILED); require(f.tick().state==NA_POLICY_FAILED,"sequence propagates later action failure"); f.p.clear(f.agent);
}
void invalid_graphs() {
    Fixture f; auto good=leaf(); f.p.load(f.agent,good); auto revision=f.p.get(f.agent).revision;
    const auto reject=[&](na_policy_graph bad,na_status code=NA_INVALID_ARGUMENT) { require(f.load(bad)==code,"bad graph rejected"); require(f.p.get(f.agent).revision==revision,"bad graph leaves original intact"); };
    auto bad=good; bad.version=2; reject(bad,NA_UNSUPPORTED_VERSION);
    bad=good; bad.struct_size=1; reject(bad); bad=good; bad.node_count=0; reject(bad); bad=good; bad.node_count=33; reject(bad); bad=good; bad.root=1; reject(bad);
    bad=good; bad.nodes[0].kind=0; reject(bad); bad=good; bad.nodes[0].child_count=1; reject(bad);
    bad=good; bad.nodes[0].reserved=1; reject(bad); bad=good; bad.nodes[0].timeout_ns=0; reject(bad);
    bad=good; bad.nodes[0].timeout_ns=60000000001ULL; reject(bad); bad=good; std::memset(bad.nodes[0].key,'x',64); reject(bad);
    bad=good; bad.nodes[0].parameter_count=3; reject(bad); bad=good; bad.nodes[0].expected_kind=NA_INT; reject(bad);
    bad=good; bad.node_count=2; bad.nodes[1]=bad.nodes[0]; reject(bad);
    for(unsigned kind=1;kind<=2;++kind) {
        bad=good; bad.nodes[0]={}; bad.nodes[0].kind=kind; reject(bad);
        bad.nodes[0].child_count=1; bad.nodes[0].children[0]=0; reject(bad);
        bad.nodes[0].children[0]=32; reject(bad);
        bad=good; bad.node_count=2; bad.nodes[1]=bad.nodes[0]; bad.nodes[0]={}; bad.nodes[0].kind=kind; bad.nodes[0].child_count=2; bad.nodes[0].children[0]=bad.nodes[0].children[1]=1; reject(bad);
    }
    for(unsigned kind=1;kind<=6;++kind) {
        auto g=good; auto& n=g.nodes[0]; n.parameter_count=1; std::strcpy(n.parameters[0].name,"value"); n.parameters[0].value.kind=kind; n.parameters[0].value.entity=101;
        require(f.load(g)==NA_OK,"supported typed leaf parameter"); revision=f.p.get(f.agent).revision;
        bad=g; bad.nodes[0].parameters[0].name[0]=0; reject(bad);
        bad=g; bad.nodes[0].parameters[0].value.kind=0; reject(bad);
        bad=g; bad.nodes[0].parameters[0].value.reserved=1; reject(bad);
    }
    bad=good; bad.nodes[0].parameter_count=2; for(auto& p:bad.nodes[0].parameters) { std::strcpy(p.name,"same"); p.value.kind=NA_INT; } reject(bad);
    bad=good; bad.nodes[0]={}; bad.nodes[0].kind=3; std::strcpy(bad.nodes[0].key,"ready"); bad.nodes[0].expected_kind=NA_BOOL; bad.nodes[0].expected=2; reject(bad);
    bad.nodes[0].expected=1; bad.nodes[0].comparison=3; reject(bad);
    f.p.clear(f.agent);
}
void cancellation() {
    Fixture f; const auto g=leaf(NA_POLICY_EXTERNAL,"engine.tree"); f.p.load(f.agent,g); auto s=f.tick(); const auto token=s.token;
    require((token>>56)==12&&(s.revision>>56)==13,"typed globally unique requests and revisions");
    require(f.load(g)==NA_BUSY,"replacement refused while executing"); require(na_policy_restart(f.runtime.handle(),f.agent)==NA_BUSY,"restart refused while executing");
    f.p.interrupt(f.agent); s=f.p.get(f.agent); require(s.cancel_requested&&s.state==NA_POLICY_INTERRUPTED&&s.token==token,"interrupt is an explicit stop request");
    require(na_policy_clear(f.runtime.handle(),f.agent)==NA_BUSY&&na_runtime_destroy(f.runtime.handle())==NA_BUSY,"outstanding execution pins lifetime");
    require(f.resolve(token,NA_POLICY_SUCCEEDED)==NA_OPERATION_CANCELLED,"late success cannot override interruption");
    f.p.resolve(f.agent,token,NA_POLICY_INTERRUPTED); require(!f.p.get(f.agent).token,"confirmed cancellation drains request");
    f.p.load(f.agent,g); auto newer=f.tick(); require(f.resolve(token,NA_POLICY_FAILED)==NA_INVALID_HANDLE,"old token cannot affect replacement");
    f.p.resolve(f.agent,newer.token,NA_POLICY_FAILED); require(f.tick().state==NA_POLICY_FAILED,"external failure is a leaf failure");
    auto short_graph=g; short_graph.nodes[0].timeout_ns=1000000; f.p.load(f.agent,short_graph); s=f.tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(3)); s=f.p.get(f.agent); require(s.cancel_requested&&s.result_status==NA_DEADLINE_EXCEEDED,"timeout requests stop without waiting");
    f.p.resolve(f.agent,s.token,NA_POLICY_INTERRUPTED);
    require(f.p.get(f.agent).result_status==NA_DEADLINE_EXCEEDED,"timeout reason retained after stop acknowledgement");
    f.p.load(f.agent,g); s=f.tick(); f.event(NA_HOST_PAUSE); s=f.p.get(f.agent); require(s.cancel_requested&&s.result_status==NA_PAUSED,"pause cancels external work");
    f.p.resolve(f.agent,s.token,NA_POLICY_INTERRUPTED); f.event(NA_HOST_RESUME,2); f.p.restart(f.agent); s=f.tick();
    na_status wrong=0; std::thread t([&]{ wrong=f.load(g); }); t.join(); require(wrong==NA_WRONG_THREAD,"load respects host affinity");
    std::thread worker([&]{ wrong=f.resolve(s.token,NA_POLICY_SUCCEEDED); }); worker.join(); require(wrong==NA_OK,"worker may report copied results");
    require(f.tick().state==NA_POLICY_SUCCEEDED,"worker completion consumed on owner");
    f.p.restart(f.agent); s=f.tick(); f.event(NA_HOST_WORLD_CHANGED,3,4); s=f.p.get(f.agent);
    require(s.cancel_requested&&s.result_status==NA_INVALID_HANDLE,"world change invalidates old work");
    require(f.resolve(s.token,NA_POLICY_SUCCEEDED)==NA_OPERATION_CANCELLED,"old world success rejected");
    f.p.resolve(f.agent,s.token,NA_POLICY_INTERRUPTED); f.p.clear(f.agent);
    for(auto type:{NA_HOST_ENTITY_DESTROYED,NA_HOST_DISCONNECTED}) {
        Fixture x; x.p.load(x.agent,g); auto request=x.tick(); auto e=lifecycle_event(type,1,3);
        if(type==NA_HOST_ENTITY_DESTROYED) { e.entity_id=101; e.entity_generation=1; }
        x.life.event(x.host,e);
        auto info=x.p.get(x.agent); require(info.cancel_requested&&info.token==request.token,"entity or connection loss requests stop"); x.p.resolve(x.agent,info.token,NA_POLICY_INTERRUPTED); x.p.clear(x.agent);
    }
}
void input_edges() {
    Fixture f; const auto g=leaf(); f.p.load(f.agent,g); na_policy_tick_input in{sizeof(in),64,1000000,f.observation};
    auto call=[&] { na_policy_state s{}; s.struct_size=sizeof(s); return na_policy_tick(f.runtime.handle(),f.agent,&in,&s); };
    in.max_visits=257; require(call()==NA_INVALID_ARGUMENT,"visit hard limit"); in.max_visits=0; require(call()==NA_INVALID_ARGUMENT,"zero visits rejected"); in.max_visits=64;
    in.budget_ns=5000001; require(call()==NA_INVALID_ARGUMENT,"time budget hard limit"); in.budget_ns=0; require(call()==NA_INVALID_ARGUMENT,"zero time budget rejected"); in.budget_ns=1000000;
    ++in.observation.sequence; require(call()==NA_STALE_OBSERVATION,"unpublished snapshot rejected"); in.observation=f.observation;
    ++in.observation.identity.world_generation; require(call()==NA_STALE_WORLD,"wrong world snapshot rejected"); in.observation=f.observation;
    in.observation.permissions=NA_QA; require(call()==NA_PERMISSION_DENIED,"observation permission escalation rejected"); in.observation=f.observation;
    in.observation.sampled_monotonic_ns=1; require(call()==NA_STALE_OBSERVATION,"expired snapshot rejected"); in.observation=f.observation;
    in.observation.state_count=9; require(call()==NA_INVALID_ARGUMENT,"snapshot buffer bound"); in.observation=f.observation;
    na_status code=0; std::thread worker([&]{ code=call(); }); worker.join(); require(code==NA_WRONG_THREAD,"tick enforces owner affinity");
    require(f.resolve(0,2)==NA_INVALID_ARGUMENT&&f.resolve(1,1)==NA_INVALID_ARGUMENT,"feedback shape rejected"); f.p.clear(f.agent);
    require(na_policy_clear(f.runtime.handle(),f.agent)==NA_NOT_FOUND,"clear is explicit");
}
void races() {
    Fixture f; auto g=leaf(NA_POLICY_EXTERNAL,"racing.strategy");
    for(unsigned i=0;i<64;++i) {
        f.p.load(f.agent,g); const auto request=f.tick(); std::atomic<bool> start{false}; na_status feedback=NA_INTERNAL_ERROR;
        std::thread worker([&]{ while(!start.load()) std::this_thread::yield(); feedback=f.resolve(request.token,NA_POLICY_SUCCEEDED); });
        start=true; f.p.interrupt(f.agent); worker.join(); const auto s=f.p.get(f.agent);
        require((feedback==NA_OK||feedback==NA_OPERATION_CANCELLED||feedback==NA_INVALID_HANDLE)&&s.state==NA_POLICY_INTERRUPTED,"completion versus interrupt race is explicit");
        if(s.token) f.p.resolve(f.agent,s.token,NA_POLICY_INTERRUPTED);
        f.p.clear(f.agent);
    }
}
class Slow final:public ExistingPolicy {
public:
    std::atomic<bool> entered{false},release{false};
    void begin(const na_policy_state&) override {}
    unsigned poll() override { entered=true; while(!release.load()) std::this_thread::yield(); return NA_POLICY_SUCCEEDED; }
    bool cancel() override { return release.load(); }
};
class Throwing final:public ExistingPolicy {
public:
    void begin(const na_policy_state&) override { throw std::runtime_error("backend failure"); }
    unsigned poll() override { return NA_POLICY_RUNNING; }
    bool cancel() override { return true; }
};
void isolation() {
    Fixture f; auto g=leaf(NA_POLICY_EXTERNAL,"existing.state.machine"); f.p.load(f.agent,g); auto request=f.tick();
    Slow backend; ExistingPolicyBridge bridge(backend); std::atomic<unsigned> result{0};
    std::thread worker([&]{ result=bridge.pump(request); });
    while(!backend.entered.load()) std::this_thread::yield();
    auto other=f.life.bind(f.session,{sizeof(na_agent_binding),1,102,2}); auto obs=lifecycle_observation(f.runtime.handle(),other,1); f.life.observe(other,obs); f.p.load(other,leaf());
    bool bounded=true; unsigned other_tasks=0;
    for(unsigned i=0;i<10000;++i) {
        const auto begin=std::chrono::steady_clock::now(); const auto s=f.tick();
        samples.push_back(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count()));
        bounded=bounded&&s.token==request.token&&s.visits<=64;
        if(i%100==0) { auto o=f.p.tick(other,obs); f.p.resolve(other,o.token,NA_POLICY_SUCCEEDED); if(f.p.tick(other,obs).state==NA_POLICY_SUCCEEDED) ++other_tasks; f.p.restart(other); }
    }
    backend.release=true; worker.join();
    require(bounded&&other_tasks==100,"blocked backend cannot block interpreter or other agent");
    require(result==NA_POLICY_SUCCEEDED,"existing strategy terminal result bridged"); f.p.resolve(f.agent,request.token,result); require(f.tick().state==NA_POLICY_SUCCEEDED,"blocked worker later completes"); f.p.clear(other);
    auto sorted=samples; std::sort(sorted.begin(),sorted.end());
    const auto p99=sorted[(sorted.size()-1)*99/100]; require(p99<=2000000&&sorted.back()<=100000000,"blocked strategy tick latency threshold");
    f.p.load(f.agent,g); request=f.tick(); Throwing throwing; ExistingPolicyBridge bad(throwing);
    const auto failed=bad.pump(request); require(failed==NA_POLICY_FAILED,"backend exception contained at adapter boundary"); f.p.resolve(f.agent,request.token,failed); require(f.tick().state==NA_POLICY_FAILED,"exception becomes explicit leaf failure");
    f.p.restart(f.agent); request=f.tick(); f.p.interrupt(f.agent); auto stop=f.p.get(f.agent); require(bad.pump(stop)==NA_POLICY_INTERRUPTED,"existing engine stop acknowledgement"); f.p.resolve(f.agent,stop.token,NA_POLICY_INTERRUPTED); f.p.clear(f.agent);
    std::cout<<"{\"blocked_tick_samples\":"<<samples.size()<<",\"p99_ns\":"<<p99<<",\"max_ns\":"<<sorted.back()<<",\"other_tasks\":"<<other_tasks<<"}\n";
}
#endif
}
int main(int argc,char** argv) {
    try {
#ifdef NA_TEST_POLICIES
        semantics(); std::cout<<"semantics checks="<<checks<<"\n";
        invalid_graphs(); std::cout<<"graph validation checks="<<checks<<"\n";
        cancellation(); std::cout<<"cancellation checks="<<checks<<"\n";
        input_edges(); std::cout<<"input checks="<<checks<<"\n";
        races(); std::cout<<"race checks="<<checks<<"\n";
        isolation();
#else
        na_policy_graph g{}; na_policy_tick_input in{}; na_policy_state s{}; s.struct_size=sizeof(s);
        require(na_policy_load(0,0,&g)==NA_UNSUPPORTED,"disabled load"); require(na_policy_tick(0,0,&in,&s)==NA_UNSUPPORTED,"disabled tick");
        require(na_policy_get(0,0,&s)==NA_UNSUPPORTED,"disabled get"); require(na_policy_resolve(0,0,0,0)==NA_UNSUPPORTED,"disabled feedback");
        require(na_policy_interrupt(0,0)==NA_UNSUPPORTED&&na_policy_restart(0,0)==NA_UNSUPPORTED&&na_policy_clear(0,0)==NA_UNSUPPORTED,"disabled control");
#endif
        if(argc>1) { std::ofstream out(argv[1]); out<<"["; for(std::size_t i=0;i<samples.size();++i) { if(i) out<<","; out<<samples[i]; } out<<"]\n"; }
        std::cout<<"{\"status\":\"passed\",\"policy_checks\":"<<checks<<"}\n"; return 0;
    } catch(const std::exception& e) { std::cerr<<"policy check "<<checks<<": "<<e.what()<<"\n"; return 1; }
}
