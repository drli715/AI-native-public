#pragma once
#include "fixture.hpp"
#include "lifecycle.hpp"
#include <limits>
inline na_host_config lifecycle_config(std::uint64_t host=1,std::uint64_t instance=2,std::uint64_t world=3) {
    na_host_config c{}; c.struct_size=sizeof(c); c.entity_count=2; c.entities[0]={101,1}; c.entities[1]={102,2};
    auto& m=c.manifest; m.struct_size=sizeof(m); m.schema_major=1; m.directions=NA_GAMER_DIRECTION;
    m.features=NA_HOST_OBSERVE|NA_HOST_RESULTS|NA_HOST_QUERY|NA_HOST_LIFECYCLE; m.granted_permissions=15; m.transport_kind=1; m.observation_thread=NA_HOST_MAIN_THREAD;
    m.host_id=host; m.instance_id=instance; m.world_generation=world; m.max_observation_age_ns=1000000000; m.coordinate_scale=0.01;
    std::strcpy(m.adapter_id,"lifecycle_fixture"); std::strcpy(m.game_build,"stateful-native-host-2"); std::strcpy(m.host_protocol,"NAP1"); std::strcpy(m.observe_command,"inspect"); std::strcpy(m.coordinate_frame,"host_xyz_aligned");
    m.mapping_count=1; auto& mapping=m.mappings[0]; mapping.directions=NA_GAMER_DIRECTION;
    auto& cap=mapping.capability; cap.struct_size=sizeof(cap); std::strcpy(cap.name,"counter.change"); cap.required_permissions=NA_PLAYER; cap.supports_query=1; cap.execution_thread=NA_HOST_MAIN_THREAD; cap.parameter_count=2;
    std::strcpy(mapping.execute_command,"apply"); std::strcpy(mapping.query_command,"lookup");
    std::strcpy(cap.parameters[0].name,"delta"); cap.parameters[0].kind=NA_INT; cap.parameters[0].required=1; cap.parameters[0].integer_min=-10; cap.parameters[0].integer_max=10; std::strcpy(mapping.argument_names[0],"amount");
    std::strcpy(cap.parameters[1].name,"target"); cap.parameters[1].kind=NA_ENTITY; std::strcpy(mapping.argument_names[1],"target");
    m.observation_count=2;
    std::strcpy(m.observations[0].source,"counter"); std::strcpy(m.observations[0].target,"score"); m.observations[0].kind=NA_INT; m.observations[0].permissions=NA_PLAYER; m.observations[0].required=1;
    std::strcpy(m.observations[1].source,"point"); std::strcpy(m.observations[1].target,"position"); m.observations[1].kind=NA_VECTOR3; m.observations[1].permissions=NA_PLAYER; m.observations[1].required=1;
    m.requirement_count=1; std::strcpy(m.requirements[0].capability,"counter.change"); m.requirements[0].directions=NA_GAMER_DIRECTION;
    return c;
}
inline na_adapter_request lifecycle_request(na_handle runtime,na_handle agent,std::uint32_t operation,std::uint64_t id) {
    na_agent_info info{}; info.struct_size=sizeof(info); native_agent_c::check(na_agent_get_info(runtime,agent,&info));
    na_adapter_request r{}; r.struct_size=sizeof(r); r.operation=operation; r.direction=NA_GAMER_DIRECTION; r.request_id=id;
    std::uint64_t now=0; na_monotonic_ns(&now); r.deadline_monotonic_ns=now+30000000000ULL;
    auto& a=r.action; a.struct_size=sizeof(a); a.protocol={1,0,0,0}; a.identity=info.identity; a.action_id=id; a.observation_sequence=info.observation_sequence; a.deadline_monotonic_ns=r.deadline_monotonic_ns; a.valid_until_tick=std::numeric_limits<std::uint64_t>::max();
    std::strcpy(a.capability,"counter.change"); a.parameter_count=1; std::strcpy(a.parameters[0].name,"delta"); a.parameters[0].value.kind=NA_INT; a.parameters[0].value.integer=1;
    return r;
}
inline na_host_event_data lifecycle_event(std::uint32_t type,std::uint64_t sequence,std::uint64_t world) { na_host_event_data e{}; e.struct_size=sizeof(e); e.type=type; e.sequence=sequence; e.world_generation=world; return e; }
inline na_observation lifecycle_observation(na_handle runtime,na_handle agent,std::uint64_t sequence,std::uint64_t visible=0) {
    na_agent_info info{}; info.struct_size=sizeof(info); native_agent_c::check(na_agent_get_info(runtime,agent,&info));
    na_observation o{}; o.struct_size=sizeof(o); o.protocol={1,0,0,0}; o.identity=info.identity; o.sequence=sequence; o.permissions=NA_PLAYER; na_monotonic_ns(&o.sampled_monotonic_ns);
    if(visible) { o.state_count=1; std::strcpy(o.state[0].name,"focus"); o.state[0].value.kind=NA_ENTITY; o.state[0].value.entity=visible; }
    return o;
}
