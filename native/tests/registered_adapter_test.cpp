#include "lifecycle_fixture.hpp"
#include <cstring>
#include <iostream>
using namespace native_agent_c;
namespace {
unsigned checks=0;
void require(bool b) { ++checks; if(!b) throw std::runtime_error("registered adapter equivalence "+std::to_string(checks)); }
na_validation_context context(Lifecycle& life,na_handle host,na_handle agent) {
    const auto a=life.agent_info(agent); const auto h=life.host_info(host);
    na_validation_context c{}; c.struct_size=sizeof(c); c.identity=a.identity; c.host_tick=h.host_tick; c.simulation_ns=h.simulation_ns; na_monotonic_ns(&c.now_monotonic_ns);
    c.observation_sequence=a.observation_sequence; c.granted_permissions=a.permissions; c.agent_alive=1; c.live_entity_count=1; c.live_entities[0]=a.entity_id; return c;
}
}
int main() {
    try {
        Runtime runtime(8); Lifecycle life(runtime); const auto config=lifecycle_config(); const auto host=life.attach(config);
        const auto session=life.session(host,{sizeof(na_session_config),2,1,0,0}); const auto agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});
        life.observe(agent,lifecycle_observation(runtime.handle(),agent,1));
        for(unsigned kind=0;kind<9;++kind) {
            auto request=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,kind+1);
            if(kind==1) std::strcpy(request.action.capability,"missing.capability");
            if(kind==2) request.action.parameters[0].value.integer=99;
            if(kind==3) request.action.parameter_count=0;
            if(kind==4) request.action.parameters[0].value.kind=NA_REAL;
            if(kind==5) request.action.identity.world_generation=99;
            if(kind==6) ++request.action.observation_sequence;
            if(kind==7) { request.action.parameter_count=2; std::strcpy(request.action.parameters[1].name,"target"); request.action.parameters[1].value.kind=NA_ENTITY; request.action.parameters[1].value.entity=102; }
            if(kind==8) request.operation=NA_ADAPTER_OBSERVE;
            auto c=context(life,host,agent); na_command_packet raw{}; raw.struct_size=sizeof(raw); const auto direct=na_adapter_prepare(&config.manifest,&request,&c,&raw);
            na_dispatch bound{}; bound.struct_size=sizeof(bound); const auto registered=na_dispatch_begin(runtime.handle(),agent,&request,&bound);
            require(direct==registered);
            if(!registered) {
                require(std::memcmp(&raw,&bound.packet,sizeof(raw))==0);
                na_adapter_response out{}; out.struct_size=sizeof(out); na_dispatch_end(runtime.handle(),bound.lease,nullptr,&out);
            }
        }
        for(unsigned kind=0;kind<8;++kind) {
            auto request=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_OBSERVE,100+kind); na_dispatch bound{}; bound.struct_size=sizeof(bound); check(na_dispatch_begin(runtime.handle(),agent,&request,&bound));
            na_command_reply reply{}; reply.struct_size=sizeof(reply); reply.identity=bound.packet.identity; reply.request_id=request.request_id; reply.confirmed=1; reply.state=NA_SUCCEEDED; reply.sequence=life.agent_info(agent).observation_sequence+1;
            na_monotonic_ns(&reply.sampled_monotonic_ns); reply.value_count=2; std::strcpy(reply.values[0].name,"counter"); reply.values[0].value.kind=NA_INT; reply.values[0].value.integer=42;
            std::strcpy(reply.values[1].name,"point"); reply.values[1].value.kind=NA_VECTOR3; reply.values[1].value.vector={10,20,30};
            if(kind==1) ++reply.identity.world_generation;
            if(kind==2) ++reply.request_id;
            if(kind==3) reply.value_count=1;
            if(kind==4) reply.values[0].value.kind=NA_REAL;
            if(kind==5) std::memset(reply.values[0].name,'x',sizeof(reply.values[0].name));
            if(kind==6) reply.confirmed=2;
            if(kind==7) reply.transport_status=NA_OPERATION_CANCELLED+1;
            auto c=context(life,host,agent); na_adapter_response raw{},registered{}; raw.struct_size=sizeof(raw); registered.struct_size=sizeof(registered);
            const auto direct=na_adapter_complete(&config.manifest,&bound.packet,&reply,&c,&raw); const auto result=na_dispatch_end(runtime.handle(),bound.lease,&reply,&registered);
            require(direct==result); require(std::memcmp(&raw,&registered,sizeof(raw))==0);
        }
        auto changed=config; changed.manifest.mappings[0].capability.parameters[0].integer_max=-100;
        auto request=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,200); auto c=context(life,host,agent); na_command_packet raw{}; raw.struct_size=sizeof(raw);
        require(na_adapter_prepare(&changed.manifest,&request,&c,&raw)==NA_INVALID_ARGUMENT);
        na_dispatch bound{}; bound.struct_size=sizeof(bound); require(na_dispatch_begin(runtime.handle(),agent,&request,&bound)==NA_OK);
        na_adapter_response out{}; out.struct_size=sizeof(out); na_dispatch_end(runtime.handle(),bound.lease,nullptr,&out);
        life.close_session(session); life.detach(host);
        std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<"}\n"; return 0;
    } catch(const std::exception& e) { std::cout<<"{\"status\":\"failed\",\"checks\":"<<checks<<",\"error\":\""<<e.what()<<"\"}\n"; return 1; }
}
