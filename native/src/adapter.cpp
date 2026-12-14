#include "native_agent/adapter.h"
#include "native_agent/contracts.hpp"
#include "adapter_internal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
namespace {
bool text(const char* value, std::size_t size, bool required=true) {
    const auto end=static_cast<const char*>(std::memchr(value,0,size));
    return end && (!required || end!=value);
}
bool name(const char* value, bool required=true) {
    if(!text(value,NA_NAME_BYTES,required)) return false;
    for(auto p=value;*p;++p) if(!((*p>='a' && *p<='z') || (*p>='A' && *p<='Z') || (*p>='0' && *p<='9') || *p=='_' || *p=='.' || *p=='-')) return false;
    return true;
}
bool mask(std::uint32_t value) { return value && !(value&~15u); }
na_status structure(const na_adapter_manifest& m) {
    if(m.struct_size<sizeof(m)) return NA_INVALID_ARGUMENT;
    if(m.schema_major!=1 || m.schema_minor!=0) return NA_UNSUPPORTED_VERSION;
    if(m.mapping_count>NA_ADAPTER_MAX_MAPPINGS || m.observation_count>NA_MAX_PARAMETERS || m.requirement_count>NA_ADAPTER_MAX_REQUIREMENTS || !mask(m.directions) || !mask(m.granted_permissions) || m.features&~127u || m.reserved || m.transport_kind<1 || m.transport_kind>2 || m.observation_thread>NA_HOST_MAIN_THREAD || !m.max_observation_age_ns || !std::isfinite(m.coordinate_scale) || m.coordinate_scale<=0 || !name(m.adapter_id) || !name(m.host_protocol) || !text(m.game_build,NA_NAME_BYTES) || !name(m.observe_command,false) || !name(m.coordinate_frame)) return NA_INVALID_ARGUMENT;
    for(std::uint32_t i=0;i<m.mapping_count;++i) {
        const auto& map=m.mappings[i];
        if(na_validate_capability(&map.capability)!=NA_OK || !name(map.execute_command) || !name(map.query_command,false) || !name(map.cancel_command,false) || !mask(map.directions) || (map.directions&~m.directions) || map.reserved || (map.capability.required_permissions&~m.granted_permissions)) return NA_INVALID_ARGUMENT;
        if(map.capability.supports_query ? (!(m.features&NA_HOST_QUERY) || !map.query_command[0]) : map.query_command[0]!=0) return NA_INVALID_ARGUMENT;
        if(map.cancel_command[0] && !(m.features&NA_HOST_CANCEL)) return NA_INVALID_ARGUMENT;
        if(map.capability.idempotency==NA_IDEMPOTENT && !(m.features&NA_HOST_IDEMPOTENT)) return NA_INVALID_ARGUMENT;
        for(std::uint32_t j=0;j<i;++j) if(std::strcmp(map.capability.name,m.mappings[j].capability.name)==0) return NA_INVALID_ARGUMENT;
        for(std::uint32_t j=0;j<map.capability.parameter_count;++j) {
            if(!name(map.argument_names[j])) return NA_INVALID_ARGUMENT;
            for(std::uint32_t k=0;k<j;++k) if(std::strcmp(map.argument_names[j],map.argument_names[k])==0) return NA_INVALID_ARGUMENT;
        }
    }
    for(std::uint32_t i=0;i<m.observation_count;++i) {
        const auto& o=m.observations[i];
        if(!name(o.source) || !name(o.target) || o.kind<NA_BOOL || o.kind>NA_ENTITY || !mask(o.permissions) || (o.permissions&~m.granted_permissions) || o.required>1 || o.reserved) return NA_INVALID_ARGUMENT;
        for(std::uint32_t j=0;j<i;++j) if(std::strcmp(o.source,m.observations[j].source)==0 || std::strcmp(o.target,m.observations[j].target)==0) return NA_INVALID_ARGUMENT;
    }
    for(std::uint32_t i=0;i<m.requirement_count;++i) {
        const auto& r=m.requirements[i];
        if(!name(r.capability) || !mask(r.directions) || (r.directions&~m.directions) || r.reserved) return NA_INVALID_ARGUMENT;
        for(std::uint32_t j=0;j<i;++j) if(std::strcmp(r.capability,m.requirements[j].capability)==0) return NA_INVALID_ARGUMENT;
    }
    return NA_OK;
}
const na_command_mapping* find(const na_adapter_manifest& m,const char* capability) {
    if(!name(capability)) return nullptr;
    for(std::uint32_t i=0;i<m.mapping_count;++i) if(std::strcmp(capability,m.mappings[i].capability.name)==0) return &m.mappings[i];
    return nullptr;
}
void gap(na_adapter_report& report,std::uint32_t code,std::uint32_t directions,const char* capability,const char* remediation) {
    if(report.gap_count==NA_ADAPTER_MAX_GAPS) { ++report.omitted_count; return; }
    auto& g=report.gaps[report.gap_count++]; g.code=code; g.directions=directions;
    std::strncpy(g.capability,capability,sizeof(g.capability)-1); std::strncpy(g.remediation,remediation,sizeof(g.remediation)-1);
}
bool equal(const na_identity& a,const na_identity& b) { return a.host_id==b.host_id && a.instance_id==b.instance_id && a.world_generation==b.world_generation && a.session_id==b.session_id && a.agent_id==b.agent_id; }
na_status context(const na_adapter_manifest& m,const na_validation_context& c) {
    if(c.struct_size<sizeof(c) || c.live_entity_count>NA_MAX_ENTITIES || !mask(c.granted_permissions) || !c.identity.host_id || !c.identity.instance_id || !c.identity.world_generation || !c.identity.session_id || !c.identity.agent_id || c.agent_alive>1) return NA_INVALID_ARGUMENT;
    if(c.identity.host_id!=m.host_id || c.identity.instance_id!=m.instance_id || c.identity.world_generation!=m.world_generation) return NA_STALE_WORLD;
    if(!c.agent_alive) return NA_INVALID_HANDLE;
    if(c.granted_permissions&~m.granted_permissions) return NA_PERMISSION_DENIED;
    return NA_OK;
}
bool scale(na_value& value,double factor) {
    if(value.kind!=NA_VECTOR3) return true;
    value.vector.x*=factor; value.vector.y*=factor; value.vector.z*=factor;
    return std::isfinite(value.vector.x) && std::isfinite(value.vector.y) && std::isfinite(value.vector.z);
}
na_value canonical(const na_value& input) {
    na_value out{}; out.kind=input.kind; out.reserved=input.reserved;
    switch(input.kind) {
    case NA_BOOL: case NA_INT: out.integer=input.integer; break;
    case NA_REAL: out.real=input.real; break;
    case NA_VECTOR3: out.vector=input.vector; break;
    case NA_ENTITY: out.entity=input.entity; break;
    case NA_TEXT: {
        const auto end=static_cast<const char*>(std::memchr(input.text,0,sizeof(input.text)));
        std::memcpy(out.text,input.text,end?static_cast<std::size_t>(end-input.text):sizeof(input.text)); break;
    }
    default: break;
    }
    return out;
}
}
extern "C" {
na_status NA_CALL na_adapter_preflight(const na_adapter_manifest* m,uint32_t directions,na_adapter_report* out) noexcept {
    if(!out || out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    if(!m || directions&~15u) return NA_INVALID_ARGUMENT;
    auto status=structure(*m);
    if(status!=NA_OK) { gap(*out,NA_GAP_MANIFEST,directions,"","Fix manifest schema, counts, names, permissions or mapping consistency."); return status; }
    if(!m->host_id || !m->instance_id || !m->world_generation) gap(*out,NA_GAP_IDENTITY,directions,"","Discover host, Build, instance and world generation before connecting.");
    if(!(m->features&NA_HOST_OBSERVE) || !m->observe_command[0] || !m->observation_count) gap(*out,NA_GAP_OBSERVATION,directions,"","Map an observable query and at least one typed observation field.");
    if(!(m->features&(NA_HOST_RESULTS|NA_HOST_QUERY))) gap(*out,NA_GAP_FEEDBACK,directions,"","Provide confirmed action results or a reliable query/reconciliation command.");
    if(directions&~m->directions) gap(*out,NA_GAP_DIRECTION,directions&~m->directions,"","Select a supported direction or extend the adapter capability manifest.");
    for(std::uint32_t d=1;d<=8;d<<=1) if(directions&d) {
        bool declared=false;
        for(std::uint32_t i=0;i<m->requirement_count;++i) if(m->requirements[i].directions&d) {
            declared=true; const auto* map=find(*m,m->requirements[i].capability);
            if(!map || !(map->directions&d)) gap(*out,NA_GAP_CAPABILITY,d,m->requirements[i].capability,"Register this direction's required capability and command/parameter mapping.");
        }
        if(!declared) gap(*out,NA_GAP_DIRECTION,d,"","Declare at least one task-required capability for this direction.");
    }
    for(std::uint32_t i=0;i<m->mapping_count;++i) if((!directions || (m->mappings[i].directions&directions)) && !(m->features&NA_HOST_RESULTS) && !m->mappings[i].capability.supports_query)
        gap(*out,NA_GAP_FEEDBACK,directions,m->mappings[i].capability.name,"Add confirmed results or a query mapping for this capability; never blindly retry.");
    out->ready=out->gap_count==0;
    return out->ready?NA_OK:NA_UNSUPPORTED;
}
na_status NA_CALL na_adapter_add_mapping(na_adapter_manifest* m,const na_command_mapping* mapping) noexcept {
    if(!m || !mapping) return NA_INVALID_ARGUMENT;
    auto status=structure(*m); if(status!=NA_OK) return status;
    if(m->mapping_count==NA_ADAPTER_MAX_MAPPINGS) return NA_CAPACITY_EXCEEDED;
    auto copy=*m; copy.mappings[copy.mapping_count++]=*mapping;
    status=structure(copy); if(status==NA_OK) *m=copy;
    return status;
}
}
namespace {
na_status prepare_impl(const na_adapter_manifest* m,const na_adapter_request* r,const na_validation_context* c,na_command_packet* out,bool registered) noexcept {
    if(!out || out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    if(!m || !r || !c || r->struct_size<sizeof(*r) || r->reserved || r->operation<1 || r->operation>4 || !r->request_id || !mask(r->direction) || (r->direction&(r->direction-1))) return NA_INVALID_ARGUMENT;
    na_status status=NA_OK;
    if(!registered) {
        na_adapter_report report{}; report.struct_size=sizeof(report);
        status=na_adapter_preflight(m,r->direction,&report); if(status!=NA_OK) return status;
    }
    status=context(*m,*c); if(status!=NA_OK) return status;
    if(r->deadline_monotonic_ns<=c->now_monotonic_ns) return NA_DEADLINE_EXCEEDED;
    out->operation=r->operation; out->identity=c->identity; out->request_id=r->request_id; out->deadline_monotonic_ns=r->deadline_monotonic_ns;
    std::strcpy(out->adapter_id,m->adapter_id);
    if(r->operation==NA_ADAPTER_OBSERVE) { std::strcpy(out->command,m->observe_command); out->execution_thread=m->observation_thread; return NA_OK; }
    const auto* map=find(*m,r->action.capability);
    if(!map || !(map->directions&r->direction)) return NA_UNKNOWN_CAPABILITY;
    if(!equal(r->action.identity,c->identity)) return NA_STALE_WORLD;
    if(!r->action.action_id) return NA_INVALID_ARGUMENT;
    if((map->capability.required_permissions&c->granted_permissions)!=map->capability.required_permissions) return NA_PERMISSION_DENIED;
    out->action_id=r->action.action_id; out->execution_thread=map->capability.execution_thread;
    std::strcpy(out->capability,map->capability.name);
    if(r->operation==NA_ADAPTER_QUERY || r->operation==NA_ADAPTER_CANCEL) {
        const auto* command=r->operation==NA_ADAPTER_QUERY?map->query_command:map->cancel_command;
        if(!command[0]) return NA_UNSUPPORTED;
        std::strcpy(out->command,command); return NA_OK;
    }
    status=native_agent::detail::validate_known_action(r->action,map->capability,*c); if(status!=NA_OK) return status;
    out->deadline_monotonic_ns=std::min(r->deadline_monotonic_ns,r->action.deadline_monotonic_ns);
    std::strcpy(out->command,map->execute_command); out->parameter_count=r->action.parameter_count;
    for(std::uint32_t i=0;i<r->action.parameter_count;++i) {
        out->parameters[i].value=canonical(r->action.parameters[i].value);
        for(std::uint32_t j=0;j<map->capability.parameter_count;++j) if(std::strcmp(r->action.parameters[i].name,map->capability.parameters[j].name)==0) std::strcpy(out->parameters[i].name,map->argument_names[j]);
        if(!scale(out->parameters[i].value,1.0/m->coordinate_scale)) return NA_INVALID_ARGUMENT;
    }
    return NA_OK;
}
na_status complete_impl(const na_adapter_manifest* m,const na_command_packet* p,const na_command_reply* reply,const na_validation_context* c,na_adapter_response* out,bool registered) noexcept {
    if(!out || out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out); out->state=NA_OUTCOME_UNKNOWN;
    if(!m || !p || !reply || !c || p->struct_size<sizeof(*p) || reply->struct_size<sizeof(*reply) || p->operation<1 || p->operation>4 || p->parameter_count>NA_MAX_PARAMETERS || !p->request_id || !name(p->adapter_id) || !name(p->command)) return NA_INVALID_ARGUMENT;
    out->action_id=p->action_id;
    auto status=registered?static_cast<na_status>(NA_OK):structure(*m); if(status!=NA_OK) return status;
    status=context(*m,*c); if(status!=NA_OK) return status;
    if(!equal(p->identity,c->identity) || std::strcmp(p->adapter_id,m->adapter_id)!=0) return NA_STALE_WORLD;
    if(p->operation==NA_ADAPTER_OBSERVE) {
        if(std::strcmp(p->command,m->observe_command)!=0 || p->action_id) return NA_INVALID_ARGUMENT;
    } else {
        const auto* map=find(*m,p->capability); if(!map) return NA_UNKNOWN_CAPABILITY;
        if((map->capability.required_permissions&c->granted_permissions)!=map->capability.required_permissions) return NA_PERMISSION_DENIED;
        const auto* command=p->operation==NA_ADAPTER_EXECUTE?map->execute_command:(p->operation==NA_ADAPTER_QUERY?map->query_command:map->cancel_command);
        if(!command[0] || std::strcmp(command,p->command)!=0 || !p->action_id) return NA_INVALID_ARGUMENT;
    }
    if(reply->transport_status>NA_OPERATION_CANCELLED) return NA_INVALID_ARGUMENT;
    if(reply->transport_status!=NA_OK) return reply->transport_status;
    if(!equal(reply->identity,p->identity)) return NA_STALE_WORLD;
    if(reply->request_id!=p->request_id || reply->action_id!=p->action_id || reply->confirmed>1 || reply->reserved || reply->value_count>NA_MAX_PARAMETERS || reply->state<NA_ACCEPTED || reply->state>NA_OUTCOME_UNKNOWN) return NA_INVALID_ARGUMENT;
    if(!reply->confirmed) return reply->state==NA_OUTCOME_UNKNOWN?static_cast<na_status>(NA_OK):static_cast<na_status>(NA_INVALID_ARGUMENT);
    if(p->operation!=NA_ADAPTER_OBSERVE) {
        out->state=reply->state;
        out->outcome_known=(reply->state==NA_SUCCEEDED || reply->state==NA_FAILED || reply->state==NA_CANCELLED)?1u:0u;
        return NA_OK;
    }
    if(reply->state!=NA_SUCCEEDED) return NA_INVALID_ARGUMENT;
    na_observation obs{}; obs.struct_size=sizeof(obs); obs.protocol={1,0,0,0}; obs.identity=reply->identity;
    obs.sequence=reply->sequence; obs.host_tick=reply->host_tick; obs.simulation_ns=reply->simulation_ns; obs.sampled_monotonic_ns=reply->sampled_monotonic_ns; obs.wall_utc_ms=reply->wall_utc_ms;
    for(std::uint32_t i=0;i<reply->value_count;++i) {
        if(!name(reply->values[i].name)) return NA_INVALID_ARGUMENT;
        for(std::uint32_t j=0;j<i;++j) if(std::strcmp(reply->values[i].name,reply->values[j].name)==0) return NA_INVALID_ARGUMENT;
    }
    for(std::uint32_t i=0;i<m->observation_count;++i) {
        const auto& map=m->observations[i]; if(map.permissions&~c->granted_permissions) continue;
        const na_parameter* value=nullptr;
        for(std::uint32_t j=0;j<reply->value_count;++j) if(std::strcmp(map.source,reply->values[j].name)==0) value=&reply->values[j];
        if(!value) { if(map.required) return NA_INVALID_ARGUMENT; continue; }
        if(value->value.kind!=map.kind) return NA_INVALID_ARGUMENT;
        auto& target=obs.state[obs.state_count++]; target.value=canonical(value->value); std::strcpy(target.name,map.target);
        if(!scale(target.value,m->coordinate_scale)) return NA_INVALID_ARGUMENT;
        obs.permissions|=map.permissions;
    }
    if(!obs.state_count) return NA_UNSUPPORTED;
    status=native_agent::detail::validate_mapped_observation(obs,*c,m->max_observation_age_ns); if(status!=NA_OK) return status;
    out->observation=obs; out->state=NA_SUCCEEDED; out->outcome_known=1; return NA_OK;
}
}
namespace native_agent::detail {
na_status adapter_prepare_registered(const na_adapter_manifest* m,const na_adapter_request* r,const na_validation_context* c,na_command_packet* out) noexcept { return prepare_impl(m,r,c,out,true); }
na_status adapter_complete_registered(const na_adapter_manifest* m,const na_command_packet* p,const na_command_reply* r,const na_validation_context* c,na_adapter_response* out) noexcept { return complete_impl(m,p,r,c,out,true); }
}
extern "C" {
na_status NA_CALL na_adapter_prepare(const na_adapter_manifest* m,const na_adapter_request* r,const na_validation_context* c,na_command_packet* out) noexcept { return prepare_impl(m,r,c,out,false); }
na_status NA_CALL na_adapter_complete(const na_adapter_manifest* m,const na_command_packet* p,const na_command_reply* r,const na_validation_context* c,na_adapter_response* out) noexcept { return complete_impl(m,p,r,c,out,false); }
}
