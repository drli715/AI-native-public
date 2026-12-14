#include "teammate/kit.h"
#include "native_agent/c_api.h"
#include "native_agent/cooperation.h"
#include <iostream>
#include <string>
#include <thread>
#include <limits>
#include <stdexcept>
int count=0;
void expect(const char* name,uint32_t actual,uint32_t expected=0){++count;std::cout<<"{\"check\":\""<<name<<"\",\"actual\":"<<actual<<",\"expected\":"<<expected<<",\"passed\":"<<(actual==expected?"true":"false")<<"}\n";if(actual!=expected)throw std::runtime_error(name);}
tm_config config(){return {sizeof(tm_config),1,3,111,23001,1,720,1,0};}
tm_observation observation(uint64_t tick){return {sizeof(tm_observation),1,1,0,1,tick,0,0,3,0,4,0,8,0};}
tm_intent intent(uint64_t id,uint32_t mode=TM_ASSIST){return {sizeof(tm_intent),mode,1,id,700,4,0};}
tm_decision step(uint64_t h,uint64_t tick){auto o=observation(tick);tm_decision d{};d.size=sizeof(d);expect("step",tm_step(h,&o,&d));return d;}
int main(int argc,char** argv){try{
    if(argc!=2 || (std::string(argv[1])!="preflight"&&std::string(argv[1])!="verify")){std::cerr<<"teammate-tool preflight|verify\n";return 2;}
    auto c=config();char gaps[256]{};expect("preflight",tm_preflight(&c,gaps,sizeof(gaps)));std::cout<<"{\"requirements\":\""<<gaps<<"\"}\n";
    if(std::string(argv[1])=="preflight")return 0;
    uint64_t h=0;auto bad=c;bad.permissions=1;expect("team-required",tm_open(&bad,&h),7);bad.permissions=7;expect("QA-refused",tm_open(&bad,&h),7);bad.permissions=11;expect("admin-refused",tm_open(&bad,&h),7);
    for(unsigned feature:{1u,2u,4u,8u,32u,64u}){bad=c;bad.features&=~feature;expect("required-host-feature",tm_open(&bad,&h),9);}
    bad=c;bad.version=2;expect("wrong-version",tm_open(&bad,&h),1);expect("null-config",tm_open(nullptr,&h),1);expect("open",tm_open(&c,&h));
    auto q=intent(1);auto wrong=q;wrong.world=2;expect("stale-intent",tm_command(h,&wrong),6);wrong=q;wrong.mode=99;expect("invalid-mode",tm_command(h,&wrong),1);wrong=q;wrong.x=std::numeric_limits<double>::quiet_NaN();expect("nan-intent",tm_command(h,&wrong),1);wrong=q;wrong.expires_tick=0;expect("expired-intent",tm_command(h,&wrong),8);
    expect("command",tm_command(h,&q));expect("duplicate-command",tm_command(h,&q));wrong=q;wrong.mode=2;expect("mutated-duplicate",tm_command(h,&wrong),16);
    uint32_t thread_status=0;std::thread worker([&]{tm_stats s{};s.size=sizeof(s);thread_status=tm_get_stats(h,&s);});worker.join();expect("wrong-thread",thread_status,13);
    auto d=step(h,1);expect("move-kind",d.kind,TM_MOVE);auto o=observation(1);tm_decision z{};z.size=sizeof(z);expect("pending-dispatch",tm_step(h,&o,&z),12);expect("wrong-action-feedback",tm_feedback(h,d.action_id+1,2),16);expect("bad-state-feedback",tm_feedback(h,d.action_id,1),1);expect("running",tm_feedback(h,d.action_id,2));expect("stale-observation",tm_step(h,&o,&z),12);o=observation(2);o.world=2;expect("stale-world",tm_step(h,&o,&z),6);o.world=1;o.self_x=std::numeric_limits<double>::infinity();expect("nonfinite-observation",tm_step(h,&o,&z),1);
    q=intent(2,TM_FOLLOW);expect("replace-command",tm_command(h,&q));auto cancel=step(h,2);expect("replacement-cancel",cancel.kind,TM_CANCEL);expect("must-confirm-cancel",tm_feedback(h,d.action_id,3),16);expect("cancel-feedback",tm_feedback(h,d.action_id,6));d=step(h,3);expect("replacement-kind",d.kind,TM_MOVE);expect("replacement-running",tm_feedback(h,d.action_id,2));expect("leader-offline",tm_presence(h,0));q=intent(3);expect("offline-command",tm_command(h,&q),15);o=observation(4);o.peer_online=0;z.size=sizeof(z);expect("offline-step",tm_step(h,&o,&z));expect("offline-cancels",z.kind,4);expect("offline-cancel-confirm",tm_feedback(h,z.action_id,6));expect("pause",tm_pause(h,1));o.tick=5;expect("paused-step",tm_step(h,&o,&z),14);expect("resume",tm_pause(h,0));expect("leader-online",tm_presence(h,1));q=intent(3,TM_HOLD);expect("hold-command",tm_command(h,&q));d=step(h,5);expect("hold-idle",d.kind,0);expect("export",tm_export(h,"native-contract-trace.jsonl"));tm_stats s{};s.size=sizeof(s);expect("stats",tm_get_stats(h,&s));expect("real-messages",s.messages,3);expect("close",tm_close(h));expect("retired-handle",tm_get_stats(h,&s),3);
    // Unknown host results must block replay; game authority is not reconstructed.
    expect("unknown-open",tm_open(&c,&h));q=intent(1);expect("unknown-command",tm_command(h,&q));d=step(h,1);expect("unknown-feedback",tm_feedback(h,d.action_id,7));o=observation(2);z.size=sizeof(z);expect("unknown-no-replay",tm_step(h,&o,&z),16);expect("unknown-close",tm_close(h));
    // Action budget is retained across pause/resume.
    c.action_limit=1;expect("budget-open",tm_open(&c,&h));q=intent(1);expect("budget-command",tm_command(h,&q));d=step(h,1);expect("budget-first",tm_feedback(h,d.action_id,3));o=observation(2);z.size=sizeof(z);expect("budget-exhausted",tm_step(h,&o,&z),4);expect("budget-pause",tm_pause(h,1));expect("budget-resume",tm_pause(h,0));o.tick=3;expect("budget-not-reset",tm_step(h,&o,&z),4);expect("budget-close",tm_close(h));
    na_runtime_info retired{sizeof(retired),0,0};expect("core-runtime-destroyed",na_runtime_get_info(s.runtime,&retired),3);
    c=config();expect("claim-open",tm_open(&c,&h));q=intent(1);expect("claim-command",tm_command(h,&q));o=observation(1);o.self_x=4;z.size=sizeof(z);expect("claim-step",tm_step(h,&o,&z));expect("claim-interact",z.kind,2);
    s={};s.size=sizeof(s);expect("claim-stats",tm_get_stats(h,&s));na_coop_claim_request claim{sizeof(claim),NA_COOP_RESOURCE,1,1,z.lease_version,1000000000};na_coop_claim_view view{};view.struct_size=sizeof(view);expect("leader-resource-contest",na_coop_claim(s.runtime,s.leader,&claim,&view),16);
    expect("claim-effect-confirmed",tm_feedback(h,z.action_id,3));na_coop_claim_query query{sizeof(query),NA_COOP_RESOURCE,1};view.struct_size=sizeof(view);expect("claim-query",na_coop_inspect(s.runtime,s.leader,&query,&view));expect("claim-released",view.state,0);
    uint64_t other=0;c.instance=23002;c.world=2;expect("isolated-open",tm_open(&c,&other));tm_stats otherStats{};otherStats.size=sizeof(otherStats);expect("isolated-stats",tm_get_stats(other,&otherStats));na_coop_message_request msg{};msg.struct_size=sizeof(msg);msg.channel=1;msg.data_size=1;msg.message_id=1;msg.target=otherStats.companion;msg.ttl_ns=1000000000;na_coop_message received{};received.struct_size=sizeof(received);expect("cross-runtime-team-denied",na_coop_send(s.runtime,s.leader,&msg,&received),7);
    expect("isolated-close",tm_close(other));expect("claim-close",tm_close(h));
    c=config();expect("expiry-open",tm_open(&c,&h));q=intent(1,TM_HOLD);q.expires_tick=2;expect("expiry-command",tm_command(h,&q));d=step(h,1);d=step(h,2);expect("expired-duplicate-not-revived",tm_command(h,&q),8);expect("expiry-safe-hold",d.kind,0);expect("expiry-close",tm_close(h));
    std::cout<<"{\"status\":\"passed\",\"checks\":"<<count<<",\"LLM_calls\":0}\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
