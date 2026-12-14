#include "native_agent/recovery.h"
#include <stdio.h>
#include <string.h>
#include <windows.h>
#define CHECK(x) do {if(!(x)){fprintf(stderr,"C recovery failed line %d\n",__LINE__);return 1;}}while(0)
int main(void){
#ifdef NA_TEST_RECOVERY
    na_runtime_config rc={sizeof(rc),1,14,2};na_handle rt=0,host=0,session=0,agent=0,action_id=0,weights=0;
    na_host_config hc={0};hc.struct_size=sizeof(hc);hc.entity_count=1;hc.entities[0].entity_id=101;hc.entities[0].entity_generation=1;
    na_adapter_manifest* m=&hc.manifest;m->struct_size=sizeof(*m);m->schema_major=1;m->directions=2;m->features=67;m->granted_permissions=1;m->transport_kind=1;m->host_id=1;m->instance_id=2;m->world_generation=3;m->max_observation_age_ns=1000000000;m->coordinate_scale=1;
    strcpy(m->adapter_id,"c_recovery");strcpy(m->game_build,"native-c-1");strcpy(m->host_protocol,"NAP1");strcpy(m->observe_command,"inspect");strcpy(m->coordinate_frame,"non_spatial");
    m->mapping_count=1;m->mappings[0].capability.struct_size=sizeof(na_capability);m->mappings[0].capability.required_permissions=1;strcpy(m->mappings[0].capability.name,"act");strcpy(m->mappings[0].execute_command,"apply");m->mappings[0].directions=2;
    m->observation_count=1;strcpy(m->observations[0].source,"counter");strcpy(m->observations[0].target,"score");m->observations[0].kind=NA_INT;m->observations[0].permissions=1;m->observations[0].required=1;
    m->requirement_count=1;strcpy(m->requirements[0].capability,"act");m->requirements[0].directions=2;
    na_session_config sc={sizeof(sc),2,1,0,0};na_agent_binding ab={sizeof(ab),1,101,1};
    CHECK(na_runtime_create(&rc,&rt)==0&&na_host_attach(rt,&hc,&host)==0&&na_session_create(rt,host,&sc,&session)==0&&na_agent_bind(rt,session,&ab,&agent)==0);
    na_agent_info ai={0};ai.struct_size=sizeof(ai);CHECK(na_agent_get_info(rt,agent,&ai)==0);na_observation o={0};o.struct_size=sizeof(o);o.protocol.major=1;o.identity=ai.identity;o.permissions=1;o.sequence=1;CHECK(na_monotonic_ns(&o.sampled_monotonic_ns)==0&&na_agent_observe(rt,agent,&o)==0);
    na_action action={0};action.struct_size=sizeof(action);action.protocol.major=1;action.identity=ai.identity;action.action_id=1;action.observation_sequence=1;action.deadline_monotonic_ns=o.sampled_monotonic_ns+30000000000ULL;action.valid_until_tick=UINT64_MAX;strcpy(action.capability,"act");CHECK(na_action_submit(rt,agent,&action,&action_id)==0);
    na_recovery_config cfg={0};cfg.struct_size=sizeof(cfg);cfg.journal_bytes_max=4194304;cfg.action_limit=4;cfg.model_request_limit=3;cfg.cost_limit_micro_cny=1000;char cwd[380]={0};CHECK(GetCurrentDirectoryA(sizeof(cwd),cwd)>0);CHECK(snprintf(cfg.directory,sizeof(cfg.directory),"%s/c-recovery-%lu-%llu",cwd,(unsigned long)GetCurrentProcessId(),(unsigned long long)o.sampled_monotonic_ns)>0);
    na_recovery_info info={0};info.struct_size=sizeof(info);CHECK(na_recovery_open(rt,host,&cfg)==0&&na_recovery_commit(rt,host,0,0,&info)==0&&info.generation==1);
    na_recovery_charge charge={sizeof(charge),0,1,1,0,2,900};CHECK(na_recovery_charge_budget(rt,host,&charge,&info)==0&&info.cost_used_micro_cny==900);
    na_dispatch d={0};d.struct_size=sizeof(d);CHECK(na_recovery_prepare(rt,host,action_id,2,action.deadline_monotonic_ns,&d)==0);na_command_reply reply={0};reply.struct_size=sizeof(reply);reply.identity=d.packet.identity;reply.request_id=d.packet.request_id;reply.action_id=d.packet.action_id;reply.state=3;reply.confirmed=1;na_action_info result={0};result.struct_size=sizeof(result);CHECK(na_recovery_complete(rt,host,d.lease,&reply,&result)==0&&result.state==3);
    CHECK(na_recovery_checkpoint(rt,host)==0&&na_recovery_get_info(rt,host,&info)==0&&info.action_used==1&&na_recovery_close(rt,host)==0);
    CHECK(na_action_release(rt,action_id)==0&&na_session_destroy(rt,session)==0&&na_recovery_open(rt,host,&cfg)==0&&na_recovery_restore(rt,host,&weights,&info)==0&&weights==0);
    na_recovery_agent mapping={0};mapping.struct_size=sizeof(mapping);CHECK(na_recovery_get_agent(rt,host,0,&mapping)==0&&mapping.saved_agent==agent&&mapping.agent!=agent);CHECK(na_recovery_get_action(rt,host,0,&action_id)==0&&na_action_get(rt,action_id,&result)==0&&result.state==3);
    CHECK(na_recovery_close(rt,host)==0&&na_runtime_destroy(rt)==0);
    puts("C recovery: 11 positive operations, stable identity, confirmed action and durable budgets passed");
#else
    na_recovery_config cfg={0};CHECK(na_recovery_open(0,0,&cfg)==NA_UNSUPPORTED);
#endif
    return 0;
}
