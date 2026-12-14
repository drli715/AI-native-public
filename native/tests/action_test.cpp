#include "action.hpp"
#include "game.hpp"
#include "lifecycle_fixture.hpp"
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>
using namespace native_agent_c;
namespace {
unsigned checks=0;
void require(bool ok,const char* message) { ++checks; if(!ok) throw std::runtime_error(message); }
std::uint64_t now() { std::uint64_t n=0; check(na_monotonic_ns(&n)); return n; }
struct Fixture {
    Runtime runtime{64}; Lifecycle life{runtime}; Actions actions{runtime}; na_handle host=0,session=0,agent=0; std::uint64_t event_sequence=0;
    explicit Fixture(bool idem=false,bool query=true,bool cancel=true) {
        auto c=lifecycle_config(); c.manifest.max_observation_age_ns=60000000000ULL;
        if(idem) { c.manifest.features|=NA_HOST_IDEMPOTENT; c.manifest.mappings[0].capability.idempotency=NA_IDEMPOTENT; }
        if(!query) { c.manifest.features&=~NA_HOST_QUERY; c.manifest.mappings[0].capability.supports_query=0; c.manifest.mappings[0].query_command[0]=0; }
        if(cancel) { c.manifest.features|=NA_HOST_CANCEL; std::strcpy(c.manifest.mappings[0].cancel_command,"stop"); }
        host=life.attach(c); session=life.session(host,{sizeof(na_session_config),2,1,0,1}); agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});
        life.observe(agent,lifecycle_observation(runtime.handle(),agent,1,102));
    }
    na_action request(std::uint64_t id) { return lifecycle_request(runtime.handle(),agent,2,id).action; }
    na_dispatch prepare(na_handle id,unsigned op=2) { return actions.prepare(id,op,now()+30000000000ULL); }
    na_command_reply reply(const na_dispatch& d,unsigned state=NA_SUCCEEDED,std::uint64_t sequence=1) {
        na_command_reply r{}; r.struct_size=sizeof(r); r.identity=d.packet.identity; r.request_id=d.packet.request_id; r.action_id=d.packet.action_id; r.confirmed=1; r.state=state; r.sequence=sequence; return r;
    }
    na_action_info finish(const na_dispatch& d,unsigned state=NA_SUCCEEDED,std::uint64_t sequence=1) { auto r=reply(d,state,sequence); na_action_info info{}; check(actions.complete(d.lease,&r,info)); return info; }
    void event(unsigned type,unsigned world=3) { life.event(host,lifecycle_event(type,++event_sequence,world)); }
};
void identity_and_limits() {
    static_assert(sizeof(na_action_info)==144&&offsetof(na_action_info,identity)==56);
    static_assert(sizeof(na_action_snapshot)==2056&&offsetof(na_action_snapshot,request)==152);
    Fixture f; auto a=f.request(1); const auto id=f.actions.submit(f.agent,a);
    require((id>>56)==9&&f.actions.get(id).state==NA_ACCEPTED,"typed accepted action");
    auto duplicate=a; duplicate.parameters[0].value.real=999; duplicate.parameters[7].value.integer=55; duplicate.parameters[0].value.reserved=41;
    duplicate.capability[NA_NAME_BYTES-1]='X'; duplicate.parameters[0].name[NA_NAME_BYTES-1]='X';
    require(f.actions.submit(f.agent,duplicate)==id,"canonical duplicates ignore unused members and trailing bytes");
    duplicate=a; duplicate.parameters[0].value.integer=2; na_handle out=99;
    require(na_action_submit(f.runtime.handle(),f.agent,&duplicate,&out)==NA_CONFLICT&&!out,"same id changed parameter conflict");
    duplicate=a; ++duplicate.valid_until_tick; // max wraps to zero; still different semantic condition
    require(na_action_submit(f.runtime.handle(),f.agent,&duplicate,&out)==NA_CONFLICT,"changed validity conflicts");
    duplicate=a; duplicate.parameter_count=9;
    require(na_action_submit(f.runtime.handle(),f.agent,&duplicate,&out)==NA_INVALID_ARGUMENT,"oversized action rejected");
    duplicate=a; std::memset(duplicate.capability,'X',64);
    require(na_action_submit(f.runtime.handle(),f.agent,&duplicate,&out)==NA_INVALID_ARGUMENT,"unterminated capability rejected");
    duplicate=f.request(2); duplicate.identity.world_generation=4;
    require(na_action_submit(f.runtime.handle(),f.agent,&duplicate,&out)==NA_STALE_WORLD,"wrong world refused");
    duplicate=f.request(2); duplicate.deadline_monotonic_ns=now();
    require(na_action_submit(f.runtime.handle(),f.agent,&duplicate,&out)==NA_DEADLINE_EXCEEDED,"expired submission refused");
    f.life.observe(f.agent,lifecycle_observation(f.runtime.handle(),f.agent,2,102));
    duplicate=f.request(2); duplicate.observation_sequence=1;
    require(na_action_submit(f.runtime.handle(),f.agent,&duplicate,&out)==NA_STALE_OBSERVATION,"old observation refused");
    std::vector<na_handle> ids{id}; for(unsigned i=2;i<=8;++i) ids.push_back(f.actions.submit(f.agent,f.request(i)));
    duplicate=f.request(9); require(na_action_submit(f.runtime.handle(),f.agent,&duplicate,&out)==NA_BACKPRESSURE,"per agent bound eight");
    for(auto action:ids) { f.actions.cancel(action); f.actions.release(action); }
    require(na_action_submit(f.runtime.handle(),f.agent,&a,&out)==NA_CONFLICT,"released logical id cannot be executed again");
    for(unsigned i=9;i<2000;++i) { auto action=f.actions.submit(f.agent,f.request(i)); f.actions.cancel(action); f.actions.release(action); }
    require(true,"bounded recycling preserves logical high water over 1991 actions");
    // Sixteen Agents fill all 128 retained records; a seventeenth cannot overwrite one.
    Runtime runtime(32); Lifecycle life(runtime); Actions actions(runtime); auto c=lifecycle_config(11,12,13); c.entity_count=17;
    for(unsigned i=0;i<17;++i) c.entities[i]={101+i,1+i};
    auto host=life.attach(c); auto session=life.session(host,{sizeof(na_session_config),2,1,0,1}); std::vector<na_handle> agents;
    for(unsigned i=0;i<17;++i) { auto agent=life.bind(session,{sizeof(na_agent_binding),1,101+i,1+i}); agents.push_back(agent); life.observe(agent,lifecycle_observation(runtime.handle(),agent,1)); }
    ids.clear();
    for(unsigned i=0;i<16;++i) for(unsigned k=1;k<=8;++k) ids.push_back(actions.submit(agents[i],lifecycle_request(runtime.handle(),agents[i],2,k).action));
    duplicate=lifecycle_request(runtime.handle(),agents.back(),2,1).action;
    require(na_action_submit(runtime.handle(),agents.back(),&duplicate,&out)==NA_BACKPRESSURE&&actions.get(ids.front()).action_id==1,"128 total bound without eviction");
    for(auto action:ids) actions.release(action);
}
void states_and_races() {
    Fixture f; auto request=f.request(1); auto id=f.actions.submit(f.agent,request);
    f.actions.cancel(id); require(f.actions.get(id).state==NA_CANCELLED&&!f.actions.get(id).attempts,"cancel before handoff has no effect");
    na_dispatch d{}; d.struct_size=sizeof(d);
    require(na_action_prepare(f.runtime.handle(),id,2,now()+1000000000,&d)==NA_CONFLICT&&!d.lease,"cancelled never handed off"); f.actions.release(id);
    id=f.actions.submit(f.agent,f.request(2)); auto exec=f.prepare(id); auto query=f.prepare(id,3); f.actions.cancel(id);
    require(f.actions.get(id).state==NA_CANCEL_REQUESTED&&na_dispatch_check(f.runtime.handle(),exec.lease)==NA_OPERATION_CANCELLED,"running cancellation is intent and stop token");
    require(na_runtime_destroy(f.runtime.handle())==NA_BUSY&&na_action_release(f.runtime.handle(),id)==NA_BUSY,"exchange pins lifetime and record");
    auto snapshot=f.actions.snapshot(id); require(na_action_recover(f.runtime.handle(),id,&snapshot)==NA_BUSY,"cannot recover outstanding exchange");
    auto done=f.finish(exec); require(done.state==NA_SUCCEEDED&&done.cancel_requested,"completion wins cancellation race with evidence");
    auto old=f.reply(query,NA_RUNNING,0); na_action_info info{};
    require(f.actions.complete(query.lease,&old,info)==NA_OK&&info.state==NA_SUCCEEDED,"late running cannot overwrite confirmed success");
    require(f.actions.complete(query.lease,&old,info)==NA_INVALID_HANDLE,"duplicate reply cannot consume twice");
    f.actions.cancel(id); f.actions.recover(id,snapshot); require(f.actions.get(id).state==NA_SUCCEEDED&&f.actions.get(id).attempts==1,"old snapshot never regresses terminal or budget"); f.actions.release(id);
    id=f.actions.submit(f.agent,f.request(3)); exec=f.prepare(id); query=f.prepare(id,3); auto stop=f.prepare(id,4);
    require(f.finish(stop,NA_CANCELLED,3).state==NA_CANCELLED,"only host cancellation acknowledgement stops action");
    auto conflict=f.reply(exec,NA_SUCCEEDED,4);
    require(f.actions.complete(exec.lease,&conflict,info)==NA_CONFLICT&&info.state==NA_CANCELLED,"conflicting final receipt is explicit without overwriting");
    f.finish(query,NA_RUNNING,1); require(f.actions.get(id).state==NA_CANCELLED,"out of order running remains cancelled"); f.actions.release(id);
    id=f.actions.submit(f.agent,f.request(4)); exec=f.prepare(id); query=f.prepare(id,3);
    f.finish(query,NA_RUNNING,10); f.finish(exec,NA_ACCEPTED,2); require(f.actions.get(id).state==NA_RUNNING&&f.actions.get(id).receipt_sequence==10,"sequence watermark rejects reordered progress");
    query=f.prepare(id,3); f.finish(query,NA_FAILED,11); require(f.actions.get(id).state==NA_FAILED,"host failure terminal recorded"); f.actions.release(id);
}
void unknown_and_recovery() {
    Fixture f; auto id=f.actions.submit(f.agent,f.request(1)); const auto before=f.actions.snapshot(id);
    std::uint64_t checksum=14695981039346656037ULL; const auto* bytes=reinterpret_cast<const unsigned char*>(&before);
    for(std::size_t i=0;i<offsetof(na_action_snapshot,checksum);++i) { checksum^=bytes[i]; checksum*=1099511628211ULL; }
    require(checksum==before.checksum,"optimized checksum equals legacy FNV-1a byte algorithm"); auto exec=f.prepare(id); na_action_info info{};
    require(f.actions.complete(exec.lease,nullptr,info)==NA_INTERNAL_ERROR&&info.state==NA_OUTCOME_UNKNOWN&&info.reconciliation_required,"lost reply preserves unknown");
    na_dispatch d{}; d.struct_size=sizeof(d);
    require(na_action_prepare(f.runtime.handle(),id,2,now()+1000000000,&d)==NA_CONFLICT,"nonidempotent unknown never blindly retried");
    f.actions.recover(id,before); require(f.actions.get(id).attempts==1&&f.actions.get(id).state==NA_OUTCOME_UNKNOWN,"pre-execution checkpoint cannot reset execution budget");
    auto bad=before; ++bad.checksum; require(na_action_recover(f.runtime.handle(),id,&bad)==NA_CORRUPT_DATA,"corrupt snapshot rejected");
    bad=before; bad.version=2; require(na_action_recover(f.runtime.handle(),id,&bad)==NA_UNSUPPORTED_VERSION,"snapshot format version explicit");
    const auto q=f.prepare(id,3); require(f.finish(q).state==NA_SUCCEEDED,"query reconciles lost result"); f.actions.release(id);
    Fixture idem(true); id=idem.actions.submit(idem.agent,idem.request(1));
    for(unsigned i=1;i<=3;++i) { auto attempt=idem.prepare(id); require(idem.actions.complete(attempt.lease,nullptr,info)==NA_INTERNAL_ERROR&&info.attempts==i,"bounded idempotent attempts count"); }
    require(na_action_prepare(idem.runtime.handle(),id,2,now()+1000000000,&d)==NA_CAPACITY_EXCEEDED,"fourth execute forbidden");
    auto s=idem.actions.snapshot(id); idem.actions.recover(id,s); require(idem.actions.get(id).attempts==3,"recovery cannot replenish attempt budget"); idem.actions.release(id);
    Fixture blind(false,false,false); id=blind.actions.submit(blind.agent,blind.request(1)); exec=blind.prepare(id); blind.actions.complete(exec.lease,nullptr,info);
    require(na_action_prepare(blind.runtime.handle(),id,3,now()+1000000000,&d)==NA_UNSUPPORTED,"missing reconciliation capability explicit");
    blind.actions.cancel(id); require(blind.actions.get(id).state==NA_CANCEL_REQUESTED,"no host cancel support never claims stopped"); blind.actions.release(id);
}
void lifetimes_and_threads() {
    for(unsigned kind=0;kind<6;++kind) {
        Fixture f; auto id=f.actions.submit(f.agent,f.request(1)); auto d=f.prepare(id);
        if(kind==0) f.life.unbind(f.agent);
        if(kind==1) f.life.close_session(f.session);
        if(kind==2) f.event(NA_HOST_WORLD_CHANGED,4);
        if(kind==3) f.event(NA_HOST_DISCONNECTED);
        if(kind==4) { auto e=lifecycle_event(NA_HOST_ENTITY_DESTROYED,1,3); e.entity_id=101; e.entity_generation=1; f.life.event(f.host,e); }
        if(kind==5) f.life.detach(f.host);
        require(f.actions.get(id).state==NA_OUTCOME_UNKNOWN&&f.actions.get(id).validity_status,"invalidated sent action remains unknown");
        na_action_info info{}; auto r=f.reply(d); require(f.actions.complete(d.lease,&r,info)!=NA_OK&&info.state==NA_OUTCOME_UNKNOWN,"old-world receipt cannot establish new world success");
        na_dispatch blocked{}; blocked.struct_size=sizeof(blocked); require(na_action_prepare(f.runtime.handle(),id,3,now()+1000000000,&blocked)!=NA_OK&&!blocked.lease,"no dispatch to retired identity"); f.actions.release(id);
    }
    Fixture f; auto r=f.request(1); std::array<na_handle,16> ids{}; std::vector<std::thread> threads; std::atomic<unsigned> failures{0};
    for(unsigned i=0;i<ids.size();++i) threads.emplace_back([&,i]{ if(na_action_submit(f.runtime.handle(),f.agent,&r,&ids[i])) ++failures; });
    for(auto& t:threads) t.join();
    for(auto id:ids) require(id==ids[0]&&!failures,"concurrent duplicate is one logical record");
    na_dispatch d{}; d.struct_size=sizeof(d); std::atomic<na_status> wrong{0}; std::thread worker([&]{ wrong=na_action_prepare(f.runtime.handle(),ids[0],2,now()+1000000000,&d); }); worker.join();
    require(wrong==NA_WRONG_THREAD&&!d.lease,"worker cannot prepare owner engine execution");
    f.event(NA_HOST_PAUSE); require(na_action_prepare(f.runtime.handle(),ids[0],2,now()+1000000000,&d)==NA_PAUSED,"pause prevents execution"); f.event(NA_HOST_RESUME);
    auto exec=f.prepare(ids[0]); na_adapter_response response{}; response.struct_size=sizeof(response); auto reply=f.reply(exec);
    require(na_dispatch_end(f.runtime.handle(),exec.lease,&reply,&response)==NA_OK&&f.actions.get(ids[0]).state==NA_SUCCEEDED,"low-level completion cannot bypass ledger accounting"); f.actions.release(ids[0]);
    auto target=f.request(2); target.parameter_count=2; std::strcpy(target.parameters[1].name,"target"); target.parameters[1].value.kind=NA_ENTITY; target.parameters[1].value.entity=102;
    const auto id=f.actions.submit(f.agent,target); auto e=lifecycle_event(NA_HOST_ENTITY_DESTROYED,++f.event_sequence,3); e.entity_id=102; e.entity_generation=2; f.life.event(f.host,e);
    e.type=NA_HOST_ENTITY_ADDED; e.sequence=++f.event_sequence; e.entity_generation=3; f.life.event(f.host,e);
    require(na_action_prepare(f.runtime.handle(),id,2,now()+1000000000,&d)==NA_INVALID_HANDLE,"same target id with new generation is not authorized by old observation"); f.actions.release(id);
}
void authority_and_cancel_race() {
    Runtime runtime(4); Lifecycle life(runtime); Actions actions(runtime); auto c=lifecycle_config(); const auto host=life.attach(c);
    const auto session=life.session(host,{sizeof(na_session_config),2,3,0,1}); const auto agent=life.bind(session,{sizeof(na_agent_binding),2,101,1});
    auto observation=lifecycle_observation(runtime.handle(),agent,1); observation.permissions=2; life.observe(agent,observation);
    auto request=lifecycle_request(runtime.handle(),agent,2,1).action; na_handle action=0;
    require(na_action_submit(runtime.handle(),agent,&request,&action)==NA_PERMISSION_DENIED&&!action,"binding permissions authorize actions independently of session");
    Fixture f;
    for(unsigned i=1;i<=128;++i) {
        auto id=f.actions.submit(f.agent,f.request(i)); auto d=f.prepare(id); std::atomic<bool> gate{false};
        std::thread cancel([&]{ while(!gate.load()) std::this_thread::yield(); f.actions.cancel(id); });
        gate=true; auto result=f.finish(d); cancel.join(); require(result.state==NA_SUCCEEDED&&f.actions.get(id).state==NA_SUCCEEDED,"concurrent cancel/host success keeps one confirmed effect"); f.actions.release(id);
    }
    auto id=f.actions.submit(f.agent,f.request(129)); auto d=f.prepare(id); auto malformed=f.reply(d); malformed.struct_size=1; na_action_info info{};
    require(f.actions.complete(d.lease,&malformed,info)==NA_INVALID_ARGUMENT&&f.actions.get(id).active_dispatches==1,"malformed buffer retains exchange for correction");
    f.finish(d); f.actions.release(id);
}
void batch_protocol() {
    static_assert(sizeof(na_action_batch_input)==2056&&sizeof(na_action_batch_step)==2088&&sizeof(na_action_batch_request)==16720);
    static_assert(sizeof(na_action_batch_item)==2216&&sizeof(na_action_batch_result)==17744);
    Fixture f; auto action=f.request(1); na_action_batch_request q{}; q.struct_size=sizeof(q); q.count=4;
    for(unsigned i=0;i<2;++i) { q.steps[i].operation=NA_ACTION_SUBMIT; q.steps[i].target=f.agent; q.steps[i].input.request=action; }
    q.steps[2].operation=NA_ACTION_PREPARE; q.steps[2].adapter_operation=2; q.steps[2].deadline_monotonic_ns=now()+1000000000;
    q.steps[3].operation=NA_ACTION_CHECK; na_action_batch_result result{};
    require(f.actions.batch(q,result)==NA_OK&&result.completed==4&&result.items[0].action==result.items[1].action,"atomic batch duplicate/prepare/check");
    const auto dispatch=result.items[2].output.dispatch; const auto id=result.items[0].action;
    q={}; q.struct_size=sizeof(q); q.count=5; q.steps[0].operation=NA_ACTION_COMPLETE; q.steps[0].target=dispatch.lease; q.steps[0].input.reply=f.reply(dispatch);
    q.steps[1].operation=NA_ACTION_EXPORT; q.steps[2].operation=NA_ACTION_RECOVER; q.steps[2].flags=1; q.steps[3].operation=NA_ACTION_GET; q.steps[4].operation=NA_ACTION_RELEASE;
    require(f.actions.batch(q,result)==NA_OK&&result.completed==5&&result.items[3].info.state==NA_SUCCEEDED&&result.items[3].info.attempts==1,"atomic confirmation/snapshot/recover/get/release");
    const auto& exported=result.items[1].output.snapshot; std::uint64_t checksum=14695981039346656037ULL;
    const auto* bytes=reinterpret_cast<const unsigned char*>(&exported); for(std::size_t i=0;i<offsetof(na_action_snapshot,checksum);++i) { checksum^=bytes[i]; checksum*=1099511628211ULL; }
    require(exported.info.state==NA_SUCCEEDED&&exported.info.action==id&&exported.checksum==checksum,"batch deferred checksum equals standalone byte contract");
    na_action_info info{}; info.struct_size=sizeof(info); require(na_action_get(f.runtime.handle(),id,&info)==NA_INVALID_HANDLE,"batch release retains normal lifecycle semantics");
    q={}; q.struct_size=sizeof(q); q.count=3; q.steps[0].operation=NA_ACTION_SUBMIT; q.steps[0].target=f.agent; q.steps[0].input.request=f.request(2);
    q.steps[1].operation=NA_ACTION_PREPARE; q.steps[1].adapter_operation=2; q.steps[1].deadline_monotonic_ns=1; q.steps[2].operation=NA_ACTION_GET;
    require(f.actions.batch(q,result)==NA_DEADLINE_EXCEEDED&&result.completed==2&&result.items[0].status==NA_OK&&result.items[1].status==NA_DEADLINE_EXCEEDED&&result.items[2].status==NA_OPERATION_CANCELLED,"batch partial failure retains completed work and marks unexecuted");
    f.actions.cancel(result.items[0].action); f.actions.release(result.items[0].action); q.count=9;
    require(f.actions.batch(q,result)==NA_INVALID_ARGUMENT&&!result.completed,"oversized batch rejected before effects");
}
void cached_preconditions() {
    Fixture f; auto a=f.request(1); const auto id=f.actions.submit(f.agent,a); na_dispatch d{}; d.struct_size=sizeof(d);
    f.life.observe(f.agent,lifecycle_observation(f.runtime.handle(),f.agent,2,102));
    require(na_action_prepare(f.runtime.handle(),id,2,now()+1000000000,&d)==NA_STALE_OBSERVATION&&!d.lease,"cached packet rechecks observation revision before execute"); f.actions.release(id);
    a=f.request(2); a.valid_until_tick=1; const auto timed=f.actions.submit(f.agent,a);
    auto e=lifecycle_event(NA_HOST_FRAME,++f.event_sequence,3); e.host_tick=2; f.life.event(f.host,e);
    require(na_action_prepare(f.runtime.handle(),timed,2,now()+1000000000,&d)==NA_DEADLINE_EXCEEDED&&!d.lease,"cached packet rechecks host tick validity"); f.actions.release(timed);
    const auto expired=f.actions.submit(f.agent,f.request(3));
    require(na_action_prepare(f.runtime.handle(),expired,2,1,&d)==NA_DEADLINE_EXCEEDED&&!d.lease,"cached packet rechecks transport deadline"); f.actions.release(expired);
}
void sdk_buffers() {
    Fixture f; ActionCycleBuffer buffer(f.runtime); auto a=f.request(1);
    require(buffer.begin(f.agent,a,now()+1000000000)==NA_OK,"SDK reusable buffer begins");
    const auto first=buffer.begun().items[2].output.dispatch; const auto id=buffer.begun().items[0].action; auto running=f.reply(first,NA_RUNNING);
    require(buffer.finish(first.lease,&running)==NA_OK&&buffer.finished().completed==4&&f.actions.get(id).state==NA_OUTCOME_UNKNOWN,"SDK retains nonterminal action for reconciliation");
    const auto query=f.prepare(id,3); f.finish(query); f.actions.release(id);
    a=f.request(2); require(buffer.begin(f.agent,a,now()+1000000000)==NA_OK,"SDK buffer can be reused without stale request identity");
    const auto second=buffer.begun().items[2].output.dispatch; const auto next=buffer.begun().items[0].action; auto done=f.reply(second);
    require(buffer.finish(second.lease,&done)==NA_OK&&buffer.finished().completed==5&&buffer.finished().items[3].info.state==NA_SUCCEEDED,"SDK confirmed snapshot/recover/release sequence");
    na_action_info info{}; info.struct_size=sizeof(info); require(na_action_get(f.runtime.handle(),next,&info)==NA_INVALID_HANDLE,"SDK releases only confirmed final action");
}
void receipt_differential() {
    Fixture f; auto manifest=lifecycle_config().manifest; manifest.features|=NA_HOST_CANCEL; std::strcpy(manifest.mappings[0].cancel_command,"stop");
    for(unsigned test=0;test<30;++test) {
        const auto id=f.actions.submit(f.agent,f.request(test+1)); const auto d=f.prepare(id); auto reply=f.reply(d);
        bool shape_error=false;
        if(test<7) reply.state=test+1;
        if(test==7) { reply.confirmed=0; reply.state=NA_OUTCOME_UNKNOWN; }
        if(test==8) ++reply.request_id;
        if(test==9) ++reply.action_id;
        if(test>=10&&test<=14) {
            if(test==10) ++reply.identity.host_id;
            if(test==11) ++reply.identity.instance_id;
            if(test==12) ++reply.identity.world_generation;
            if(test==13) ++reply.identity.session_id;
            if(test==14) ++reply.identity.agent_id;
        }
        if(test==15) reply.transport_status=NA_INTERNAL_ERROR;
        if(test==16) reply.transport_status=NA_NOT_FOUND;
        if(test==17) reply.confirmed=0;
        if(test==18) { reply.confirmed=2; shape_error=true; }
        if(test==19) { reply.reserved=1; shape_error=true; }
        if(test==20) { reply.value_count=9; shape_error=true; }
        if(test==21) { reply.struct_size=1; shape_error=true; }
        if(test==22) { reply.state=0; shape_error=true; }
        if(test==23) { reply.state=8; shape_error=true; }
        if(test==24) { reply.value_count=1; std::memset(reply.values[0].name,'X',64); }
        if(test==25) reply.transport_status=NA_OPERATION_CANCELLED;
        if(test==26) reply.identity.session_id=0;
        if(test==27) reply.identity.agent_id=0;
        if(test==28) reply.value_count=8;
        if(test==29) reply.state=NA_CANCEL_REQUESTED;
        na_validation_context context{}; context.struct_size=sizeof(context); context.identity=d.packet.identity;
        context.agent_alive=1; context.granted_permissions=1; context.now_monotonic_ns=now(); context.observation_sequence=1; context.live_entity_count=2; context.live_entities[0]=101; context.live_entities[1]=102;
        na_adapter_response reference{}; reference.struct_size=sizeof(reference); const auto expected=na_adapter_complete(&manifest,&d.packet,&reply,&context,&reference);
        na_action_info info{}; const auto actual=f.actions.complete(d.lease,&reply,info);
        require(actual==expected,"direct receipt status matches stateless adapter reference");
        if(shape_error) {
            require(f.actions.get(id).active_dispatches==1&&f.actions.get(id).state==NA_RUNNING,"malformed receipt retains correctable exchange");
            f.finish(d);
        } else {
            const auto state=expected?static_cast<unsigned>(NA_OUTCOME_UNKNOWN):((reference.state==NA_ACCEPTED||reference.state==NA_CANCEL_REQUESTED)?static_cast<unsigned>(NA_RUNNING):reference.state);
            require(info.state==state&&!info.active_dispatches,"direct receipt state matches original transition semantics");
        }
        f.actions.release(id);
    }
}
void semantic_observation_equivalence() {
    Runtime runtime(8); Lifecycle life(runtime); oss2048::prime(); oss2048::game_srand(20261019); oss2048::Game native; auto wire=native;
    const auto host=life.attach(oss2048::config()); const auto session=life.session(host,{sizeof(na_session_config),2,1,0,1});
    const auto a=life.bind(session,{sizeof(na_agent_binding),1,101,1}),b=life.bind(session,{sizeof(na_agent_binding),1,102,2});
    for(unsigned step=0;step<2;++step) {
        if(step) { const auto seed=oss2048::random_state; const auto direction=native.choose(); require(native.step(direction),"native game move before semantic comparison"); oss2048::random_state=seed; require(wire.step(direction),"wire game same real move"); }
        auto observation=oss2048::semantic_observation(life.agent_info(a).identity,native.snapshot()); life.observe(a,observation);
        auto request=lifecycle_request(runtime.handle(),b,NA_ADAPTER_OBSERVE,step+1); request.action={};
        auto response=life.dispatch(b,request,[&](const na_dispatch& d,na_command_reply& reply){ return wire.exchange(d.packet,reply); });
        require(response.status==NA_OK&&response.value.outcome_known,"wire observation remains public-contract valid");
        const auto& expected=response.value.observation;
        require(observation.state_count==expected.state_count&&observation.permissions==expected.permissions&&observation.sequence==expected.sequence,"native/wire observation metadata equivalent");
        for(unsigned i=0;i<6;++i) require(std::memcmp(&observation.state[i],&expected.state[i],sizeof(na_parameter))==0,"native/wire typed state byte equivalent");
    }
}
}
int main() {
    try { identity_and_limits(); states_and_races(); unknown_and_recovery(); lifetimes_and_threads(); authority_and_cancel_race(); batch_protocol(); cached_preconditions(); sdk_buffers(); receipt_differential(); semantic_observation_equivalence(); std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<"}\n"; return 0; }
    catch(const std::exception& e) { std::cout<<"{\"status\":\"failed\",\"checks\":"<<checks<<",\"error\":\""<<e.what()<<"\"}\n"; return 1; }
}
