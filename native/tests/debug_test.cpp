#include "debug.hpp"
#include "policy.hpp"
#include "scheduler.hpp"
#include "action.hpp"
#include "lifecycle_fixture.hpp"
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>
using namespace native_agent_c;
namespace {unsigned checks=0;void require(bool b,const char* message){++checks;if(!b)throw std::runtime_error(message);}
#ifdef NA_TEST_DEBUG
std::uint64_t monotonic_ns(){std::uint64_t t=0;check(na_monotonic_ns(&t));return t;}
#endif
}
int main(){try {
    static_assert(sizeof(na_trace_event)==176&&sizeof(na_trace_page)==5672&&sizeof(na_trace_stats)==1168&&sizeof(na_debug_agent_state)==272);
    Runtime rt(8);na_debug_config c{sizeof(c),8,127,0};
#ifndef NA_TEST_DEBUG
    require(na_debug_open(rt.handle(),&c)==NA_UNSUPPORTED,"OFF stub");
    require(na_debug_agent(0,0,nullptr)==NA_UNSUPPORTED,"OFF query");
#else
    Lifecycle life(rt);auto hc=lifecycle_config();hc.manifest.max_observation_age_ns=60000000000ULL;
    auto host=life.attach(hc);auto s1=life.session(host,{sizeof(na_session_config),2,1,0,1});auto s2=life.session(host,{sizeof(na_session_config),2,1,0,2});
    auto a=life.bind(s1,{sizeof(na_agent_binding),1,101,1});auto b=life.bind(s2,{sizeof(na_agent_binding),1,102,2});
    require(na_debug_open(rt.handle(),nullptr)==NA_INVALID_ARGUMENT,"null config");
    c.reserved=1;require(na_debug_open(rt.handle(),&c)==NA_INVALID_ARGUMENT,"reserved config");c.reserved=0;
    Debug debug(rt.handle(),8);debug.goal(a,10101);debug.goal(b,20202);
    require(debug.list(host,0)==a&&debug.list(host,1)==b,"enumerate agents");
    require(debug.agent(a).wait_flags&NA_WAIT_OBSERVATION,"no observation wait");
    auto oa=lifecycle_observation(rt.handle(),a,1);auto ob=lifecycle_observation(rt.handle(),b,1);life.observe(a,oa);life.observe(b,ob);
    Policy policy(rt);na_policy_graph g{};g.struct_size=sizeof(g);g.version=1;g.node_count=1;g.nodes[0].kind=NA_POLICY_EXTERNAL;g.nodes[0].timeout_ns=30000000000ULL;std::strcpy(g.nodes[0].key,"test-secret-DO-NOT-EXPORT-17");policy.load(a,g);auto p=policy.tick(a,oa);
    auto state=debug.agent(a);require(state.goal_id==10101&&state.policy_token==p.token&&state.policy_revision==p.revision&&state.wait_flags&NA_WAIT_POLICY,"actual policy and goal");
    require(debug.agent(b).goal_id==20202&&!(debug.agent(b).available&NA_DEBUG_POLICY),"agent isolation");
    life.event(host,lifecycle_event(NA_HOST_PAUSE,1,3));require(debug.agent(a).wait_flags&NA_WAIT_PAUSED,"pause wait");life.event(host,lifecycle_event(NA_HOST_RESUME,2,3));
    policy.resolve(a,p.token,NA_POLICY_FAILED);policy.tick(a,oa);policy.clear(a);
    auto sc=scheduler_defaults(8);sc.cpu_workers=1;sc.inference_workers=1;sc.cpu_slots=8;sc.inference_slots=8;sc.per_agent_limit=4;sc.host_ready_limit=8;Scheduler scheduler(rt);scheduler.open(host,sc);
    na_schedule_request q{};q.struct_size=sizeof(q);q.lane=1;q.priority=1;q.observation_sequence=1;q.deadline_monotonic_ns=monotonic_ns()+10000000000ULL;q.budget_ns=100000000ULL;auto task=scheduler.submit(a,q);
    require(debug.agent(a).queued_tasks==1&&debug.agent(a).wait_flags&NA_WAIT_QUEUE,"real queue wait");
    na_task_work work{};work.struct_size=sizeof(work);check(na_schedule_claim(rt.handle(),1,&work));require(work.info.task==task,"claim correlation");
    require(debug.agent(a).running_tasks==1&&debug.agent(a).wait_flags&NA_WAIT_WORKER,"real worker wait");
    volatile double result=0;for(unsigned i=0;i<100000;++i)result+=double(i)*0.000001;
    na_task_result tr{};tr.struct_size=sizeof(tr);tr.output_size=sizeof(double);double value=result;std::memcpy(tr.output,&value,sizeof(value));check(na_schedule_complete(rt.handle(),work.lease,&tr));na_task_completion completion{};check(scheduler.take(host,completion));scheduler.release(task);
    na_schedule_batch_request batch{};batch.struct_size=sizeof(batch);batch.operation=NA_SCHEDULE_BATCH_SUBMIT;batch.count=2;batch.targets[0]=a;batch.targets[1]=b;batch.requests[0]=q;batch.requests[1]=q;na_schedule_batch_result admitted{};admitted.struct_size=sizeof(admitted);check(na_schedule_batch(rt.handle(),&batch,&admitted));require(!admitted.items[0].status&&!admitted.items[1].status,"batch admission");
    for(unsigned i=0;i<2;++i){work.struct_size=sizeof(work);check(na_schedule_claim(rt.handle(),1,&work));check(na_schedule_complete(rt.handle(),work.lease,&tr));check(scheduler.take(host,completion));scheduler.release(completion.info.task);}
    require(debug.stats().stages[0].count==3&&debug.stats().stages[2].count==3,"queue and actual inference metrics include batch");scheduler.close(host);
    auto request=lifecycle_request(rt.handle(),a,NA_ADAPTER_EXECUTE,55).action;Actions actions(rt);auto action=actions.submit(a,request);auto d=actions.prepare(action,NA_ADAPTER_EXECUTE,monotonic_ns()+1000000000ULL);
    require(debug.agent(a).action_id==55&&debug.agent(a).wait_flags&NA_WAIT_HOST,"host action wait");
    na_command_reply reply{};reply.struct_size=sizeof(reply);reply.identity=d.packet.identity;reply.request_id=d.packet.request_id;reply.action_id=55;reply.confirmed=1;reply.state=NA_SUCCEEDED;na_action_info confirmed{};check(actions.complete(d.lease,&reply,confirmed));
    require(debug.agent(a).action_state==NA_SUCCEEDED,"confirmed action state");
    na_action_batch_request ab{};ab.struct_size=sizeof(ab);ab.count=2;ab.steps[0].operation=NA_ACTION_SUBMIT;ab.steps[0].target=a;ab.steps[0].input.request=request;ab.steps[0].input.request.action_id=57;ab.steps[1].operation=NA_ACTION_PREPARE;ab.steps[1].adapter_operation=NA_ADAPTER_EXECUTE;ab.steps[1].deadline_monotonic_ns=monotonic_ns()+1000000000;na_action_batch_result ar{};ar.struct_size=sizeof(ar);check(na_action_batch(rt.handle(),&ab,&ar));auto batch_action=ar.items[0].action;d=ar.items[1].output.dispatch;reply.identity=d.packet.identity;reply.request_id=d.packet.request_id;reply.action_id=57;ab={};ab.struct_size=sizeof(ab);ab.count=1;ab.steps[0].operation=NA_ACTION_COMPLETE;ab.steps[0].target=d.lease;ab.steps[0].input.reply=reply;ar.struct_size=sizeof(ar);check(na_action_batch(rt.handle(),&ab,&ar));require(ar.items[0].info.state==NA_SUCCEEDED,"batch action completion");actions.release(batch_action);
    request.action_id=58;std::strcpy(request.capability,"missing");na_handle invalid=0;require(na_action_submit(rt.handle(),a,&request,&invalid)==NA_UNKNOWN_CAPABILITY,"injected failure");
    state=debug.agent(a);require(state.failure_operation==106&&state.failure_status==NA_UNKNOWN_CAPABILITY&&state.failure_sequence,"failure location");
    auto before=debug.stats().recorded;for(unsigned i=0;i<20;++i)debug.agent(a);require(debug.stats().recorded==before,"queries are read-only");
    for(unsigned i=0;i<20;++i){auto o=lifecycle_observation(rt.handle(),b,i+2);life.observe(b,o);}
    auto page=debug.read();require(page.count==8&&page.lost_events>0&&page.events[0].sequence==page.oldest_sequence,"overflow explicit");
    for(unsigned i=1;i<page.count;++i)require(page.events[i].sequence==page.events[i-1].sequence+1,"ordered sequence");
    auto filtered=debug.read(0,a);require(filtered.count==0&&filtered.next_sequence==filtered.newest_sequence,"empty filter advances");
    na_trace_query future{sizeof(future),0,page.newest_sequence+1,0};na_trace_page output{};output.struct_size=sizeof(output);require(na_trace_read(rt.handle(),&future,&output)==NA_INVALID_ARGUMENT,"future cursor");
    std::atomic<bool> go{true};std::atomic<unsigned> bad{0};std::thread reader([&]{while(go){na_trace_stats t{};t.struct_size=sizeof(t);if(na_trace_get_stats(rt.handle(),&t))++bad;}});
    std::vector<std::thread> threads;for(unsigned j=0;j<4;++j)threads.emplace_back([&]{for(unsigned i=0;i<500;++i){const auto rc=na_policy_resolve(rt.handle(),b,999,NA_POLICY_FAILED);if(rc!=NA_NOT_FOUND)++bad;}});
    for(auto& t:threads)t.join();
    go=false;reader.join();require(bad==0,"concurrent reads and capture");
    require(debug.stats().reserved_bytes<2*1024*1024,"bounded trace storage");
    debug.close();Debug second(rt.handle(),8);require(second.stats().recorded==0,"fresh cycle");second.goal(a,7);life.unbind(b);
    for(unsigned i=0;i<20;++i){b=life.bind(s2,{sizeof(na_agent_binding),1,102,2});second.goal(b,i+1);require(second.agent(b).goal_id==i+1,"churn slot reclaimed");life.unbind(b);}
    na_debug_agent_state stale{};stale.struct_size=sizeof(stale);require(na_debug_agent(rt.handle(),b,&stale)==NA_INVALID_HANDLE,"stale agent rejected");
    actions.release(action);life.event(host,lifecycle_event(NA_HOST_WORLD_CHANGED,3,4));stale.struct_size=sizeof(stale);require(na_debug_agent(rt.handle(),a,&stale)==NA_INVALID_HANDLE,"world invalidates query");
#endif
    std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<"}\n";return 0;
}catch(const std::exception& e){std::cerr<<"after "<<checks<<" checks: "<<e.what()<<"\n";return 1;}}
