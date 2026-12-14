#include "lifecycle.hpp"
#include "handles.hpp"
#include "adapter_internal.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>
namespace native_agent::detail {
namespace {
bool permissions(std::uint32_t value) { return value && !(value&~15u); }
bool direction(std::uint32_t value) { return permissions(value) && !(value&(value-1)); }
bool identity_equal(const na_identity& a,const na_identity& b) { return a.host_id==b.host_id && a.instance_id==b.instance_id && a.world_generation==b.world_generation && a.session_id==b.session_id && a.agent_id==b.agent_id; }
bool terminal(std::uint32_t state) { return state==NA_SUCCEEDED||state==NA_FAILED||state==NA_CANCELLED; }
// Compare semantic fields, never caller padding, trailing text, or unused value members.
na_action canonical_action(const na_action& a) {
    na_action b{}; b.struct_size=sizeof(b); b.parameter_count=a.parameter_count;
    b.protocol={a.protocol.major,a.protocol.minor,a.protocol.min_reader_minor,0}; b.identity=a.identity;
    b.action_id=a.action_id; b.observation_sequence=a.observation_sequence; b.deadline_monotonic_ns=a.deadline_monotonic_ns;
    b.valid_until_tick=a.valid_until_tick; b.priority=a.priority; std::strcpy(b.capability,a.capability);
    for(std::uint32_t i=0;i<a.parameter_count;++i) {
        auto& p=b.parameters[i]; const auto& src=a.parameters[i]; std::strcpy(p.name,src.name); p.value.kind=src.value.kind;
        switch(p.value.kind) {
        case NA_BOOL: case NA_INT:p.value.integer=src.value.integer;break;
        case NA_REAL:p.value.real=src.value.real==0?0:src.value.real;break;
        case NA_TEXT:std::strcpy(p.value.text,src.value.text);break;
        case NA_VECTOR3:p.value.vector={src.value.vector.x==0?0:src.value.vector.x,src.value.vector.y==0?0:src.value.vector.y,src.value.vector.z==0?0:src.value.vector.z};break;
        case NA_ENTITY:p.value.entity=src.value.entity;break;
        default:break;
        }
    }
    std::sort(b.parameters,b.parameters+b.parameter_count,[](const auto& x,const auto& y){ return std::strcmp(x.name,y.name)<0; });
    return b;
}
bool action_equal(const na_action& a,const na_action& b) {
    if(a.parameter_count!=b.parameter_count||a.protocol.major!=b.protocol.major||a.protocol.minor!=b.protocol.minor||a.protocol.min_reader_minor!=b.protocol.min_reader_minor||!identity_equal(a.identity,b.identity)||a.action_id!=b.action_id||a.observation_sequence!=b.observation_sequence||a.deadline_monotonic_ns!=b.deadline_monotonic_ns||a.valid_until_tick!=b.valid_until_tick||a.priority!=b.priority||std::strcmp(a.capability,b.capability)) return false;
    for(std::uint32_t i=0;i<a.parameter_count;++i) {
        const na_value* right=nullptr;
        for(std::uint32_t j=0;j<b.parameter_count;++j) if(!std::strcmp(a.parameters[i].name,b.parameters[j].name)) right=&b.parameters[j].value;
        if(!right) return false;
        // A repeated parameter name is not semantically the original set.
        for(std::uint32_t j=0;j<i;++j) if(!std::strcmp(a.parameters[i].name,a.parameters[j].name)) return false;
        const auto& left=a.parameters[i].value; if(left.kind!=right->kind) return false;
        switch(left.kind) {
        case NA_BOOL:case NA_INT:if(left.integer!=right->integer) return false;break;
        case NA_REAL:if(left.real!=right->real) return false;break;
        case NA_TEXT:if(std::strcmp(left.text,right->text)) return false;break;
        case NA_VECTOR3:if(left.vector.x!=right->vector.x||left.vector.y!=right->vector.y||left.vector.z!=right->vector.z) return false;break;
        case NA_ENTITY:if(left.entity!=right->entity) return false;break;
        default:return false;
        }
    }
    return true;
}
bool action_shape(const na_action& a) {
    if(a.struct_size<sizeof(a)||a.parameter_count>NA_MAX_PARAMETERS||a.reserved||a.protocol.reserved||!a.action_id||!std::memchr(a.capability,0,NA_NAME_BYTES)) return false;
    for(std::uint32_t i=0;i<a.parameter_count;++i) {
        const auto& p=a.parameters[i];
        if(!std::memchr(p.name,0,NA_NAME_BYTES)||p.value.kind<NA_BOOL||p.value.kind>NA_ENTITY||(p.value.kind==NA_TEXT&&!std::memchr(p.value.text,0,NA_TEXT_BYTES))) return false;
    }
    return true;
}
std::uint64_t fnv_snapshot_checksum(const na_action_snapshot& s) {
    const auto* bytes=reinterpret_cast<const unsigned char*>(&s); std::uint64_t hash=14695981039346656037ULL;
    constexpr std::uint64_t p=1099511628211ULL,p2=p*p,p4=p2*p2,p8=p4*p4;
    std::size_t i=0; const auto size=offsetof(na_action_snapshot,checksum);
    for(;i+8<=size;i+=8) {
        std::uint64_t word=0; std::memcpy(&word,bytes+i,8);
        if(!word) hash*=p8;
        else for(unsigned j=0;j<8;++j) { hash^=bytes[i+j]; hash*=p; }
    }
    for(;i<size;++i) { hash^=bytes[i]; hash*=p; }
    return hash;
}
}
struct Lifecycle::Impl {
    struct Host { na_handle handle=0; na_host_config config{}; std::thread::id owner; bool connected=true; std::uint64_t last_spawn=0,entity_barrier=0; na_host_event_data last_event{}; };
    struct Session { na_handle handle=0,host=0,identity=0; na_session_config config{}; };
    struct Agent { na_handle handle=0,session=0,resource=0,identity=0; na_agent_binding binding{}; std::uint64_t sequence=0,sampled=0,action_high_water=0; std::array<na_host_entity,NA_MAX_PARAMETERS+1> visible{}; std::uint32_t visible_count=0; std::array<na_handle,NA_ACTIONS_PER_AGENT> action_handles{}; };
    struct Lease { na_handle handle=0,action=0; na_dispatch data{}; std::thread::id owner; na_status invalid=0; std::uint64_t tick_limit=0,observation_sequence=0; };
    struct Action { na_action_info info{}; na_action request{}; na_command_packet prepared{}; std::uint32_t required_permissions=0; };
    explicit Impl(Runtime& value):runtime(value),agents(value.capacity()) {}
    Runtime& runtime;
    std::array<Host,NA_MAX_HOSTS> hosts{};
    std::array<Session,NA_MAX_SESSIONS> sessions{};
    std::vector<Agent> agents;
    std::array<Lease,NA_MAX_DISPATCHES> leases{};
    std::array<Action,NA_MAX_ACTIONS> actions{};
    std::array<na_handle,NA_MAX_ACTIONS> action_handles{};
    Host* host(na_handle handle) { for(auto& h:hosts) if(h.handle==handle && handle) return &h; return nullptr; }
    Session* session(na_handle handle) { for(auto& s:sessions) if(s.handle==handle && handle) return &s; return nullptr; }
    Agent* agent(na_handle handle,bool active=true) { for(auto& a:agents) if(a.handle==handle && handle) return (!active || runtime.is_agent_slot_active(a.resource))?&a:nullptr; return nullptr; }
    Lease* lease(na_handle handle) { for(auto& l:leases) if(l.handle==handle && handle) return &l; return nullptr; }
    Action* action(na_handle handle) { if(handle) for(std::size_t i=0;i<action_handles.size();++i) if(action_handles[i]==handle) return &actions[i]; return nullptr; }
    static bool owner(const Host& h) { return h.owner==std::this_thread::get_id(); }
    static na_host_entity* entity(Host& h,std::uint64_t id) { for(std::uint32_t i=0;i<h.config.entity_count;++i) if(h.config.entities[i].entity_id==id) return &h.config.entities[i]; return nullptr; }
    void invalidate_agent(na_handle agent_id,na_status reason) {
        for(auto& l:leases) if(l.handle && l.data.agent==agent_id && !l.invalid) l.invalid=reason;
        for(auto& a:actions) if(a.info.action&&a.info.agent==agent_id&&!a.info.validity_status) {
            a.info.validity_status=reason;
            if(!terminal(a.info.state)) { a.info.state=a.info.attempts?NA_OUTCOME_UNKNOWN:NA_FAILED; a.info.reconciliation_required=a.info.attempts?1u:0u; }
        }
    }
    void retire(Agent& a,na_status reason) {
        invalidate_agent(a.handle,reason);
        if(runtime.is_agent_slot_active(a.resource)) runtime.release_agent_slot(a.resource);
        a={};
    }
    void retire_session(Session& s,na_status reason) { for(auto& a:agents) if(a.handle && a.session==s.handle) retire(a,reason); s={}; }
    void retire_world(Host& h,na_status reason) {
        for(auto& s:sessions) if(s.handle && s.host==h.handle) retire_session(s,reason);
        for(auto& l:leases) if(l.handle && l.data.host==h.handle && !l.invalid) l.invalid=reason;
    }
    na_validation_context context(Host& h,Session& s,Agent& a,bool known_only) {
        na_validation_context c{}; c.struct_size=sizeof(c);
        c.identity={h.config.manifest.host_id,h.config.manifest.instance_id,h.config.manifest.world_generation,s.identity?s.identity:s.handle,a.identity?a.identity:a.handle};
        c.host_tick=h.config.host_tick; c.simulation_ns=h.config.simulation_ns; c.now_monotonic_ns=monotonic_time_ns(); c.observation_sequence=a.sequence; c.granted_permissions=a.binding.permissions;
        const auto* bound=entity(h,a.binding.entity_id);
        c.agent_alive=bound && bound->entity_generation==a.binding.entity_generation && runtime.is_agent_slot_active(a.resource);
        if(!known_only) { for(std::uint32_t i=0;i<h.config.entity_count;++i) c.live_entities[c.live_entity_count++]=h.config.entities[i].entity_id; }
        else for(std::uint32_t i=0;i<a.visible_count;++i) {
            const auto* live=entity(h,a.visible[i].entity_id);
            if(live && live->entity_generation==a.visible[i].entity_generation) c.live_entities[c.live_entity_count++]=live->entity_id;
        }
        return c;
    }
};
Lifecycle::Lifecycle(Runtime& runtime):impl_(std::make_unique<Impl>(runtime)) {}
Lifecycle::~Lifecycle() { for(auto& a:impl_->agents) if(a.handle) impl_->retire(a,NA_INVALID_HANDLE); }
bool Lifecycle::busy() const noexcept { for(const auto& l:impl_->leases) if(l.handle) return true; return false; }
std::size_t Lifecycle::storage_bytes() const noexcept { return sizeof(Impl)+impl_->agents.capacity()*sizeof(Impl::Agent); }
na_status Lifecycle::attach(const na_host_config& c,na_handle& result) {
    if(c.struct_size<sizeof(c) || c.entity_count>NA_MAX_ENTITIES || c.paused>1 || c.reserved) return NA_INVALID_ARGUMENT;
    na_adapter_report report{}; report.struct_size=sizeof(report); auto code=na_adapter_preflight(&c.manifest,0,&report); if(code) return code;
    if(!(c.manifest.features&NA_HOST_LIFECYCLE)) return NA_UNSUPPORTED;
    std::uint64_t highest=0;
    for(std::uint32_t i=0;i<c.entity_count;++i) {
        if(!c.entities[i].entity_id || !c.entities[i].entity_generation) return NA_INVALID_ARGUMENT;
        highest=std::max(highest,c.entities[i].entity_generation);
        for(std::uint32_t j=0;j<i;++j) if(c.entities[i].entity_id==c.entities[j].entity_id) return NA_CONFLICT;
    }
    for(const auto& h:impl_->hosts) if(h.handle && h.config.manifest.host_id==c.manifest.host_id && h.config.manifest.instance_id==c.manifest.instance_id) return NA_CONFLICT;
    for(auto& h:impl_->hosts) if(!h.handle) { h={}; h.handle=new_handle(HandleKind::host); h.config=c; h.owner=std::this_thread::get_id(); h.connected=true; h.last_spawn=highest; h.entity_barrier=monotonic_time_ns(); result=h.handle; return NA_OK; }
    return NA_CAPACITY_EXCEEDED;
}
na_status Lifecycle::detach(na_handle id) {
    auto* h=impl_->host(id); if(!h) return NA_INVALID_HANDLE; if(!Impl::owner(*h)) return NA_WRONG_THREAD;
    impl_->retire_world(*h,NA_DISCONNECTED); *h={}; return NA_OK;
}
na_status Lifecycle::host_info(na_handle id,na_host_info& out) {
    auto* h=impl_->host(id); if(!h) return NA_INVALID_HANDLE;
    out={}; out.struct_size=sizeof(out); out.paused=h->config.paused; out.connected=h->connected; out.owner_thread=Impl::owner(*h); out.entity_count=h->config.entity_count;
    const auto& m=h->config.manifest; out.host_id=m.host_id; out.instance_id=m.instance_id; out.world_generation=m.world_generation; out.host_tick=h->config.host_tick; out.simulation_ns=h->config.simulation_ns; out.last_event_sequence=h->last_event.sequence;
    for(const auto& s:impl_->sessions) if(s.handle && s.host==id) ++out.session_count;
    for(const auto& a:impl_->agents) if(a.handle) { const auto* s=impl_->session(a.session); if(s && s->host==id) ++out.agent_count; }
    for(const auto& l:impl_->leases) if(l.handle && l.data.host==id) ++out.active_dispatches;
    return NA_OK;
}
na_status Lifecycle::event(na_handle id,const na_host_event_data& event) {
    auto* h=impl_->host(id); if(!h) return NA_INVALID_HANDLE; if(!Impl::owner(*h)) return NA_WRONG_THREAD;
    if(event.struct_size<sizeof(event) || !event.sequence || event.reserved0 || event.reserved1 || event.type<NA_HOST_FRAME || event.type>NA_HOST_DISCONNECTED) return NA_INVALID_ARGUMENT;
    if(event.sequence==h->last_event.sequence) return std::memcmp(&event,&h->last_event,sizeof(event))==0?NA_OK:NA_CONFLICT;
    if(event.sequence<h->last_event.sequence) return NA_STALE_OBSERVATION;
    if(!h->connected) return NA_DISCONNECTED;
    if(event.type==NA_HOST_WORLD_CHANGED) {
        if(event.world_generation<=h->config.manifest.world_generation) return NA_STALE_WORLD;
        if(event.entity_id || event.entity_generation) return NA_INVALID_ARGUMENT;
        impl_->retire_world(*h,NA_STALE_WORLD); h->config.manifest.world_generation=event.world_generation; h->config.host_tick=event.host_tick; h->config.simulation_ns=event.simulation_ns;
        h->config.entity_count=0; for(auto& e:h->config.entities) e={}; h->last_spawn=0; h->entity_barrier=monotonic_time_ns();
    } else {
        if(event.world_generation!=h->config.manifest.world_generation) return NA_STALE_WORLD;
        if(event.type==NA_HOST_FRAME) {
            if(event.entity_id || event.entity_generation) return NA_INVALID_ARGUMENT;
            if(event.host_tick<h->config.host_tick || event.simulation_ns<h->config.simulation_ns) return NA_STALE_OBSERVATION;
            h->config.host_tick=event.host_tick; h->config.simulation_ns=event.simulation_ns;
        } else if(event.type==NA_HOST_ENTITY_ADDED || event.type==NA_HOST_ENTITY_DESTROYED) {
            if(!event.entity_id || !event.entity_generation || event.host_tick || event.simulation_ns) return NA_INVALID_ARGUMENT;
            auto* entity=Impl::entity(*h,event.entity_id);
            if(event.type==NA_HOST_ENTITY_ADDED) {
                if(entity) return NA_CONFLICT;
                if(event.entity_generation<=h->last_spawn) return NA_INVALID_HANDLE;
                if(h->config.entity_count==NA_MAX_ENTITIES) return NA_CAPACITY_EXCEEDED;
                h->config.entities[h->config.entity_count++]={event.entity_id,event.entity_generation}; h->last_spawn=event.entity_generation;
            } else {
                if(!entity || entity->entity_generation!=event.entity_generation) return NA_INVALID_HANDLE;
                for(auto& a:impl_->agents) if(a.handle && a.binding.entity_id==event.entity_id) {
                    const auto* s=impl_->session(a.session); if(s && s->host==id) impl_->retire(a,NA_INVALID_HANDLE);
                }
                for(auto& l:impl_->leases) if(l.handle && l.data.host==id && !l.invalid) for(std::uint32_t i=0;i<l.data.packet.parameter_count;++i)
                    if(l.data.packet.parameters[i].value.kind==NA_ENTITY && l.data.packet.parameters[i].value.entity==event.entity_id) l.invalid=NA_INVALID_HANDLE;
                *entity=h->config.entities[--h->config.entity_count]; h->config.entities[h->config.entity_count]={};
            }
            h->entity_barrier=monotonic_time_ns();
        } else {
            if(event.host_tick || event.simulation_ns || event.entity_id || event.entity_generation) return NA_INVALID_ARGUMENT;
            if(event.type==NA_HOST_PAUSE) h->config.paused=1;
            else if(event.type==NA_HOST_RESUME) h->config.paused=0;
            else { h->connected=false; impl_->retire_world(*h,NA_DISCONNECTED); }
        }
    }
    h->last_event=event; return NA_OK;
}
na_status Lifecycle::session_create(na_handle id,const na_session_config& c,na_handle& result) {
    auto* h=impl_->host(id); if(!h) return NA_INVALID_HANDLE; if(!Impl::owner(*h)) return NA_WRONG_THREAD; if(!h->connected) return NA_DISCONNECTED;
    if(c.struct_size<sizeof(c) || c.reserved || !direction(c.direction) || !permissions(c.permissions)) return NA_INVALID_ARGUMENT;
    if(c.permissions&~h->config.manifest.granted_permissions) return NA_PERMISSION_DENIED;
    na_adapter_report report{}; report.struct_size=sizeof(report); auto status=na_adapter_preflight(&h->config.manifest,c.direction,&report); if(status) return status;
    bool observes=false;
    for(std::uint32_t i=0;i<h->config.manifest.observation_count;++i) if(!(h->config.manifest.observations[i].permissions&~c.permissions)) observes=true;
    if(!observes) return NA_PERMISSION_DENIED;
    for(std::uint32_t i=0;i<h->config.manifest.requirement_count;++i) if(h->config.manifest.requirements[i].directions&c.direction)
        for(std::uint32_t j=0;j<h->config.manifest.mapping_count;++j) if(std::strcmp(h->config.manifest.requirements[i].capability,h->config.manifest.mappings[j].capability.name)==0 && (h->config.manifest.mappings[j].capability.required_permissions&~c.permissions)) return NA_PERMISSION_DENIED;
    for(auto& s:impl_->sessions) if(!s.handle) { s={}; s.handle=new_handle(HandleKind::session); s.host=id; s.config=c; result=s.handle; return NA_OK; }
    return NA_CAPACITY_EXCEEDED;
}
na_status Lifecycle::session_destroy(na_handle id) {
    auto* s=impl_->session(id); if(!s) return NA_INVALID_HANDLE; auto* h=impl_->host(s->host); if(!h) return NA_INVALID_HANDLE;
    if(!Impl::owner(*h)) return NA_WRONG_THREAD;
    impl_->retire_session(*s,NA_INVALID_HANDLE); return NA_OK;
}
na_status Lifecycle::agent_bind(na_handle id,const na_agent_binding& b,na_handle& result) {
    auto* s=impl_->session(id); if(!s) return NA_INVALID_HANDLE; auto* h=impl_->host(s->host); if(!h) return NA_INVALID_HANDLE;
    if(!Impl::owner(*h)) return NA_WRONG_THREAD;
    if(!h->connected) return NA_DISCONNECTED;
    if(b.struct_size<sizeof(b) || !permissions(b.permissions) || !b.entity_id || !b.entity_generation) return NA_INVALID_ARGUMENT;
    if(b.permissions&~s->config.permissions) return NA_PERMISSION_DENIED;
    const auto* e=Impl::entity(*h,b.entity_id); if(!e || e->entity_generation!=b.entity_generation) return NA_INVALID_HANDLE;
    for(const auto& a:impl_->agents) if(a.handle && a.binding.entity_id==b.entity_id) { const auto* other=impl_->session(a.session); if(other && other->host==h->handle) return NA_CONFLICT; }
    for(auto& a:impl_->agents) if(!a.handle) {
        const auto token=new_handle(HandleKind::agent); const auto slot=impl_->runtime.reserve_agent_slot();
        a={}; a.handle=token; a.resource=slot; a.session=id; a.binding=b; a.visible[0]=*e; a.visible_count=1; result=a.handle; return NA_OK;
    }
    return NA_CAPACITY_EXCEEDED;
}
na_status Lifecycle::agent_unbind(na_handle id) {
    auto* a=impl_->agent(id,false); if(!a) return NA_INVALID_HANDLE; const auto* s=impl_->session(a->session); if(!s) return NA_INVALID_HANDLE; auto* h=impl_->host(s->host); if(!h) return NA_INVALID_HANDLE;
    if(!Impl::owner(*h)) return NA_WRONG_THREAD;
    impl_->retire(*a,NA_INVALID_HANDLE); return NA_OK;
}
na_status Lifecycle::agent_info(na_handle id,na_agent_info& out) {
    auto* a=impl_->agent(id); if(!a) return NA_INVALID_HANDLE; auto* s=impl_->session(a->session); if(!s) return NA_INVALID_HANDLE; auto* h=impl_->host(s->host); if(!h) return NA_INVALID_HANDLE;
    const auto* bound=Impl::entity(*h,a->binding.entity_id);
    if(!bound||bound->entity_generation!=a->binding.entity_generation) return NA_INVALID_HANDLE;
    // agent() already checked the live resource slot. This identity snapshot
    // needs neither a clock read nor the full visible-entity validation POD.
    out={}; out.struct_size=sizeof(out); out.permissions=a->binding.permissions; out.paused=h->config.paused; out.owner_thread=Impl::owner(*h); out.host=h->handle; out.session=s->handle; out.agent=a->handle; out.entity_id=a->binding.entity_id; out.entity_generation=a->binding.entity_generation; out.identity={h->config.manifest.host_id,h->config.manifest.instance_id,h->config.manifest.world_generation,s->identity?s->identity:s->handle,a->identity?a->identity:a->handle}; out.observation_sequence=a->sequence; out.last_sampled_monotonic_ns=a->sampled; return NA_OK;
}
na_status Lifecycle::debug_list(na_handle host,std::uint32_t index,na_handle& out) {
    if(!impl_->host(host))return NA_INVALID_HANDLE;
    for(const auto& a:impl_->agents)if(a.handle){na_agent_info info{};if(!agent_info(a.handle,info)&&info.host==host){if(!index--){out=a.handle;return NA_OK;}}}
    return NA_NOT_FOUND;
}
void Lifecycle::debug_actions(na_handle agent,na_debug_agent_state& out) {
    const Impl::Action* selected=nullptr;
    for(const auto& a:impl_->actions)if(a.info.action&&a.info.agent==agent){
        if(!terminal(a.info.state))++out.active_actions;
        if(!selected||(!terminal(a.info.state)&&terminal(selected->info.state))||(terminal(a.info.state)==terminal(selected->info.state)&&a.info.action>selected->info.action))selected=&a;
    }
    if(selected){const auto& a=selected->info;out.available|=NA_DEBUG_ACTION;out.action=a.action;out.action_id=a.action_id;out.action_state=a.state;if(!terminal(a.state))out.wait_flags|=NA_WAIT_HOST;if(a.reconciliation_required)out.wait_flags|=NA_WAIT_RECONCILE;}
}
na_status Lifecycle::memory_context(na_handle id,na_agent_info& out,std::uint32_t& direction,std::uint64_t& team) {
    const auto status=agent_info(id,out); if(status) return status;
    auto* s=impl_->session(out.session); auto* h=impl_->host(out.host);
    if(!s || !h) return NA_INVALID_HANDLE;
    if(!h->connected) return NA_DISCONNECTED;
    direction=s->config.direction; team=s->config.team_id; return NA_OK;
}
na_status Lifecycle::perception_context(na_handle id,na_agent_info& info,na_validation_context& out,std::uint64_t& max_age) {
    std::uint32_t direction=0; std::uint64_t team=0;
    const auto rc=memory_context(id,info,direction,team); if(rc) return rc;
    auto* a=impl_->agent(id); auto* s=impl_->session(info.session); auto* h=impl_->host(info.host);
    out=impl_->context(*h,*s,*a,false); max_age=h->config.manifest.max_observation_age_ns; return NA_OK;
}
na_status Lifecycle::observe(na_handle id,const na_observation& observation,bool validated) {
    auto* a=impl_->agent(id,!validated); if(!a) return NA_INVALID_HANDLE; auto* s=impl_->session(a->session); if(!s) return NA_INVALID_HANDLE; auto* h=impl_->host(s->host); if(!h) return NA_INVALID_HANDLE;
    if(!h->connected) return NA_DISCONNECTED;
    if(!validated) { auto c=impl_->context(*h,*s,*a,false); const auto code=na_validate_observation(&observation,&c,h->config.manifest.max_observation_age_ns); if(code) return code; }
    else if(monotonic_time_ns()-observation.sampled_monotonic_ns>h->config.manifest.max_observation_age_ns) return NA_STALE_OBSERVATION;
    if(observation.sequence<=a->sequence || observation.sampled_monotonic_ns<a->sampled || observation.sampled_monotonic_ns<=h->entity_barrier) return NA_STALE_OBSERVATION;
    a->sequence=observation.sequence; a->sampled=observation.sampled_monotonic_ns; a->visible_count=1; a->visible[0]={a->binding.entity_id,a->binding.entity_generation};
    for(std::uint32_t i=0;i<observation.state_count;++i) if(observation.state[i].value.kind==NA_ENTITY) {
        const auto* e=Impl::entity(*h,observation.state[i].value.entity); bool duplicate=false;
        for(std::uint32_t j=0;j<a->visible_count;++j) if(a->visible[j].entity_id==e->entity_id) duplicate=true;
        if(!duplicate) a->visible[a->visible_count++]=*e;
    }
    return NA_OK;
}
na_status Lifecycle::begin(na_handle id,const na_adapter_request& request,na_dispatch& out) {
    auto* a=impl_->agent(id); if(!a) return NA_INVALID_HANDLE; auto* s=impl_->session(a->session); if(!s) return NA_INVALID_HANDLE; auto* h=impl_->host(s->host); if(!h) return NA_INVALID_HANDLE;
    if(!Impl::owner(*h)) return NA_WRONG_THREAD;
    if(!h->connected) return NA_DISCONNECTED;
    if(h->config.paused) return NA_PAUSED;
    if(request.struct_size<sizeof(request)) return NA_INVALID_ARGUMENT;
    if(request.direction!=s->config.direction) return NA_PERMISSION_DENIED;
    auto c=impl_->context(*h,*s,*a,true); if(!c.agent_alive) return NA_INVALID_HANDLE;
    if(request.operation==NA_ADAPTER_EXECUTE && (!a->sequence || c.now_monotonic_ns-a->sampled>h->config.manifest.max_observation_age_ns)) return NA_STALE_OBSERVATION;
    na_command_packet packet{}; packet.struct_size=sizeof(packet); auto code=adapter_prepare_registered(&h->config.manifest,&request,&c,&packet); if(code) return code;
    for(auto& l:impl_->leases) if(!l.handle) {
        l={}; l.handle=new_handle(HandleKind::dispatch); l.owner=h->owner; l.tick_limit=request.operation==NA_ADAPTER_EXECUTE?request.action.valid_until_tick:std::numeric_limits<std::uint64_t>::max(); l.observation_sequence=a->sequence;
        l.data.struct_size=sizeof(l.data); l.data.lease=l.handle; l.data.host=h->handle; l.data.session=s->handle; l.data.agent=a->handle; l.data.entity_id=a->binding.entity_id; l.data.entity_generation=a->binding.entity_generation; l.data.packet=packet; out=l.data; return NA_OK;
    }
    return NA_CAPACITY_EXCEEDED;
}
na_status Lifecycle::check(na_handle id) {
    auto* l=impl_->lease(id); if(!l) return NA_INVALID_HANDLE; if(l->owner!=std::this_thread::get_id()) return NA_WRONG_THREAD; if(l->invalid) return l->invalid;
    if(l->action&&l->data.packet.operation==NA_ADAPTER_EXECUTE) { const auto* record=impl_->action(l->action); if(record&&record->info.cancel_requested) return NA_OPERATION_CANCELLED; }
    auto* a=impl_->agent(l->data.agent); auto* h=impl_->host(l->data.host); if(!a || !h) return NA_INVALID_HANDLE;
    if(!h->connected) return NA_DISCONNECTED;
    if(h->config.paused) return NA_PAUSED;
    auto* s=impl_->session(a->session); if(!s) return NA_INVALID_HANDLE; auto c=impl_->context(*h,*s,*a,true);
    if(!c.agent_alive) return NA_INVALID_HANDLE;
    if(!identity_equal(c.identity,l->data.packet.identity)) return NA_STALE_WORLD;
    if(l->data.packet.operation==NA_ADAPTER_EXECUTE && (a->sequence!=l->observation_sequence || c.now_monotonic_ns-a->sampled>h->config.manifest.max_observation_age_ns)) return NA_STALE_OBSERVATION;
    if(c.now_monotonic_ns>=l->data.packet.deadline_monotonic_ns || h->config.host_tick>l->tick_limit) return NA_DEADLINE_EXCEEDED;
    return NA_OK;
}
na_status Lifecycle::lease_host(na_handle id,na_handle& host) {auto* l=impl_->lease(id);if(!l)return NA_INVALID_HANDLE;host=l->data.host;return NA_OK;}
na_status Lifecycle::end(na_handle id,const na_command_reply* reply,na_adapter_response& out) {
    auto* stored=impl_->lease(id); if(!stored) return NA_INVALID_HANDLE; if(stored->owner!=std::this_thread::get_id()) return NA_WRONG_THREAD;
    if(stored->action) {
        na_action_info info{}; const auto code=action_complete(id,reply,info);
        out={}; out.struct_size=sizeof(out); out.state=info.state; out.action_id=info.action_id; out.outcome_known=terminal(info.state)?1u:0u; return code;
    }
    // Metadata serializes this synchronous, callback-free operation. Removing
    // the handle ends public reachability; its private data is read only until
    // this call returns. begin() clears the entire slot before any reuse.
    const auto& l=*stored; stored->handle=0; out={}; out.struct_size=sizeof(out); out.state=NA_OUTCOME_UNKNOWN; out.action_id=l.data.packet.action_id;
    if(l.invalid) return l.invalid;
    auto* a=impl_->agent(l.data.agent); auto* h=impl_->host(l.data.host); if(!a || !h) return NA_INVALID_HANDLE;
    auto* s=impl_->session(a->session); if(!s) return NA_INVALID_HANDLE; auto c=impl_->context(*h,*s,*a,l.data.packet.operation!=NA_ADAPTER_OBSERVE);
    na_command_reply failure{}; failure.struct_size=sizeof(failure); failure.transport_status=NA_INTERNAL_ERROR;
    auto code=adapter_complete_registered(&h->config.manifest,&l.data.packet,reply?reply:&failure,&c,&out);
    if(code==NA_OK && l.data.packet.operation==NA_ADAPTER_OBSERVE && out.outcome_known && out.state==NA_SUCCEEDED) {
        code=observe(a->handle,out.observation,true);
        if(code) { out={}; out.struct_size=sizeof(out); out.state=NA_OUTCOME_UNKNOWN; }
    }
    return code;
}
na_status Lifecycle::action_submit(na_handle agent_id,const na_action& input,na_handle& out) {
    if(!action_shape(input)) return NA_INVALID_ARGUMENT;
    const auto protocol=na_validate_protocol(&input.protocol); if(protocol) return protocol;
    auto* a=impl_->agent(agent_id); if(!a) return NA_INVALID_HANDLE;
    auto* s=impl_->session(a->session); auto* h=s?impl_->host(s->host):nullptr; if(!h) return NA_INVALID_HANDLE;
    for(const auto handle:a->action_handles) if(handle) {
        const auto* record=impl_->action(handle);
        if(record&&record->info.action_id==input.action_id) {
            if(!action_equal(input,record->request)) return NA_CONFLICT;
            out=record->info.action; return NA_OK;
        }
    }
    if(input.action_id<=a->action_high_water) return NA_CONFLICT;
    auto context=impl_->context(*h,*s,*a,true);
    na_adapter_request r{}; r.struct_size=sizeof(r); r.operation=NA_ADAPTER_EXECUTE; r.direction=s->config.direction;
    r.request_id=input.action_id; r.deadline_monotonic_ns=input.deadline_monotonic_ns; r.action=input;
    na_command_packet packet{}; packet.struct_size=sizeof(packet);
    if(!h->connected) return NA_DISCONNECTED;
    if(!a->sequence||context.now_monotonic_ns-a->sampled>h->config.manifest.max_observation_age_ns) return NA_STALE_OBSERVATION;
    auto code=adapter_prepare_registered(&h->config.manifest,&r,&context,&packet); if(code) return code;
    const auto agent_slot=std::find(a->action_handles.begin(),a->action_handles.end(),0);
    const auto slot=std::find(impl_->action_handles.begin(),impl_->action_handles.end(),0);
    if(agent_slot==a->action_handles.end()||slot==impl_->action_handles.end()) return NA_BACKPRESSURE;
    auto* free=&impl_->actions[static_cast<std::size_t>(slot-impl_->action_handles.begin())];
    const na_command_mapping* mapping=nullptr;
    for(std::uint32_t i=0;i<h->config.manifest.mapping_count;++i) if(!std::strcmp(h->config.manifest.mappings[i].capability.name,input.capability)) mapping=&h->config.manifest.mappings[i];
    if(!mapping) return NA_UNKNOWN_CAPABILITY;
    free->info={}; auto& info=free->info; info.struct_size=sizeof(info); info.state=NA_ACCEPTED; info.permissions=a->binding.permissions;
    info.action=new_handle(HandleKind::action); info.host=h->handle; info.agent=agent_id; info.identity=context.identity;
    info.action_id=input.action_id; info.entity_id=a->binding.entity_id; info.entity_generation=a->binding.entity_generation;
    info.idempotent=mapping->capability.idempotency==NA_IDEMPOTENT; info.supports_query=mapping->capability.supports_query;
    info.supports_cancel=mapping->cancel_command[0]?1u:0u; free->request=canonical_action(input); free->prepared=packet; free->required_permissions=mapping->capability.required_permissions; *slot=info.action; *agent_slot=info.action; a->action_high_water=input.action_id; out=info.action; return NA_OK;
}
na_status Lifecycle::action_get(na_handle id,na_action_info& out) {
    auto* record=impl_->action(id); if(!record) return NA_INVALID_HANDLE; out=record->info; return NA_OK;
}
na_status Lifecycle::action_prepare(na_handle id,std::uint32_t operation,std::uint64_t deadline,na_dispatch& out) {
    auto* record=impl_->action(id); if(!record) return NA_INVALID_HANDLE;
    auto& info=record->info;
    if(operation<NA_ADAPTER_EXECUTE||operation>NA_ADAPTER_CANCEL) return NA_INVALID_ARGUMENT;
    if(info.validity_status) return info.validity_status;
    if(terminal(info.state)) return NA_CONFLICT;
    if(operation==NA_ADAPTER_EXECUTE) {
        if(info.cancel_requested) return NA_OPERATION_CANCELLED;
        if(info.attempts&&(!info.idempotent||info.state!=NA_OUTCOME_UNKNOWN)) return NA_CONFLICT;
        if(info.attempts>=NA_ACTION_MAX_ATTEMPTS) return NA_CAPACITY_EXCEEDED;
    } else {
        if(!info.attempts) return NA_CONFLICT;
        if(operation==NA_ADAPTER_QUERY&&!info.supports_query) return NA_UNSUPPORTED;
        if(operation==NA_ADAPTER_CANCEL&&!info.supports_cancel) return NA_UNSUPPORTED;
    }
    // One outstanding exchange per operation. Query/cancel may race an execute.
    for(const auto& l:impl_->leases) if(l.handle&&l.action==id&&l.data.packet.operation==operation) return NA_BUSY;
    auto* agent=impl_->agent(info.agent,false); auto* s=agent?impl_->session(agent->session):nullptr; if(!s) return NA_INVALID_HANDLE;
    na_status code=NA_OK;
    if(operation==NA_ADAPTER_EXECUTE) {
        auto* host=impl_->host(s->host); if(!host) return NA_INVALID_HANDLE;
        if(!Impl::owner(*host)) return NA_WRONG_THREAD;
        if(!host->connected) return NA_DISCONNECTED;
        if(host->config.paused) return NA_PAUSED;
        const auto context=impl_->context(*host,*s,*agent,true);
        if(!context.agent_alive) return NA_INVALID_HANDLE;
        if(!identity_equal(context.identity,record->request.identity)) return NA_STALE_WORLD;
        if((record->required_permissions&context.granted_permissions)!=record->required_permissions) return NA_PERMISSION_DENIED;
        if(!agent->sequence||context.observation_sequence!=record->request.observation_sequence||context.now_monotonic_ns-agent->sampled>host->config.manifest.max_observation_age_ns) return NA_STALE_OBSERVATION;
        if(context.now_monotonic_ns>=deadline||context.now_monotonic_ns>=record->request.deadline_monotonic_ns||context.host_tick>record->request.valid_until_tick) return NA_DEADLINE_EXCEEDED;
        for(std::uint32_t i=0;i<record->request.parameter_count;++i) if(record->request.parameters[i].value.kind==NA_ENTITY) {
            const auto target=record->request.parameters[i].value.entity;
            if(std::find(context.live_entities,context.live_entities+context.live_entity_count,target)==context.live_entities+context.live_entity_count) return NA_INVALID_HANDLE;
        }
        Impl::Lease* free=nullptr; for(auto& item:impl_->leases) if(!item.handle) { free=&item; break; }
        if(!free) return NA_CAPACITY_EXCEEDED;
        *free={}; free->owner=host->owner; free->tick_limit=record->request.valid_until_tick; free->observation_sequence=agent->sequence;
        free->handle=new_handle(HandleKind::dispatch); auto& data=free->data; data.struct_size=sizeof(data); data.lease=free->handle;
        data.host=host->handle; data.session=s->handle; data.agent=agent->handle; data.entity_id=agent->binding.entity_id; data.entity_generation=agent->binding.entity_generation;
        data.packet=record->prepared; data.packet.request_id=new_handle(HandleKind::dispatch); data.packet.deadline_monotonic_ns=std::min(deadline,record->request.deadline_monotonic_ns); out=data;
    } else {
        na_adapter_request r{}; r.struct_size=sizeof(r); r.operation=operation; r.direction=s->config.direction;
        r.request_id=new_handle(HandleKind::dispatch); r.deadline_monotonic_ns=deadline; r.action=record->request;
        code=begin(info.agent,r,out);
    }
    if(code) return code;
    auto* lease=impl_->lease(out.lease); lease->action=id; ++info.active_dispatches;
    if(operation==NA_ADAPTER_EXECUTE) { ++info.attempts; info.state=NA_RUNNING; }
    if(operation==NA_ADAPTER_CANCEL) { info.cancel_requested=1; info.state=NA_CANCEL_REQUESTED; }
    return NA_OK;
}
na_status Lifecycle::action_complete(na_handle lease_id,const na_command_reply* reply,na_action_info& out) {
    auto* lease=impl_->lease(lease_id); if(!lease||!lease->action) return NA_INVALID_HANDLE;
    if(lease->owner!=std::this_thread::get_id()) return NA_WRONG_THREAD;
    auto* record=impl_->action(lease->action); if(!record) return NA_INVALID_HANDLE;
    auto& info=record->info;
    // Validate shape before consuming the exchange, allowing a malformed buffer to be fixed.
    if(reply&&(reply->struct_size<sizeof(*reply)||reply->reserved||reply->confirmed>1||reply->value_count>NA_MAX_PARAMETERS||reply->transport_status>NA_OPERATION_CANCELLED||(!reply->transport_status&&(reply->state<NA_ACCEPTED||reply->state>NA_OUTCOME_UNKNOWN)))) return NA_INVALID_ARGUMENT;
    const auto sequence=reply?reply->sequence:0;
    const auto invalid=lease->invalid;
    // The packet/mapping were validated and copied at admission. Recheck all
    // dynamic receipt/lifetime fields without creating an observation container.
    const auto& packet=lease->data.packet; const auto agent_id=lease->data.agent,host_id=lease->data.host;
    lease->handle=0; lease->action=0; --info.active_dispatches;
    na_status code=invalid; std::uint32_t response_state=NA_OUTCOME_UNKNOWN;
    if(!code) {
        auto* agent=impl_->agent(agent_id); auto* host=impl_->host(host_id); auto* session=agent?impl_->session(agent->session):nullptr;
        if(!agent||!host||!session) code=NA_INVALID_HANDLE;
        else if(!host->connected) code=NA_DISCONNECTED;
        else {
            const auto* entity=Impl::entity(*host,agent->binding.entity_id);
            const na_identity current{host->config.manifest.host_id,host->config.manifest.instance_id,host->config.manifest.world_generation,session->identity?session->identity:session->handle,agent->identity?agent->identity:agent->handle};
            if(!entity||entity->entity_generation!=agent->binding.entity_generation) code=NA_INVALID_HANDLE;
            else if(!identity_equal(packet.identity,current)) code=NA_STALE_WORLD;
            else if((record->required_permissions&agent->binding.permissions)!=record->required_permissions) code=NA_PERMISSION_DENIED;
            else if(!reply) code=NA_INTERNAL_ERROR;
            else if(reply->transport_status) code=reply->transport_status;
            else if(!identity_equal(reply->identity,packet.identity)) code=NA_STALE_WORLD;
            else if(reply->request_id!=packet.request_id||reply->action_id!=packet.action_id||(!reply->confirmed&&reply->state!=NA_OUTCOME_UNKNOWN)) code=NA_INVALID_ARGUMENT;
            else response_state=reply->confirmed?reply->state:static_cast<std::uint32_t>(NA_OUTCOME_UNKNOWN);
        }
    }
    na_status result=code;
    if(invalid&&!info.validity_status) info.validity_status=invalid;
    if(!terminal(info.state)) {
        if(code||response_state==NA_OUTCOME_UNKNOWN) {
            info.state=NA_OUTCOME_UNKNOWN; info.reconciliation_required=1;
        } else if(!sequence||sequence>=info.receipt_sequence) {
            const auto state=response_state;
            if(terminal(state)) { info.state=state; info.reconciliation_required=0; }
            else if(info.cancel_requested) info.state=NA_CANCEL_REQUESTED;
            else if(state==NA_RUNNING||info.state!=NA_RUNNING) info.state=state;
            info.receipt_sequence=std::max(info.receipt_sequence,sequence);
        }
    } else if(!code&&terminal(response_state)&&response_state!=info.state) result=NA_CONFLICT;
    out=info; return result;
}
na_status Lifecycle::action_cancel(na_handle id) {
    auto* record=impl_->action(id); if(!record) return NA_INVALID_HANDLE; auto& info=record->info;
    if(terminal(info.state)) return NA_OK;
    info.cancel_requested=1;
    if(!info.attempts) { info.state=NA_CANCELLED; info.reconciliation_required=0; }
    else { info.state=NA_CANCEL_REQUESTED; info.reconciliation_required=1; }
    return NA_OK;
}
std::uint64_t Lifecycle::snapshot_checksum(const na_action_snapshot& s) { return fnv_snapshot_checksum(s); }
na_status Lifecycle::action_export(na_handle id,na_action_snapshot& out,bool checksum) {
    auto* record=impl_->action(id); if(!record) return NA_INVALID_HANDLE;
    out.struct_size=sizeof(out); out.version=1; out.info=record->info; out.request=record->request; out.checksum=checksum?fnv_snapshot_checksum(out):0; return NA_OK;
}
na_status Lifecycle::action_recover(na_handle id,const na_action_snapshot& snapshot,bool verified) {
    auto* record=impl_->action(id); if(!record) return NA_INVALID_HANDLE;
    if(snapshot.struct_size!=sizeof(snapshot)) return NA_INVALID_ARGUMENT;
    if(snapshot.version!=1) return NA_UNSUPPORTED_VERSION;
    if(!verified&&snapshot.checksum!=fnv_snapshot_checksum(snapshot)) return NA_CORRUPT_DATA;
    auto& info=record->info;
    if(snapshot.info.action!=id||snapshot.info.agent!=info.agent||!identity_equal(snapshot.info.identity,info.identity)||std::memcmp(&snapshot.request,&record->request,sizeof(record->request))) return NA_CONFLICT;
    if(info.active_dispatches) return NA_BUSY;
    if(info.validity_status) return info.validity_status;
    if(snapshot.info.attempts>NA_ACTION_MAX_ATTEMPTS||snapshot.info.state<NA_ACCEPTED||snapshot.info.state>NA_OUTCOME_UNKNOWN) return NA_CORRUPT_DATA;
    info.attempts=std::max(info.attempts,snapshot.info.attempts); info.cancel_requested|=snapshot.info.cancel_requested;
    if(!terminal(info.state)) {
        if(terminal(snapshot.info.state)) { info.state=snapshot.info.state; info.reconciliation_required=0; }
        else if(info.attempts) { info.state=NA_OUTCOME_UNKNOWN; info.reconciliation_required=1; }
        else if(info.cancel_requested) info.state=NA_CANCELLED;
    }
    info.receipt_sequence=std::max(info.receipt_sequence,snapshot.info.receipt_sequence); return NA_OK;
}
na_status Lifecycle::action_release(na_handle id) {
    auto* record=impl_->action(id); if(!record) return NA_INVALID_HANDLE;
    if(record->info.active_dispatches) return NA_BUSY;
    auto* agent=impl_->agent(record->info.agent);
    if(agent) for(auto& handle:agent->action_handles) if(handle==id) handle=0;
    for(auto& handle:impl_->action_handles) if(handle==id) handle=0;
    record->info={}; return NA_OK;
}
na_status Lifecycle::save_host(na_handle id,snapshot::Bytes& bytes) {
    auto* h=impl_->host(id);if(!h)return NA_INVALID_HANDLE;if(!Impl::owner(*h))return NA_WRONG_THREAD;if(!h->connected)return NA_DISCONNECTED;
    for(const auto& l:impl_->leases)if(l.handle&&l.data.host==id&&!l.action)return NA_BUSY;
    snapshot::Writer w;w.pod(h->config.manifest);
    std::uint32_t count=0;for(auto& s:impl_->sessions)if(s.handle&&s.host==id)++count;w.pod(count);
    for(auto& s:impl_->sessions)if(s.handle&&s.host==id){w.pod(s.handle);w.pod(s.identity?s.identity:s.handle);w.pod(s.config);}
    count=0;for(auto& a:impl_->agents)if(a.handle){auto* s=impl_->session(a.session);if(s&&s->host==id)++count;}w.pod(count);
    for(auto& a:impl_->agents)if(a.handle){auto* s=impl_->session(a.session);if(s&&s->host==id){w.pod(a.handle);w.pod(a.session);w.pod(a.identity?a.identity:a.handle);w.pod(a.binding);w.pod(a.sequence);w.pod(a.action_high_water);}}
    auto restorable=[&](const auto& a){return a.info.action&&a.info.host==id&&!a.info.validity_status&&impl_->agent(a.info.agent);};
    count=0;for(auto& a:impl_->actions)if(restorable(a))++count;w.pod(count);
    for(auto& a:impl_->actions)if(restorable(a)){na_action_snapshot s{};action_export(a.info.action,s);w.pod(s);w.pod(a.prepared);w.pod(a.required_permissions);}
    bytes=std::move(w.bytes);return NA_OK;
}
na_status Lifecycle::restore_host(na_handle id,const snapshot::Bytes& bytes,std::vector<na_recovery_agent>& mappings,std::vector<na_handle>& action_ids) {
    auto* h=impl_->host(id);if(!h)return NA_INVALID_HANDLE;if(!Impl::owner(*h))return NA_WRONG_THREAD;if(!h->connected)return NA_DISCONNECTED;
    for(auto& s:impl_->sessions)if(s.handle&&s.host==id)return NA_BUSY;
    struct S { na_handle old_id,identity;na_session_config config;na_handle current=0; };
    struct A { na_handle old_id,session,identity;na_agent_binding binding;std::uint64_t sequence,high; };
    struct X { na_action_snapshot snapshot;na_command_packet packet;std::uint32_t permissions; };
    snapshot::Reader r{bytes};const auto manifest=r.pod<na_adapter_manifest>();const auto& actual=h->config.manifest;
    if(manifest.host_id!=actual.host_id||manifest.instance_id!=actual.instance_id||manifest.world_generation!=actual.world_generation)return NA_STALE_WORLD;
    if(std::memcmp(&manifest,&actual,sizeof(manifest)))return NA_CONFLICT;
    std::vector<S> sessions;std::vector<A> agents;std::vector<X> actions;
    auto n=r.pod<std::uint32_t>();if(n>NA_MAX_SESSIONS)return NA_CORRUPT_DATA;sessions.reserve(n);
    for(unsigned i=0;i<n;++i){S s{};s.old_id=r.pod<na_handle>();s.identity=r.pod<na_handle>();s.config=r.pod<na_session_config>();if(!s.old_id||!s.identity||s.config.struct_size!=sizeof(s.config)||!direction(s.config.direction)||!permissions(s.config.permissions)||s.config.reserved)return NA_CORRUPT_DATA;for(auto& p:sessions)if(p.old_id==s.old_id||p.identity==s.identity)return NA_CORRUPT_DATA;sessions.push_back(s);}
    n=r.pod<std::uint32_t>();if(n>impl_->agents.size())return NA_CAPACITY_EXCEEDED;agents.reserve(n);
    for(unsigned i=0;i<n;++i){A a{};a.old_id=r.pod<na_handle>();a.session=r.pod<na_handle>();a.identity=r.pod<na_handle>();a.binding=r.pod<na_agent_binding>();a.sequence=r.pod<std::uint64_t>();a.high=r.pod<std::uint64_t>();if(!a.old_id||!a.identity||a.binding.struct_size!=sizeof(a.binding)||!permissions(a.binding.permissions))return NA_CORRUPT_DATA;
        auto* e=Impl::entity(*h,a.binding.entity_id);if(!e||e->entity_generation!=a.binding.entity_generation)return NA_INVALID_HANDLE;
        bool found=false;for(auto& s:sessions)if(s.old_id==a.session){found=true;if(a.binding.permissions&~s.config.permissions)return NA_PERMISSION_DENIED;}if(!found)return NA_CORRUPT_DATA;
        for(auto& p:agents)if(p.old_id==a.old_id||p.identity==a.identity||p.binding.entity_id==a.binding.entity_id)return NA_CORRUPT_DATA;
        agents.push_back(a);}
    n=r.pod<std::uint32_t>();if(n>NA_MAX_ACTIONS)return NA_CORRUPT_DATA;actions.reserve(n);
    for(unsigned i=0;i<n;++i){X x{};x.snapshot=r.pod<na_action_snapshot>();x.packet=r.pod<na_command_packet>();x.permissions=r.pod<std::uint32_t>();auto& s=x.snapshot;
        if(s.struct_size!=sizeof(s)||s.version!=1||s.checksum!=snapshot_checksum(s)||!action_shape(s.request)||s.info.state<NA_ACCEPTED||s.info.state>NA_OUTCOME_UNKNOWN||s.info.attempts>NA_ACTION_MAX_ATTEMPTS||s.info.validity_status)return NA_CORRUPT_DATA;
        bool found=false;for(auto& a:agents)if(a.old_id==s.info.agent){found=true;if(s.info.action_id>a.high||s.info.entity_id!=a.binding.entity_id||s.info.entity_generation!=a.binding.entity_generation||s.request.identity.agent_id!=a.identity)return NA_CORRUPT_DATA;}if(!found)return NA_CORRUPT_DATA;
        for(auto& p:actions)if(p.snapshot.info.action==s.info.action||(p.snapshot.info.agent==s.info.agent&&p.snapshot.info.action_id==s.info.action_id))return NA_CORRUPT_DATA;
        actions.push_back(x);}
    r.end();
    for(auto& a:agents){unsigned c=0;for(auto& x:actions)if(x.snapshot.info.agent==a.old_id)++c;if(c>NA_ACTIONS_PER_AGENT)return NA_CORRUPT_DATA;}
    const auto free_agents=std::count_if(impl_->agents.begin(),impl_->agents.end(),[](const auto& a){return !a.handle;});
    const auto free_sessions=std::count_if(impl_->sessions.begin(),impl_->sessions.end(),[](const auto& s){return !s.handle;});
    const auto free_actions=std::count(impl_->action_handles.begin(),impl_->action_handles.end(),0);
    if(agents.size()>static_cast<std::size_t>(free_agents)||sessions.size()>static_cast<std::size_t>(free_sessions)||actions.size()>static_cast<std::size_t>(free_actions))return NA_CAPACITY_EXCEEDED;
    mappings.clear();action_ids.clear();mappings.reserve(agents.size());action_ids.reserve(actions.size());
    for(const auto& s:sessions){fence_handle(HandleKind::session,s.identity);fence_handle(HandleKind::session,s.old_id);}
    for(const auto& a:agents){fence_handle(HandleKind::agent,a.identity);fence_handle(HandleKind::agent,a.old_id);}
    for(const auto& x:actions)fence_handle(HandleKind::action,x.snapshot.info.action);
    auto rollback=[&]{for(auto a:action_ids)action_release(a);for(auto& s:sessions)if(s.current)session_destroy(s.current);mappings.clear();action_ids.clear();};
    try {
        for(auto& s:sessions){auto rc=session_create(id,s.config,s.current);if(rc){rollback();return rc;}impl_->session(s.current)->identity=s.identity;}
        for(auto& a:agents){na_handle s=0;for(auto& old:sessions)if(old.old_id==a.session)s=old.current;na_handle current=0;auto rc=agent_bind(s,a.binding,current);if(rc){rollback();return rc;}auto* live=impl_->agent(current);live->identity=a.identity;live->sequence=a.sequence;live->sampled=0;live->action_high_water=a.high;mappings.push_back({sizeof(na_recovery_agent),0,a.old_id,current,a.session,s});}
        for(auto& x:actions){na_handle agent_id=0;for(auto& m:mappings)if(m.saved_agent==x.snapshot.info.agent)agent_id=m.agent;auto* a=impl_->agent(agent_id);auto slot=std::find(impl_->action_handles.begin(),impl_->action_handles.end(),0);auto& record=impl_->actions[static_cast<std::size_t>(slot-impl_->action_handles.begin())];record={};record.info=x.snapshot.info;record.request=x.snapshot.request;record.prepared=x.packet;record.required_permissions=x.permissions;
            record.info.action=new_handle(HandleKind::action);record.info.agent=agent_id;record.info.host=id;record.info.active_dispatches=0;
            if(!terminal(record.info.state)){record.info.state=record.info.attempts?NA_OUTCOME_UNKNOWN:NA_CANCELLED;record.info.reconciliation_required=record.info.attempts?1u:0u;}
            *slot=record.info.action;*std::find(a->action_handles.begin(),a->action_handles.end(),0)=record.info.action;action_ids.push_back(record.info.action);}
    }catch(...){rollback();throw;}
    return NA_OK;
}
}
