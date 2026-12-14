#include "policy.hpp"
#include "handles.hpp"
#include "native_agent/contracts.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
namespace native_agent::detail {
namespace {
bool name(const char* text,std::size_t size) { return text[0]&&std::memchr(text,0,size); }
bool value(const na_value& v) {
    if(v.reserved) return false;
    switch(v.kind) {
    case NA_BOOL:return v.integer==0||v.integer==1;
    case NA_INT:return true;
    case NA_REAL:return std::isfinite(v.real);
    case NA_TEXT:return std::memchr(v.text,0,sizeof(v.text));
    case NA_ENTITY:return v.entity!=0;
    case NA_VECTOR3:return std::isfinite(v.vector.x)&&std::isfinite(v.vector.y)&&std::isfinite(v.vector.z);
    default:return false;
    }
}
bool condition(const na_policy_node& n,const na_observation& o) {
    for(unsigned i=0;i<o.state_count;++i) if(std::strcmp(n.key,o.state[i].name)==0) {
        const auto& v=o.state[i].value;
        if(v.kind!=n.expected_kind) return false;
        switch(n.comparison) {
        case NA_POLICY_EQUAL:return v.integer==n.expected;
        case NA_POLICY_NOT_EQUAL:return v.integer!=n.expected;
        case NA_POLICY_AT_LEAST:return v.integer>=n.expected;
        case NA_POLICY_HAS_BITS:return (static_cast<std::uint64_t>(v.integer)&static_cast<std::uint64_t>(n.expected))==static_cast<std::uint64_t>(n.expected);
        }
    }
    return false;
}
}
Policies::Policies(std::uint32_t capacity) { slots_.reserve(std::min(capacity,NA_POLICY_AGENTS)); }
bool Policies::busy() const { for(const auto& s:slots_) if(s.state.token&&!s.resolved) return true; return false; }
std::size_t Policies::storage_bytes() const { return sizeof(*this)+slots_.capacity()*sizeof(Slot); }
Policies::Slot* Policies::find(na_handle a) { for(auto& s:slots_) if(s.agent==a) return &s; return nullptr; }
na_status Policies::validate(const na_policy_graph& g) {
    if(g.struct_size<sizeof(g)||!g.node_count||g.node_count>NA_POLICY_NODES||g.root>=g.node_count) return NA_INVALID_ARGUMENT;
    if(g.version!=1) return NA_UNSUPPORTED_VERSION;
    std::array<unsigned,NA_POLICY_NODES> parents{};
    for(unsigned i=0;i<g.node_count;++i) {
        const auto& n=g.nodes[i];
        if(n.kind<1||n.kind>5||n.child_count>NA_POLICY_CHILDREN||n.parameter_count>NA_POLICY_PARAMETERS||n.reserved) return NA_INVALID_ARGUMENT;
        if(n.kind<=NA_POLICY_SELECTOR) {
            if(!n.child_count||n.parameter_count||n.key[0]||n.timeout_ns||n.expected_kind||n.expected||n.comparison) return NA_INVALID_ARGUMENT;
            for(unsigned j=0;j<n.child_count;++j) if(n.children[j]>=g.node_count||++parents[n.children[j]]>1) return NA_INVALID_ARGUMENT;
        } else {
            if(n.child_count||!name(n.key,sizeof(n.key))) return NA_INVALID_ARGUMENT;
            if(n.kind==NA_POLICY_CONDITION) {
                if(n.parameter_count||n.timeout_ns||(n.expected_kind!=NA_BOOL&&n.expected_kind!=NA_INT)||n.comparison>NA_POLICY_HAS_BITS) return NA_INVALID_ARGUMENT;
                if(n.expected_kind==NA_BOOL&&(n.expected<0||n.expected>1||n.comparison>NA_POLICY_NOT_EQUAL)) return NA_INVALID_ARGUMENT;
            } else {
                if(!n.timeout_ns||n.timeout_ns>60000000000ULL||n.expected_kind||n.expected||n.comparison) return NA_INVALID_ARGUMENT;
                for(unsigned j=0;j<n.parameter_count;++j) {
                    if(!name(n.parameters[j].name,sizeof(n.parameters[j].name))||!value(n.parameters[j].value)) return NA_INVALID_ARGUMENT;
                    for(unsigned k=0;k<j;++k) if(!std::strcmp(n.parameters[k].name,n.parameters[j].name)) return NA_INVALID_ARGUMENT;
                }
            }
        }
    }
    if(parents[g.root]) return NA_INVALID_ARGUMENT;
    std::array<unsigned,NA_POLICY_NODES> queue{}; unsigned head=0,tail=1; queue[0]=g.root;
    while(head<tail) {
        const auto& n=g.nodes[queue[head++]];
        for(unsigned j=0;j<n.child_count;++j) { if(tail==NA_POLICY_NODES) return NA_INVALID_ARGUMENT; queue[tail++]=n.children[j]; }
    }
    return tail==g.node_count?NA_OK:NA_INVALID_ARGUMENT;
}
void Policies::reset(Slot& s) {
    const auto revision=s.state.revision;
    s.state={}; s.state.struct_size=sizeof(s.state); s.state.revision=revision; s.state.node=UINT32_MAX;
    s.path={}; s.cursor={}; s.depth=1; s.path[0]=s.graph.root; s.returned=s.resolved=0; s.returning=false;
}
void Policies::stop(Slot& s,na_status reason) {
    s.state.state=NA_POLICY_INTERRUPTED; s.state.result_status=reason;
    if(s.state.token&&!s.resolved) s.state.cancel_requested=1;
    else { s.state.token=0; s.state.cancel_requested=0; s.resolved=0; }
}
na_status Policies::sync(Slot& s,Lifecycle& life) {
    na_agent_info a{}; std::uint32_t direction=0; std::uint64_t team=0;
    auto rc=life.memory_context(s.agent,a,direction,team);
    if(!rc&&a.paused) rc=NA_PAUSED;
    if(rc) stop(s,rc);
    else if(s.state.token&&!s.resolved&&monotonic_time_ns()>=s.state.deadline_monotonic_ns) stop(s,NA_DEADLINE_EXCEEDED);
    return rc;
}
na_status Policies::load(na_handle agent,const na_policy_graph& g,Lifecycle& life) {
    auto rc=validate(g); if(rc) return rc;
    na_agent_info a{}; std::uint32_t direction=0; std::uint64_t team=0;
    rc=life.memory_context(agent,a,direction,team); if(rc) return rc;
    if(!a.owner_thread) return NA_WRONG_THREAD;
    if(a.paused) return NA_PAUSED;
    auto* s=find(agent);
    if(s&&s->state.token) return NA_BUSY;
    if(!s) {
        for(std::size_t i=0;i<slots_.size();) {
            na_agent_info old{};
            if(!slots_[i].state.token&&life.agent_info(slots_[i].agent,old)) { slots_[i]=std::move(slots_.back()); slots_.pop_back(); }
            else ++i;
        }
        if(slots_.size()==slots_.capacity()) return NA_BACKPRESSURE;
        slots_.emplace_back(); s=&slots_.back();
    }
    s->agent=agent; s->owner=std::this_thread::get_id(); s->graph=g; s->state.revision=new_handle(HandleKind::policy_revision); reset(*s); return NA_OK;
}
na_status Policies::peek(na_handle agent,na_policy_state& out) {
    auto* s=find(agent);if(!s)return NA_NOT_FOUND;out=s->state;return NA_OK;
}
na_status Policies::get(na_handle agent,na_policy_state& out,Lifecycle& life) {
    auto* s=find(agent); if(!s) return NA_NOT_FOUND;
    sync(*s,life); out=s->state; return NA_OK;
}
na_status Policies::tick(na_handle agent,const na_policy_tick_input& in,na_policy_state& out,Lifecycle& life) {
    if(in.struct_size<sizeof(in)||!in.max_visits||in.max_visits>256||!in.budget_ns||in.budget_ns>5000000) return NA_INVALID_ARGUMENT;
    auto* s=find(agent); if(!s) return NA_NOT_FOUND;
    auto rc=sync(*s,life); out=s->state; if(rc) return rc;
    if(s->owner!=std::this_thread::get_id()) return NA_WRONG_THREAD;
    na_agent_info a{}; na_validation_context ctx{}; std::uint64_t age=0;
    rc=life.perception_context(agent,a,ctx,age); if(rc) return rc;
    rc=static_cast<na_status>(validate_observation(in.observation,ctx,age)); if(rc) return rc;
    if(in.observation.sequence!=a.observation_sequence||in.observation.sampled_monotonic_ns!=a.last_sampled_monotonic_ns) return NA_STALE_OBSERVATION;
    const auto begin=monotonic_time_ns(); auto& state=s->state; state.visits=0; ++state.ticks;
    if(state.state==NA_POLICY_IDLE) state.state=NA_POLICY_RUNNING;
    while(state.state==NA_POLICY_RUNNING&&state.visits<in.max_visits&&monotonic_time_ns()-begin<in.budget_ns) {
        ++state.visits;
        if(s->returning) {
            if(!s->depth) { state.state=s->returned; break; }
            const auto depth=s->depth-1; const auto& n=s->graph.nodes[s->path[depth]];
            if((n.kind==NA_POLICY_SEQUENCE&&s->returned==NA_POLICY_FAILED)||(n.kind==NA_POLICY_SELECTOR&&s->returned==NA_POLICY_SUCCEEDED)) { --s->depth; continue; }
            if(++s->cursor[depth]==n.child_count) { s->returned=n.kind==NA_POLICY_SEQUENCE?NA_POLICY_SUCCEEDED:NA_POLICY_FAILED; --s->depth; continue; }
            s->returning=false; s->path[s->depth]=n.children[s->cursor[depth]]; s->cursor[s->depth++]=0;
        } else {
            const auto index=s->path[s->depth-1]; const auto& n=s->graph.nodes[index];
            if(n.kind<=NA_POLICY_SELECTOR) { s->path[s->depth]=n.children[0]; s->cursor[s->depth++]=0; }
            else if(n.kind==NA_POLICY_CONDITION) { s->returned=condition(n,in.observation)?NA_POLICY_SUCCEEDED:NA_POLICY_FAILED; --s->depth; s->returning=true; }
            else if(state.token&&s->resolved) { s->returned=s->resolved; s->resolved=0; state.token=0; state.request_kind=0; --s->depth; s->returning=true; }
            else {
                if(!state.token) {
                    state.token=new_handle(HandleKind::policy_request); state.node=index; state.request_kind=n.kind; state.observation_sequence=in.observation.sequence;
                    state.deadline_monotonic_ns=monotonic_time_ns()+n.timeout_ns; state.parameter_count=n.parameter_count;
                    std::memcpy(state.key,n.key,sizeof(n.key)); std::copy_n(n.parameters,n.parameter_count,state.parameters);
                }
                break;
            }
        }
    }
    state.tick_ns=monotonic_time_ns()-begin; out=state; return NA_OK;
}
na_status Policies::resolve(na_handle agent,std::uint64_t token,std::uint32_t result,Lifecycle& life) {
    if(!token||result<NA_POLICY_SUCCEEDED||result>NA_POLICY_INTERRUPTED) return NA_INVALID_ARGUMENT;
    auto* s=find(agent); if(!s) return NA_NOT_FOUND;
    sync(*s,life);
    if(s->state.token!=token) return NA_INVALID_HANDLE;
    if(s->resolved) return NA_CONFLICT;
    if(s->state.cancel_requested&&result!=NA_POLICY_INTERRUPTED) return NA_OPERATION_CANCELLED;
    if(result==NA_POLICY_INTERRUPTED) { const auto reason=s->state.cancel_requested?s->state.result_status:static_cast<na_status>(NA_OPERATION_CANCELLED); stop(*s,reason); s->state.token=0; s->state.cancel_requested=0; }
    else s->resolved=result;
    return NA_OK;
}
na_status Policies::interrupt(na_handle agent) { auto* s=find(agent); if(!s) return NA_NOT_FOUND; stop(*s,NA_OPERATION_CANCELLED); return NA_OK; }
na_status Policies::restart(na_handle agent,Lifecycle& life) {
    auto* s=find(agent); if(!s) return NA_NOT_FOUND;
    auto rc=sync(*s,life); if(rc) return rc;
    if(s->owner!=std::this_thread::get_id()) return NA_WRONG_THREAD;
    if(s->state.token) return NA_BUSY;
    s->state.revision=new_handle(HandleKind::policy_revision); reset(*s); return NA_OK;
}
na_status Policies::clear(na_handle agent) {
    auto* s=find(agent); if(!s) return NA_NOT_FOUND;
    if(s->owner!=std::this_thread::get_id()) return NA_WRONG_THREAD;
    if(s->state.token&&!s->resolved) return NA_BUSY;
    const auto index=static_cast<std::size_t>(s-slots_.data()); slots_[index]=std::move(slots_.back()); slots_.pop_back(); return NA_OK;
}
}
