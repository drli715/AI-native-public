#include "native_agent/c_api.h"
#include "native_agent/recovery.h"
_Static_assert(sizeof(na_recovery_config)==552 && sizeof(na_recovery_info)==88 && sizeof(na_recovery_charge)==48 && sizeof(na_recovery_agent)==40,"recovery layouts");
#include "native_agent/cooperation.h"
_Static_assert(sizeof(na_coop_config)==24 && sizeof(na_coop_message_request)==296 && sizeof(na_coop_message)==312,"cooperation message layouts");
_Static_assert(sizeof(na_coop_claim_request)==40 && sizeof(na_coop_claim_view)==48 && sizeof(na_coop_resolution)==40,"cooperation claim layouts");
#include "native_agent/planner.h"
#include "native_agent/learning.h"
_Static_assert(sizeof(na_memory_proposal)==64 && sizeof(na_memory_review)==48 && sizeof(na_weight_package)==128,"learning package layouts");
_Static_assert(sizeof(na_learning_dataset)==4632 && sizeof(na_training_request)==4800 && sizeof(na_weights_config)==4664,"trainer layouts");
_Static_assert(sizeof(na_planner_config)==568 && sizeof(na_planner_request)==880 && sizeof(na_planner_proposal)==344,"planner C layouts");
#include "native_agent/adapter.h"
#include "native_agent/lifecycle.h"
#include "native_agent/memory.h"
#include "native_agent/action.h"
#include "native_agent/scheduler.h"
#include "native_agent/perception.h"
_Static_assert(sizeof(na_perception_config)==48 && sizeof(na_perception_frame)==3720 && sizeof(na_perception_view)==3744,"perception input layouts");
_Static_assert(sizeof(na_perception_output)==1736 && sizeof(na_perception_completion)==1864 && sizeof(na_perception_stats)==120,"perception output layouts");
#include "native_agent/perception.h"
_Static_assert(sizeof(na_perception_config)==48 && sizeof(na_perception_frame)==3720 && sizeof(na_perception_view)==3744,"perception input layouts");
_Static_assert(sizeof(na_perception_output)==1736 && sizeof(na_perception_completion)==1864 && sizeof(na_perception_stats)==120,"perception output layouts");
_Static_assert(sizeof(na_schedule_batch_request)==8592 && sizeof(na_schedule_batch_result)==9616,"scheduling batch layouts");
_Static_assert(sizeof(na_action_info)==144 && sizeof(na_action_snapshot)==2056, "action layouts");
_Static_assert(sizeof(na_memory_config)==528 && sizeof(na_memory_identity)==24 && sizeof(na_memory_update)==1112, "memory input layouts");
_Static_assert(sizeof(na_memory_value)==1056 && sizeof(na_memory_stats_data)==120 && offsetof(na_memory_update,data)==88, "memory output layouts");
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr,"C ABI check failed at %d\n",__LINE__); return 1; } } while(0)
_Static_assert(sizeof(na_runtime_config)==16, "config layout");
_Static_assert(sizeof(na_runtime_info)==16, "info layout");
_Static_assert(sizeof(na_protocol_version)==16, "version layout");
_Static_assert(sizeof(na_value)==152, "value layout");
_Static_assert(sizeof(na_parameter)==216, "parameter layout");
_Static_assert(sizeof(na_parameter_spec)==104, "spec layout");
_Static_assert(sizeof(na_capability)==920, "capability layout");
_Static_assert(sizeof(na_action)==1896, "action layout");
_Static_assert(sizeof(na_observation)==1840, "observation layout");
_Static_assert(sizeof(na_validation_context)==600, "context layout");
_Static_assert(offsetof(na_action, parameters)==168, "parameter offset");
_Static_assert(sizeof(na_adapter_manifest)==15768, "manifest layout");
_Static_assert(sizeof(na_adapter_report)==5392, "report layout");
_Static_assert(sizeof(na_adapter_request)==1928, "request layout");
_Static_assert(sizeof(na_command_packet)==2000, "packet layout");
_Static_assert(sizeof(na_command_reply)==1848, "reply layout");
_Static_assert(sizeof(na_adapter_response)==1864, "response layout");
_Static_assert(sizeof(na_host_entity)==16 && sizeof(na_host_config)==16824, "host layouts");
_Static_assert(sizeof(na_host_info)==80 && sizeof(na_host_event_data)==64, "host info/event layouts");
_Static_assert(sizeof(na_session_config)==24 && sizeof(na_agent_binding)==24, "session and binding layouts");
_Static_assert(sizeof(na_agent_info)==112 && sizeof(na_dispatch)==2056, "agent and dispatch layouts");
static int lifecycle_c_path(void) {
    na_runtime_config rc={sizeof(rc),1,0,2}; na_handle rt=0,host=0,session=0,agent=0;
    na_host_config hc={0}; hc.struct_size=sizeof(hc); hc.entity_count=1; hc.entities[0].entity_id=101; hc.entities[0].entity_generation=1;
    hc.manifest.struct_size=sizeof(hc.manifest); hc.manifest.schema_major=1; hc.manifest.directions=2; hc.manifest.features=67; hc.manifest.granted_permissions=1; hc.manifest.transport_kind=1;
    hc.manifest.host_id=1; hc.manifest.instance_id=2; hc.manifest.world_generation=3; hc.manifest.max_observation_age_ns=1000000000; hc.manifest.coordinate_scale=1;
    strcpy(hc.manifest.adapter_id,"c_host"); strcpy(hc.manifest.game_build,"c-binding-test"); strcpy(hc.manifest.host_protocol,"NAP1"); strcpy(hc.manifest.observe_command,"inspect"); strcpy(hc.manifest.coordinate_frame,"non_spatial");
    hc.manifest.mapping_count=1; hc.manifest.mappings[0].capability.struct_size=sizeof(na_capability); hc.manifest.mappings[0].capability.required_permissions=1; hc.manifest.mappings[0].directions=2;
    strcpy(hc.manifest.mappings[0].capability.name,"act"); strcpy(hc.manifest.mappings[0].execute_command,"apply");
    hc.manifest.observation_count=1; strcpy(hc.manifest.observations[0].source,"counter"); strcpy(hc.manifest.observations[0].target,"score"); hc.manifest.observations[0].kind=NA_INT; hc.manifest.observations[0].permissions=1; hc.manifest.observations[0].required=1;
    hc.manifest.requirement_count=1; strcpy(hc.manifest.requirements[0].capability,"act"); hc.manifest.requirements[0].directions=2;
    hc.manifest.granted_permissions=3;
    na_session_config sc={sizeof(sc),2,3,0,7}; na_agent_binding b={sizeof(b),3,101,1};
    CHECK(na_runtime_create(&rc,&rt)==0 && na_host_attach(rt,&hc,&host)==0 && na_session_create(rt,host,&sc,&session)==0 && na_agent_bind(rt,session,&b,&agent)==0);
    na_host_info hi={0}; hi.struct_size=sizeof(hi); CHECK(na_host_get_info(rt,host,&hi)==0 && hi.owner_thread && hi.agent_count==1);
    na_agent_info ai={0}; ai.struct_size=sizeof(ai); CHECK(na_agent_get_info(rt,agent,&ai)==0);
#ifdef NA_TEST_COOPERATION
    {
        na_coop_config cfg={sizeof(cfg),2,2,2,1000000000};
        na_coop_message_request mq={0};na_coop_message msg={0};na_coop_receive_query rq={sizeof(rq),1,0};
        na_coop_claim_request cq={sizeof(cq),1,1,1,0,1000000000};na_coop_claim_view cv={0};na_coop_claim_query iq={sizeof(iq),1,1};
        na_coop_resolution resolution={sizeof(resolution),1,1,0,agent,1000000000};na_coop_change change={sizeof(change),1,2,0,1,0};na_coop_stats stats={0};
        mq.struct_size=sizeof(mq);mq.channel=1;mq.data_size=1;mq.message_id=1;mq.target=agent;mq.ttl_ns=1000000000;mq.data[0]=42;msg.struct_size=sizeof(msg);cv.struct_size=sizeof(cv);stats.struct_size=sizeof(stats);
        CHECK(na_coop_open(rt,host,&cfg)==0&&na_coop_send(rt,agent,&mq,&msg)==0&&na_coop_receive(rt,agent,&rq,&msg)==0&&msg.data[0]==42);
        CHECK(na_coop_claim(rt,agent,&cq,&cv)==0&&na_coop_inspect(rt,agent,&iq,&cv)==0);
        resolution.expected_version=cv.version;CHECK(na_coop_resolve(rt,agent,&resolution,&cv)==NA_PERMISSION_DENIED);
        change.expected_version=resolution.expected_version;CHECK(na_coop_update(rt,agent,&change,&cv)==0&&cv.state==NA_COOP_DONE&&na_coop_get_stats(rt,agent,&stats)==0&&stats.claims==1&&na_coop_close(rt,host)==0);
        puts("C cooperation: messages, claims, completion, permission boundary and all 9 symbols passed");
    }
#endif
    na_adapter_request request={0}; request.struct_size=sizeof(request); request.operation=NA_ADAPTER_OBSERVE; request.direction=2; request.request_id=1;
    CHECK(na_monotonic_ns(&request.deadline_monotonic_ns)==0); request.deadline_monotonic_ns+=30000000000ULL;
    na_dispatch d={0}; d.struct_size=sizeof(d); CHECK(na_dispatch_begin(rt,agent,&request,&d)==0 && na_dispatch_check(rt,d.lease)==0);
    CHECK(na_runtime_destroy(rt)==NA_BUSY);
    na_command_reply reply={0}; reply.struct_size=sizeof(reply); reply.identity=d.packet.identity; reply.request_id=1; reply.confirmed=1; reply.state=NA_SUCCEEDED; reply.sequence=1; reply.value_count=1;
    strcpy(reply.values[0].name,"counter"); reply.values[0].value.kind=NA_INT; reply.values[0].value.integer=41; na_monotonic_ns(&reply.sampled_monotonic_ns);
    na_adapter_response response={0}; response.struct_size=sizeof(response); CHECK(na_dispatch_end(rt,d.lease,&reply,&response)==0 && response.observation.state[0].value.integer==41);
    response.observation.sequence=2; na_monotonic_ns(&response.observation.sampled_monotonic_ns); CHECK(na_agent_observe(rt,agent,&response.observation)==0);
    na_action action={0}; action.struct_size=sizeof(action); action.protocol.major=1; action.identity=ai.identity; action.action_id=1; action.observation_sequence=2; action.valid_until_tick=UINT64_MAX; action.deadline_monotonic_ns=request.deadline_monotonic_ns; strcpy(action.capability,"act");
    na_handle logical=0; CHECK(na_action_submit(rt,agent,&action,&logical)==NA_OK);
    na_action_snapshot snapshot={0}; snapshot.struct_size=sizeof(snapshot); CHECK(na_action_export(rt,logical,&snapshot)==NA_OK);
    CHECK(na_action_prepare(rt,logical,NA_ADAPTER_EXECUTE,request.deadline_monotonic_ns,&d)==NA_OK);
    memset(&reply,0,sizeof(reply)); reply.struct_size=sizeof(reply); reply.identity=d.packet.identity; reply.request_id=d.packet.request_id; reply.action_id=d.packet.action_id; reply.confirmed=1; reply.state=NA_SUCCEEDED;
    na_action_info action_info={0}; action_info.struct_size=sizeof(action_info);
    CHECK(na_action_complete(rt,d.lease,&reply,&action_info)==NA_OK && action_info.state==NA_SUCCEEDED);
    CHECK(na_action_recover(rt,logical,&snapshot)==NA_OK && na_action_cancel(rt,logical)==NA_OK);
    CHECK(na_action_get(rt,logical,&action_info)==NA_OK && action_info.state==NA_SUCCEEDED && action_info.attempts==1);
    CHECK(na_action_release(rt,logical)==NA_OK);
    na_action_batch_request batch={0}; batch.struct_size=sizeof(batch); batch.count=4; action.action_id=2;
    batch.steps[0].operation=NA_ACTION_SUBMIT; batch.steps[0].target=agent; batch.steps[0].input.request=action;
    batch.steps[1].operation=NA_ACTION_CANCEL; batch.steps[2].operation=NA_ACTION_GET; batch.steps[3].operation=NA_ACTION_RELEASE;
    na_action_batch_result batch_result={0}; batch_result.struct_size=sizeof(batch_result);
    CHECK(na_action_batch(rt,&batch,&batch_result)==NA_OK && batch_result.completed==4 && batch_result.items[2].info.state==NA_CANCELLED);
    na_scheduler_config scheduler_config={sizeof(scheduler_config),2,1,128,32,2,8,32,500000000,0,0}; CHECK(na_scheduler_open(rt,host,&scheduler_config)==NA_OK);
    na_schedule_batch_request scheduled={0}; scheduled.struct_size=sizeof(scheduled); scheduled.operation=1; scheduled.count=1; scheduled.targets[0]=agent;
    scheduled.requests[0].struct_size=sizeof(na_schedule_request); scheduled.requests[0].priority=1; scheduled.requests[0].input_size=1; scheduled.requests[0].input[0]=42; scheduled.requests[0].observation_sequence=2; scheduled.requests[0].deadline_monotonic_ns=request.deadline_monotonic_ns; scheduled.requests[0].budget_ns=5000000;
    na_schedule_batch_result scheduled_result={0}; scheduled_result.struct_size=sizeof(scheduled_result); CHECK(na_schedule_batch(rt,&scheduled,&scheduled_result)==NA_OK && scheduled_result.items[0].status==NA_OK);
    const na_handle scheduled_task=scheduled_result.items[0].task; CHECK(na_schedule_cancel(rt,scheduled_task)==NA_OK);
    scheduled.operation=3; scheduled.targets[0]=scheduled_task; CHECK(na_schedule_batch(rt,&scheduled,&scheduled_result)==NA_OK && scheduled_result.items[0].status==NA_OK); CHECK(na_scheduler_close(rt,host)==NA_OK);
    na_perception_config pc={sizeof(pc),32,32,4,0,0,0,0,1000000000,5000000}; CHECK(na_perception_open(rt,host,&pc)==NA_OK);
    na_perception_frame pf={0}; pf.struct_size=sizeof(pf); pf.kind=NA_SEMANTIC_FRAME; pf.permissions=1; pf.sequence=1; pf.observation=response.observation; pf.observation.sequence=3; na_monotonic_ns(&pf.sampled_monotonic_ns); pf.observation.sampled_monotonic_ns=pf.sampled_monotonic_ns; strcpy(pf.source,"C-host");
    na_handle frame=0; CHECK(na_perception_publish(rt,agent,&pf,NULL,0,&frame)==NA_OK);
    na_perception_view pv={0}; pv.struct_size=sizeof(pv); CHECK(na_perception_acquire(rt,agent,frame,&pv)==NA_OK); CHECK(na_perception_release(rt,frame)==NA_OK);
    uint32_t copied=99; CHECK(na_perception_read(rt,pv.lease,0,NULL,0,&copied)==NA_OK && copied==0);
    na_perception_output po={0}; po.struct_size=sizeof(po); na_perception_completion pr={0}; pr.struct_size=sizeof(pr); CHECK(na_perception_complete(rt,pv.lease,&po,&pr)==NA_OK && pr.observation.sequence==3);
    na_perception_stats ps={0}; ps.struct_size=sizeof(ps); CHECK(na_perception_get_stats(rt,host,&ps)==NA_OK && ps.frames==0 && ps.leases==0 && ps.completed==1); CHECK(na_perception_close(rt,host)==NA_OK);
    na_host_event_data e={0}; e.struct_size=sizeof(e); e.type=NA_HOST_PAUSE; e.sequence=1; e.world_generation=3; CHECK(na_host_event(rt,host,&e)==0 && na_dispatch_begin(rt,agent,&request,&d)==NA_PAUSED);
    na_memory_config mc={0}; mc.struct_size=sizeof(mc); uint64_t stamp=0; na_monotonic_ns(&stamp);
    snprintf(mc.directory,sizeof(mc.directory),"memory-c-%llu",(unsigned long long)stamp);
    na_status memory_code=na_memory_open(rt,host,&mc);
    if(memory_code!=NA_UNSUPPORTED) {
        CHECK(memory_code==NA_OK);
        na_memory_identity mi={sizeof(mi),0,100,200}; CHECK(na_memory_bind(rt,agent,&mi)==NA_OK);
        na_memory_update mu={0}; mu.struct_size=sizeof(mu); mu.scope=1; mu.tier=2; mu.value_size=1024; strcpy(mu.key,"c-note"); mu.data[0]=42;
        na_memory_receipt mr={0}; mr.struct_size=sizeof(mr); CHECK(na_memory_put(rt,agent,&mu,&mr)==NA_OK && mr.version==1);
        na_memory_query mq={0}; mq.struct_size=sizeof(mq); mq.scope=1; strcpy(mq.key,"c-note");
        na_memory_value mv={0}; mv.struct_size=sizeof(mv); CHECK(na_memory_get(rt,agent,&mq,&mv)==NA_OK && mv.durable && mv.data[0]==42);
        CHECK(na_memory_flush(rt,host)==NA_OK && na_memory_checkpoint(rt,host)==NA_OK);
        na_memory_stats_data ms={0}; ms.struct_size=sizeof(ms); CHECK(na_memory_stats(rt,host,&ms)==NA_OK && ms.journal_bytes==32);
        CHECK(na_memory_close(rt,host)==NA_OK); puts("C memory ABI: eight operations, durable value and checkpoint passed");
    }
    CHECK(na_agent_unbind(rt,agent)==0 && na_session_destroy(rt,session)==0 && na_host_detach(rt,host)==0 && na_runtime_destroy(rt)==0);
    puts("C lifecycle ABI: all 13 operations and active lease destruction boundary passed"); return 0;
}
int main(void) {
    uint32_t major=0, minor=0, required=0, active=0;
    char version[32], tiny[1]={'x'};
    na_handle runtime=0, other=0, agent=0, fresh=0;
    na_runtime_config config={sizeof(config),1,0,1};
    na_runtime_info info={sizeof(info),0,0};
    na_protocol_version protocol={1,0,0,0};
    CHECK(na_abi_version(&major,&minor)==NA_OK && major==1 && minor==NA_ABI_MINOR);
    CHECK(na_abi_version(0,&minor)==NA_INVALID_ARGUMENT);
    CHECK(na_get_version(0,0,&required)==NA_BUFFER_TOO_SMALL && required>1);
    CHECK(na_get_version(tiny,1,&required)==NA_BUFFER_TOO_SMALL && tiny[0]==0);
    CHECK(na_get_version(version,sizeof(version),&required)==NA_OK);
    CHECK(na_get_version(0,10,&required)==NA_INVALID_ARGUMENT);
    CHECK(na_runtime_create(0,&runtime)==NA_INVALID_ARGUMENT && runtime==0);
    config.struct_size=1; CHECK(na_runtime_create(&config,&runtime)==NA_INVALID_ARGUMENT);
    config.struct_size=sizeof(config); config.abi_major=2;
    CHECK(na_runtime_create(&config,&runtime)==NA_UNSUPPORTED_VERSION);
    config.abi_major=1; config.max_agents=0;
    CHECK(na_runtime_create(&config,&runtime)==NA_INVALID_ARGUMENT);
    config.max_agents=1;
    CHECK(na_runtime_create(&config,&runtime)==NA_OK);
    CHECK(na_runtime_create(&config,&other)==NA_OK && other!=runtime);
    CHECK(na_runtime_get_info(runtime,&info)==NA_OK && info.capacity==1);
    CHECK(na_agent_reserve(runtime,&agent)==NA_OK);
    CHECK(na_agent_reserve(runtime,&fresh)==NA_CAPACITY_EXCEEDED && fresh==0);
    CHECK(na_agent_release(other,agent)==NA_INVALID_HANDLE);
    CHECK(na_agent_is_active(runtime,agent,&active)==NA_OK && active==1);
    CHECK(na_agent_release(runtime,agent)==NA_OK);
    CHECK(na_agent_release(runtime,agent)==NA_INVALID_HANDLE);
    CHECK(na_agent_reserve(runtime,&fresh)==NA_OK && fresh!=agent);
    CHECK(na_runtime_destroy(runtime)==NA_OK);
    CHECK(na_agent_is_active(runtime,fresh,&active)==NA_INVALID_HANDLE && active==0);
    CHECK(na_runtime_destroy(runtime)==NA_INVALID_HANDLE);
    CHECK(na_runtime_destroy(other)==NA_OK);
    CHECK(na_validate_protocol(&protocol)==NA_OK);
    protocol.major=2; CHECK(na_validate_protocol(&protocol)==NA_UNSUPPORTED_VERSION);
    CHECK(na_validate_action(0,0,0)==NA_INVALID_ARGUMENT);
    CHECK(na_validate_observation(0,0,1)==NA_INVALID_ARGUMENT);
    CHECK(lifecycle_c_path()==0);
    printf("C ABI %s: layout, buffers, versions, capacity and lifetime passed\n",version);
    return 0;
}
