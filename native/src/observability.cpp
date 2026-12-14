#include "observability.hpp"
#include "native_agent/runtime.hpp"
#include "lifecycle.hpp"
#include "native_agent/policy.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <vector>
namespace native_agent::observability {
namespace {
constexpr std::size_t links_max=1024;
std::mutex registry_mutex;
struct Entry {na_handle runtime=0;std::shared_ptr<Trace> trace;};
std::array<Entry,64> registry;
std::atomic<bool> enabled{false};
}
class Trace final {
public:
    struct Agent {na_handle id=0;std::uint64_t goal=0;na_trace_event failure{};na_handle model=0,task=0;std::uint32_t model_state=0;};
    struct Link {std::uint64_t id=0;na_trace_event event{};};
    struct Model {na_handle model=0,task=0;bool terminal=false;};
    std::mutex mutex;
    std::vector<na_trace_event> events;
    std::vector<Agent> agents;
    std::array<Link,links_max> links{};
    std::array<Model,links_max> models{};
    std::size_t next_link=0;
    na_trace_stats metrics{};
    bool closed=false;
    Trace(const na_debug_config& c,std::uint32_t capacity):events(c.capacity),agents(capacity) {
        metrics.struct_size=sizeof(metrics);metrics.capacity=c.capacity;metrics.stage_mask=c.stage_mask;
        metrics.reserved_bytes=sizeof(*this)+events.capacity()*sizeof(na_trace_event)+agents.capacity()*sizeof(Agent);
    }
    Agent* agent(na_handle id) {
        for(auto& a:agents)if(a.id==id)return &a;
        for(auto& a:agents)if(!a.id){a.id=id;return &a;}
        return nullptr;
    }
    static bool failure(const na_trace_event& e){return (e.status&&e.status!=NA_BUSY&&e.status!=NA_NOT_FOUND)||(e.stage==NA_TRACE_POLICY&&e.state==NA_POLICY_FAILED)||((e.operation==108||e.operation==125)&&e.state==NA_FAILED);}
    void append(na_trace_event e) {
        if(closed||!e.stage||!(metrics.stage_mask&(1u<<(e.stage-1))))return;
        e.struct_size=sizeof(e);e.sequence=++metrics.recorded;e.monotonic_ns=monotonic_time_ns();
        events[(e.sequence-1)%events.size()]=e;
        if(metrics.recorded>events.size())++metrics.overwritten;
        auto& m=metrics.stages[e.stage-1];++m.count;if(e.status)++m.errors;
        m.total_ns+=e.duration_ns;m.max_ns=std::max(m.max_ns,e.duration_ns);
        auto us=e.duration_ns/1000;std::size_t bucket=0;while(us>1&&bucket+1<NA_TRACE_BUCKETS){us>>=1;++bucket;}++m.buckets[bucket];
        if(e.agent&&failure(e))if(auto* a=agent(e.agent))a->failure=e;
        if(e.flags&NA_TRACE_CONTEXT_MISSING)++metrics.correlation_misses;
        if(e.object||e.related) {
            auto save=[&](std::uint64_t id){if(!id)return;for(auto& l:links)if(l.id==id){l.event=e;return;}auto& l=links[next_link++%links.size()];l={id,e};};
            save(e.object);save(e.related);
        }
    }
};
std::shared_ptr<Trace> find(na_handle runtime) noexcept {
    if(!enabled.load(std::memory_order_relaxed))return {};
    std::lock_guard<std::mutex> lock(registry_mutex);for(const auto& e:registry)if(e.runtime==runtime)return e.trace;return {};
}
na_status open(na_handle runtime,const na_debug_config& c,std::uint32_t capacity) {
    if(c.struct_size<sizeof(c)||!c.capacity||c.capacity>65536||!c.stage_mask||(c.stage_mask&~127u)||c.reserved)return NA_INVALID_ARGUMENT;
    auto t=std::make_shared<Trace>(c,capacity);
    std::lock_guard<std::mutex> lock(registry_mutex);
    for(auto& e:registry)if(e.runtime==runtime)return NA_CONFLICT;
    for(auto& e:registry)if(!e.runtime){e={runtime,std::move(t)};enabled=true;return NA_OK;}
    return NA_CAPACITY_EXCEEDED;
}
na_status close(na_handle runtime) {
    std::lock_guard<std::mutex> lock(registry_mutex);
    for(auto& e:registry)if(e.runtime==runtime){auto retired=e.trace;{std::lock_guard<std::mutex> guard(retired->mutex);retired->closed=true;}e.runtime=0;e.trace.reset();enabled=std::any_of(registry.begin(),registry.end(),[](const auto& x){return x.runtime!=0;});return NA_OK;}
    return NA_NOT_FOUND;
}
na_status read(na_handle rt,const na_trace_query& q,na_trace_page& out) {
    auto t=find(rt);if(!t)return NA_NOT_FOUND;std::lock_guard<std::mutex> lock(t->mutex);
    if(q.after_sequence>t->metrics.recorded)return NA_INVALID_ARGUMENT;
    out={};out.struct_size=sizeof(out);out.newest_sequence=t->metrics.recorded;
    out.oldest_sequence=t->metrics.recorded?(t->metrics.recorded>=t->events.size()?t->metrics.recorded-t->events.size()+1:1):0;
    out.next_sequence=q.after_sequence;
    if(out.oldest_sequence&&q.after_sequence<out.oldest_sequence-1)out.lost_events=out.oldest_sequence-1-q.after_sequence;
    auto start=std::max(q.after_sequence+1,out.oldest_sequence);
    for(auto i=start;i<=out.newest_sequence&&i;++i){const auto& e=t->events[(i-1)%t->events.size()];out.next_sequence=i;if(!q.agent||e.agent==q.agent)out.events[out.count++]=e;if(out.count==NA_TRACE_PAGE_EVENTS)break;}
    return NA_OK;
}
na_status stats(na_handle rt,na_trace_stats& out){auto t=find(rt);if(!t)return NA_NOT_FOUND;std::lock_guard<std::mutex> lock(t->mutex);out=t->metrics;return NA_OK;}
void prune(na_handle rt,detail::Lifecycle& life){auto t=find(rt);if(!t)return;std::lock_guard<std::mutex> lock(t->mutex);for(auto& a:t->agents)if(a.id){na_agent_info info{};if(life.agent_info(a.id,info))a={};}}
na_status goal(na_handle rt,na_handle id,std::uint64_t goal_id){auto t=find(rt);if(!t)return NA_NOT_FOUND;std::lock_guard<std::mutex> lock(t->mutex);auto* a=t->agent(id);if(!a)return NA_CAPACITY_EXCEEDED;a->goal=goal_id;return NA_OK;}
void query(na_handle rt,na_handle id,na_debug_agent_state& out){auto t=find(rt);if(!t)return;std::lock_guard<std::mutex> lock(t->mutex);auto* a=t->agent(id);if(!a)return;out.goal_id=a->goal;if(a->goal)out.available|=NA_DEBUG_GOAL;out.failure_operation=a->failure.operation;out.failure_status=a->failure.status;out.failure_node=a->failure.node;out.failure_sequence=a->failure.sequence;out.model=a->model;out.model_task=a->task;out.model_state=a->model_state;if(a->task){out.available|=NA_DEBUG_MODEL;if(a->model_state<NA_MODEL_SUCCEEDED)out.wait_flags|=NA_WAIT_MODEL;}}
na_status model_sample(na_handle rt,const na_agent_info& info,na_handle model,na_handle task,const na_model_result& r){
    auto t=find(rt);if(!t)return NA_NOT_FOUND;std::lock_guard<std::mutex> lock(t->mutex);Trace::Model* sample=nullptr;
    for(auto& m:t->models)if(m.model==model&&m.task==task){sample=&m;break;}
    if(!sample)for(auto& m:t->models)if(!m.task){m={model,task,false};sample=&m;break;}
    if(!sample)return NA_CAPACITY_EXCEEDED;
    auto* a=t->agent(info.agent);if(!a)return NA_CAPACITY_EXCEEDED;a->model=model;a->task=task;a->model_state=r.state;
    if(sample->terminal||r.state<NA_MODEL_SUCCEEDED)return NA_OK;
    sample->terminal=true;
    na_trace_event e{};e.runtime=rt;e.agent=info.agent;e.host=info.host;e.session=info.session;e.identity=info.identity;e.observation_sequence=r.observation_sequence;e.object=task;e.related=model;e.operation=900;e.status=r.result_status;e.state=r.state;e.flags=NA_TRACE_EXTERNAL|NA_TRACE_TIMING_ONLY;e.stage=NA_TRACE_QUEUE;e.duration_ns=r.queue_ns;t->append(e);e.stage=NA_TRACE_INFERENCE;e.duration_ns=r.request_ns;t->append(e);return NA_OK;
}
Call::Call(na_handle rt,na_handle agent,na_handle object,std::uint32_t op,std::uint32_t stage) noexcept:trace(find(rt)) {
    if(!trace)return;
    started=monotonic_time_ns();event.runtime=rt;event.agent=agent;event.object=object;event.operation=op;event.stage=stage;event.node=UINT32_MAX;
    if(object){std::lock_guard<std::mutex> lock(trace->mutex);for(const auto& l:trace->links)if(l.id==object){event=l.event;event.sequence=0;event.operation=op;event.stage=stage;event.flags=0;event.duration_ns=0;break;}}
}
void Call::context(const na_agent_info& a,const na_host_info& h) noexcept {event.agent=a.agent;event.host=a.host;event.session=a.session;event.identity=a.identity;event.observation_sequence=a.observation_sequence;event.host_tick=h.host_tick;event.simulation_ns=h.simulation_ns;}
void Call::finish(na_status status) noexcept {if(!trace)return;event.duration_ns=monotonic_time_ns()-started;event.status=status;if(!event.agent)event.flags|=NA_TRACE_CONTEXT_MISSING;std::lock_guard<std::mutex> lock(trace->mutex);trace->append(event);}
void Call::timing(std::uint32_t stage,std::uint64_t duration,na_status status) noexcept {if(!trace)return;auto e=event;e.stage=stage;e.duration_ns=duration;e.status=status;e.flags|=NA_TRACE_TIMING_ONLY;std::lock_guard<std::mutex> lock(trace->mutex);trace->append(e);}
}
