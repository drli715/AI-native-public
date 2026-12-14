#include "native_agent/c_api.h"
#include "native_agent/contracts.hpp"
#include "lifecycle.hpp"
#include "native_agent/debug.h"
#ifdef NA_WITH_OBSERVABILITY
#include "observability.hpp"
#endif
#include "cooperation.hpp"
#include "recovery_internal.hpp"
#include "handles.hpp"
#include "sync_primitives.hpp"
#include "scheduler.hpp"
#include "perception.hpp"
#include "native_agent/policy.h"
#ifdef NA_WITH_POLICIES
#include "policy.hpp"
#endif
#include "native_agent/scheduler.h"
#include "native_agent/memory.h"
#include "native_agent/learning.h"
#ifdef NA_WITH_PERSISTENCE
#include "memory_store.hpp"
#ifdef NA_WITH_LEARNING
#include "proposal_store.hpp"
#endif
#endif
#include <array>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>
using namespace native_agent;
namespace {
#ifdef NA_WITH_PERSISTENCE
na_status memory_status(storage::Code code) {
    switch(code) {
    case storage::Code::ok: return NA_OK;
    case storage::Code::invalid: return NA_INVALID_ARGUMENT;
    case storage::Code::conflict: return NA_CONFLICT;
    case storage::Code::capacity: return NA_CAPACITY_EXCEEDED;
    case storage::Code::backpressure: return NA_BACKPRESSURE;
    case storage::Code::io_error: return NA_IO_ERROR;
    case storage::Code::corrupt: return NA_CORRUPT_DATA;
    case storage::Code::incompatible: return NA_UNSUPPORTED_VERSION;
    case storage::Code::busy: return NA_BUSY;
    case storage::Code::not_found: return NA_NOT_FOUND;
    case storage::Code::window_exceeded: return NA_PERSISTENCE_LATE;
    }
    return NA_INTERNAL_ERROR;
}
struct MemoryBinding { na_handle agent=0,session=0; storage::Principal principal; };
struct MemoryEndpoint {
    explicit MemoryEndpoint(storage::Config config,std::size_t capacity):store(std::move(config)) { bindings.reserve(capacity); }
    storage::MemoryStore store;
    std::mutex proposal_mutex;
    std::vector<MemoryBinding> bindings;
};
#else
struct MemoryEndpoint {};
#endif
namespace sched=native_agent::scheduling;
na_status schedule_status(sched::Code code) {
    switch(code) {
    case sched::Code::ok:return NA_OK;
    case sched::Code::invalid_argument:return NA_INVALID_ARGUMENT;
    case sched::Code::capacity:return NA_CAPACITY_EXCEEDED;
    case sched::Code::backpressure:return NA_BACKPRESSURE;
    case sched::Code::invalid_handle:case sched::Code::invalidated:return NA_INVALID_HANDLE;
    case sched::Code::wrong_thread:return NA_WRONG_THREAD;
    case sched::Code::busy:return NA_BUSY;
    case sched::Code::cancelled:case sched::Code::stopped:return NA_OPERATION_CANCELLED;
    case sched::Code::deadline:return NA_DEADLINE_EXCEEDED;
    case sched::Code::stale:return NA_STALE_OBSERVATION;
    case sched::Code::paused:return NA_PAUSED;
    case sched::Code::execution_failed:return NA_INTERNAL_ERROR;
    }
    return NA_INTERNAL_ERROR;
}
sched::Config scheduler_config(const na_scheduler_config& c) {
    return {c.cpu_workers,c.inference_workers,c.cpu_slots,c.inference_slots,c.agents,NA_MAX_HOSTS,c.per_agent_limit,c.host_ready_limit,c.max_execution_ns,true};
}
struct SchedulerEndpoint {
    struct Tracked { na_handle agent,host; };
    na_scheduler_config config;
    sched::Scheduler pool;
    std::vector<Tracked> agents;
    std::array<std::atomic<na_handle>,NA_MAX_HOSTS> hosts{};
    explicit SchedulerEndpoint(na_scheduler_config c):config(c),pool(scheduler_config(c)) { agents.reserve(c.agents); for(auto& h:hosts) h=0; }
    bool has_host(na_handle host) const { if(!host) return false; for(const auto& h:hosts) if(h.load()==host) return true; return false; }
};
struct alignas(64) Entry {
    na_handle id=0; std::unique_ptr<Runtime> runtime; std::unique_ptr<detail::Lifecycle> lifecycle;
#ifdef _WIN32
    alignas(64) detail::MetadataMutex metadata_mutex{256};
#else
    alignas(64) detail::MetadataMutex metadata_mutex;
#endif
    alignas(64) std::atomic<std::uint32_t> active{0}; // includes metadata-lock waiters; prevents Entry reuse
    std::shared_ptr<MemoryEndpoint> memory; std::atomic<std::uint32_t> memory_active{0}; std::atomic<bool> memory_opening{false};
    alignas(64) std::unique_ptr<SchedulerEndpoint> scheduler;
    alignas(64) std::atomic<std::uint32_t> scheduler_active{0};
    std::unique_ptr<detail::Perception> perception;
#ifdef NA_WITH_RECOVERY
    std::unique_ptr<detail::Recovery> recovery;
    na_handle recovery_host=0;
#endif
#ifdef NA_WITH_COOPERATION
    std::unique_ptr<detail::Cooperation> cooperation;
#endif
#ifdef NA_WITH_POLICIES
    std::unique_ptr<detail::Policies> policies;
#endif
};
void refresh_scheduler(Entry&);
void refresh_scheduler_agent(Entry&,na_handle);
std::array<Entry, 64> registry;
detail::MetadataMutex registry_mutex;
struct EntryPin {
    Entry* entry=nullptr;
    ~EntryPin() {
        // The static Entry cannot be reused until this final access completes.
        if(entry) entry->active.fetch_sub(1,std::memory_order_release);
    }
};
na_status admit_entry(na_handle handle,EntryPin& pin) {
    std::lock_guard<detail::MetadataMutex> guard(registry_mutex);
    for(auto& entry:registry) if(entry.id==handle&&entry.runtime) {
        if(entry.active==UINT32_MAX) return NA_CAPACITY_EXCEEDED;
        ++entry.active; pin.entry=&entry; return NA_OK;
    }
    return NA_INVALID_HANDLE;
}
template<class F> na_status protect(F operation) noexcept {
    try { return static_cast<na_status>(operation()); }
    catch (const Error& error) { return static_cast<na_status>(error.code()); }
    catch (const snapshot::Invalid& error) { return error.code; }
#ifdef NA_WITH_PERSISTENCE
    catch (const storage::StoreError& error) { return memory_status(error.code()); }
    catch (const std::filesystem::filesystem_error&) { return NA_IO_ERROR; }
#endif
    catch (const std::bad_alloc&) { return NA_CAPACITY_EXCEEDED; }
    catch (const std::invalid_argument&) { return NA_INVALID_ARGUMENT; }
    catch (...) { return NA_INTERNAL_ERROR; }
}
template<class F> na_status with_entry(na_handle handle, F operation) noexcept {
    return protect([&]() -> na_status {
        EntryPin pin;
        const auto admitted=admit_entry(handle,pin); if(admitted) return admitted;
        std::lock_guard<detail::MetadataMutex> metadata(pin.entry->metadata_mutex);
        // A destroy may have overtaken this admitted-but-not-executing call.
        // The Entry slot stays pinned; never dereference the retired Runtime.
        if(pin.entry->id!=handle||!pin.entry->runtime) return NA_INVALID_HANDLE;
        return operation(*pin.entry);
    });
}
template<class F> na_status with_runtime(na_handle handle,F operation) noexcept { return with_entry(handle,[&](Entry& entry)->na_status { return operation(*entry.runtime); }); }
template<class F> na_status with_cooperation(na_handle handle,F operation,bool create=false) noexcept {
#ifdef NA_WITH_COOPERATION
    return with_entry(handle,[&](Entry& e)->na_status {
        if(!e.lifecycle) return NA_INVALID_HANDLE;
        if(!e.cooperation) { if(!create) return NA_INVALID_HANDLE; e.cooperation=std::make_unique<detail::Cooperation>(); }
        return operation(*e.cooperation,*e.lifecycle);
    });
#else
    (void)handle;(void)operation;(void)create;return NA_UNSUPPORTED;
#endif
}
template<class F> na_status with_lifecycle(na_handle handle,F operation,bool create=false,bool changed=false,na_handle agent=0) noexcept {
    return with_entry(handle,[&](Entry& entry)->na_status {
        if(!entry.lifecycle) { if(!create) return NA_INVALID_HANDLE; entry.lifecycle=std::make_unique<detail::Lifecycle>(*entry.runtime); }
        const auto code=operation(*entry.lifecycle);
        if(changed) { if(agent) refresh_scheduler_agent(entry,agent); else refresh_scheduler(entry); }
        return code;
    });
}
sched::Context schedule_context(const na_agent_info& a) {
    return {a.host,a.session,a.agent,a.identity.world_generation,a.entity_generation,a.observation_sequence,a.identity.host_id,a.identity.instance_id,a.entity_id,a.permissions};
}
void refresh_scheduler(Entry& e) {
    if(!e.scheduler||!e.lifecycle) return;
    auto& endpoint=*e.scheduler;
    for(std::size_t i=0;i<endpoint.agents.size();) {
        na_agent_info info{}; std::uint32_t direction=0; std::uint64_t team=0;
        const auto rc=e.lifecycle->memory_context(endpoint.agents[i].agent,info,direction,team);
        if(rc) {
            endpoint.pool.invalidate(endpoint.agents[i].agent); endpoint.agents[i]=endpoint.agents.back(); endpoint.agents.pop_back();
        } else { endpoint.pool.sync(schedule_context(info),info.paused!=0); ++i; }
    }
}
void refresh_scheduler_agent(Entry& e,na_handle agent) {
    if(!e.scheduler||!e.lifecycle) return;
    auto& endpoint=*e.scheduler;
    const auto tracked=std::find_if(endpoint.agents.begin(),endpoint.agents.end(),[&](const auto& a) { return a.agent==agent; });
    if(tracked==endpoint.agents.end()) return;
    na_agent_info info{}; std::uint32_t direction=0; std::uint64_t team=0;
    if(e.lifecycle->memory_context(agent,info,direction,team)) { endpoint.pool.invalidate(agent); *tracked=endpoint.agents.back(); endpoint.agents.pop_back(); }
    else endpoint.pool.sync(schedule_context(info),info.paused!=0);
}
struct SchedulerPin {
    Entry* entry=nullptr; SchedulerEndpoint* endpoint=nullptr;
    ~SchedulerPin() {
        // Close/destroy observe this count before retiring the unique endpoint.
        // This decrement is the last access; no registry lookup is necessary.
        if(entry) entry->scheduler_active.fetch_sub(1,std::memory_order_release);
    }
};
na_status admit_scheduler(na_handle runtime,SchedulerPin& pin) {
    // Publication/retirement hold the same lock. A pin fixes both the unique
    // endpoint and its Runtime, including while a submit waits for metadata.
    std::lock_guard<detail::MetadataMutex> guard(registry_mutex);
    for(auto& e:registry) if(e.id==runtime&&e.runtime&&e.scheduler) {
        if(e.scheduler_active==UINT32_MAX) return NA_CAPACITY_EXCEEDED;
        ++e.scheduler_active; pin.entry=&e; pin.endpoint=e.scheduler.get(); return NA_OK;
    }
    return NA_INVALID_HANDLE;
}
template<class F> na_status with_scheduler(na_handle runtime,F operation) noexcept {
    return protect([&]()->na_status {
        SchedulerPin pin;
        const auto admitted=admit_scheduler(runtime,pin); if(admitted) return admitted;
        // No registry or Lifecycle lock while using/waiting for the queue.
        return operation(*pin.endpoint);
    });
}
na_task_info task_info(const sched::Work& w,const sched::Snapshot& s) {
    na_task_info out{}; out.struct_size=sizeof(out); out.state=static_cast<std::uint32_t>(s.state); out.result_status=schedule_status(s.code); out.stop_requested=s.cancel_requested?1u:0u;
    out.lane=static_cast<std::uint32_t>(w.request.lane); out.priority=w.request.priority; out.permissions=w.context.permissions;
    out.task=w.ticket; out.host=w.context.host; out.identity={w.context.host_id,w.context.instance_id,w.context.world,w.context.session,w.context.agent};
    out.entity_id=w.context.entity_id; out.entity_generation=w.context.entity_generation; out.observation_sequence=w.context.observation;
    out.submitted_monotonic_ns=s.submitted_ns; out.started_monotonic_ns=s.started_ns; out.finished_monotonic_ns=s.finished_ns;
    out.deadline_monotonic_ns=w.request.deadline_ns; out.budget_ns=w.request.budget_ns; return out;
}
na_status claim_task(SchedulerEndpoint& e,std::uint32_t lane,na_task_work& out) {
    if(lane==NA_INFERENCE_LANE&&!e.config.inference_workers) return NA_UNSUPPORTED;
    sched::Work w; const auto code=e.pool.claim(static_cast<sched::Lane>(lane),w); if(code!=sched::Code::ok) return schedule_status(code);
    sched::Snapshot s; e.pool.inspect(w.ticket,s);
    out.lease=w.lease; out.input_size=w.request.input.size; out.info=task_info(w,s);
    std::copy_n(w.request.input.bytes.begin(),out.input_size,out.input); return NA_OK;
}
#ifdef NA_WITH_PERSISTENCE
// The registry protects admission and lifetime only. Never perform file I/O or
// wait for persistence while holding it. Destroy/close cannot retire a live pin.
struct MemoryPin {
    na_handle runtime=0; bool opening=false; std::shared_ptr<MemoryEndpoint> endpoint;
    ~MemoryPin() {
        std::lock_guard<detail::MetadataMutex> lock(registry_mutex);
        for(auto& e:registry) if(e.id==runtime&&runtime) { --e.memory_active; if(opening) e.memory_opening=false; break; }
    }
};
na_status memory_host(Entry& e,na_handle host,bool owner,na_host_info& info) {
    if(!e.lifecycle) return NA_INVALID_HANDLE;
    auto rc=e.lifecycle->host_info(host,info); if(rc) return rc;
    if(owner&&!info.owner_thread) return NA_WRONG_THREAD;
    return info.connected?NA_OK:NA_DISCONNECTED;
}
na_status pin_host(na_handle runtime,na_handle host,bool owner,MemoryPin& pin) {
    return with_entry(runtime,[&](Entry& e)->na_status {
        na_host_info info{}; auto rc=memory_host(e,host,owner,info); if(rc) return rc;
        if(e.memory_opening) return NA_BUSY;
        if(!e.memory) return NA_INVALID_HANDLE;
        pin.endpoint=e.memory; ++e.memory_active; pin.runtime=runtime; return NA_OK;
    });
}
na_status pin_agent(na_handle runtime,na_handle agent,std::uint32_t scope,MemoryPin& pin,storage::Principal& principal) {
    if(scope<NA_MEMORY_ACTOR||scope>NA_MEMORY_TEAM) return NA_INVALID_ARGUMENT;
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle) return NA_INVALID_HANDLE;
        na_agent_info info{}; std::uint32_t direction=0; std::uint64_t team=0;
        auto rc=e.lifecycle->memory_context(agent,info,direction,team); if(rc) return rc;
        if(scope==NA_MEMORY_TEAM&&(!(info.permissions&NA_TEAM)||!team)) return NA_PERMISSION_DENIED;
        if(e.memory_opening) return NA_BUSY;
        if(!e.memory) return NA_INVALID_HANDLE;
        for(const auto& b:e.memory->bindings) if(b.agent==agent) {
            principal=b.principal; pin.endpoint=e.memory; ++e.memory_active; pin.runtime=runtime; return NA_OK;
        }
        return NA_INVALID_HANDLE;
    });
}
bool same_domain(const storage::Principal& a,const storage::Principal& b) {
    return a.host==b.host&&a.instance==b.instance&&a.world==b.world&&a.direction==b.direction&&a.permissions==b.permissions;
}
#endif
na_status copy_text(const char* value, char* buffer, uint32_t capacity, uint32_t* required) noexcept {
    if (!required || (!buffer && capacity)) return NA_INVALID_ARGUMENT;
    const auto size = static_cast<uint32_t>(std::strlen(value) + 1);
    *required = size;
    if (capacity < size) { if (buffer && capacity) buffer[0] = 0; return NA_BUFFER_TOO_SMALL; }
    std::memcpy(buffer, value, size);
    return NA_OK;
}
}

#ifdef NA_WITH_OBSERVABILITY
void trace_capture(observability::Call& trace) {
    if(!trace)return;
    with_entry(trace.event.runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle)return NA_NOT_FOUND;
        if(!trace.event.agent&&trace.event.object){na_action_info a{};if(!e.lifecycle->action_get(trace.event.object,a)){trace.event.agent=a.agent;trace.event.action_id=a.action_id;trace.event.state=a.state;}}
        if(!trace.event.agent&&trace.event.object&&e.scheduler){sched::Work w;sched::Snapshot s;if(e.scheduler->pool.describe(trace.event.object,w,s)==sched::Code::ok)trace.event.agent=w.context.agent;}
        na_agent_info a{};na_host_info h{};
        if(trace.event.agent&&!e.lifecycle->agent_info(trace.event.agent,a)){e.lifecycle->host_info(a.host,h);trace.context(a,h);
#ifdef NA_WITH_POLICIES
            if(e.policies){na_policy_state state{};if(!e.policies->peek(a.agent,state))trace.event.node=state.node;}
#endif
        }
        return NA_OK;
    });
}
#endif
extern "C" {
na_status NA_CALL na_abi_version(uint32_t* major, uint32_t* minor) noexcept {
    if (!major || !minor) return NA_INVALID_ARGUMENT;
    *major = NA_ABI_MAJOR; *minor = NA_ABI_MINOR; return NA_OK;
}
na_status NA_CALL na_get_version(char* buffer, uint32_t capacity, uint32_t* required) noexcept { return copy_text(version(), buffer, capacity, required); }
na_status NA_CALL na_error_name(na_status code, char* buffer, uint32_t capacity, uint32_t* required) noexcept {
    if (code > NA_OPERATION_CANCELLED) return NA_INVALID_ARGUMENT;
    return copy_text(error_name(static_cast<ErrorCode>(code)), buffer, capacity, required);
}
na_status NA_CALL na_monotonic_ns(uint64_t* result) noexcept {
    if (!result) return NA_INVALID_ARGUMENT;
    *result = monotonic_time_ns(); return NA_OK;
}
na_status NA_CALL na_runtime_create(const na_runtime_config* config, na_handle* result) noexcept {
    if (!result) return NA_INVALID_ARGUMENT;
    *result = 0;
    if (!config || config->struct_size < sizeof(*config)) return NA_INVALID_ARGUMENT;
    if (config->abi_major != NA_ABI_MAJOR || config->abi_minor > NA_ABI_MINOR) return NA_UNSUPPORTED_VERSION;
    return protect([&]() -> na_status {
        std::lock_guard<detail::MetadataMutex> guard(registry_mutex);
        for (auto& entry : registry) if (!entry.runtime&&!entry.active) {
            const auto id=detail::new_handle(detail::HandleKind::runtime);
            auto runtime = std::make_unique<Runtime>(RuntimeConfig{config->max_agents});
            entry.runtime = std::move(runtime); entry.id = id;
            *result = entry.id; return NA_OK;
        }
        return NA_CAPACITY_EXCEEDED;
    });
}
na_status NA_CALL na_runtime_destroy(na_handle handle) noexcept {
    const auto destroyed=protect([&]() -> na_status {
        std::shared_ptr<MemoryEndpoint> retired; std::unique_ptr<SchedulerEndpoint> retired_scheduler;
        std::unique_ptr<detail::Lifecycle> retired_lifecycle; std::unique_ptr<Runtime> retired_runtime;
        EntryPin pin; const auto admitted=admit_entry(handle,pin); if(admitted) return admitted;
        {
            // Wait for a short metadata operation outside the registry. Calls
            // queued behind this destroy revalidate before touching Runtime.
            std::lock_guard<detail::MetadataMutex> metadata(pin.entry->metadata_mutex);
            auto& entry=*pin.entry;
            if(entry.id!=handle||!entry.runtime) return NA_INVALID_HANDLE;
#ifdef NA_WITH_POLICIES
            if(entry.policies&&entry.policies->busy()) return NA_BUSY;
#endif
            std::lock_guard<detail::MetadataMutex> guard(registry_mutex);
            // Pure scheduler admission no longer acquires metadata_mutex.
            // Check its pin count while holding the admission lock as well.
            if(entry.memory_active||entry.memory_opening||entry.scheduler_active||(entry.lifecycle&&entry.lifecycle->busy())||(entry.scheduler&&entry.scheduler->pool.stats().running)||(entry.perception&&entry.perception->busy())) return NA_BUSY;
            entry.perception.reset();
#ifdef NA_WITH_RECOVERY
            entry.recovery.reset();entry.recovery_host=0;
#endif
#ifdef NA_WITH_COOPERATION
            entry.cooperation.reset();
#endif
#ifdef NA_WITH_POLICIES
            entry.policies.reset();
#endif
            retired_scheduler=std::move(entry.scheduler); retired=std::move(entry.memory);
            retired_lifecycle=std::move(entry.lifecycle); retired_runtime=std::move(entry.runtime); entry.id=0;
        }
        retired_lifecycle.reset(); retired_runtime.reset(); retired_scheduler.reset(); retired.reset(); return NA_OK;
    });
#ifdef NA_WITH_OBSERVABILITY
    if(!destroyed)observability::close(handle);
#endif
    return destroyed;
}
na_status NA_CALL na_runtime_get_info(na_handle handle, na_runtime_info* info) noexcept {
    if (!info || info->struct_size < sizeof(*info)) return NA_INVALID_ARGUMENT;
    return with_entry(handle, [&](Entry& entry) -> na_status {
        const auto scheduler_bytes=entry.scheduler?entry.scheduler->pool.stats().reserved_bytes+sizeof(SchedulerEndpoint)+entry.scheduler->agents.capacity()*sizeof(SchedulerEndpoint::Tracked):0;
        na_perception_stats perception{}; if(entry.perception) entry.perception->stats(perception);
        std::size_t policy_bytes=0;
#ifdef NA_WITH_RECOVERY
        if(entry.recovery) policy_bytes+=entry.recovery->storage_bytes();
#endif
#ifdef NA_WITH_COOPERATION
        if(entry.cooperation) policy_bytes+=entry.cooperation->storage_bytes();
#endif
#ifdef NA_WITH_POLICIES
        if(entry.policies) policy_bytes+=entry.policies->storage_bytes();
#endif
#ifdef NA_WITH_OBSERVABILITY
        na_trace_stats trace_stats{};if(!observability::stats(handle,trace_stats))policy_bytes+=trace_stats.reserved_bytes;
#endif
        *info = {sizeof(*info), entry.runtime->capacity(), entry.runtime->reserved_storage_bytes()+(entry.lifecycle?entry.lifecycle->storage_bytes():0)+scheduler_bytes+perception.reserved_bytes+policy_bytes}; return NA_OK;
    });
}
na_status NA_CALL na_agent_reserve(na_handle handle, na_handle* result) noexcept {
    if (!result) return NA_INVALID_ARGUMENT;
    *result = 0;
    return with_runtime(handle, [&](Runtime& runtime) -> na_status { *result = runtime.reserve_agent_slot(); return NA_OK; });
}
na_status NA_CALL na_agent_release(na_handle handle, na_handle agent) noexcept {
    return with_entry(handle, [&](Entry& e) -> na_status { e.runtime->release_agent_slot(agent); refresh_scheduler(e); return NA_OK; });
}
na_status NA_CALL na_agent_is_active(na_handle handle, na_handle agent, uint32_t* result) noexcept {
    if (!result) return NA_INVALID_ARGUMENT;
    *result = 0;
    return with_runtime(handle, [&](Runtime& runtime) -> na_status { *result = runtime.is_agent_slot_active(agent) ? 1u : 0u; return NA_OK; });
}
na_status NA_CALL na_validate_protocol(const na_protocol_version* v) noexcept { return v ? static_cast<na_status>(validate_version(*v)) : static_cast<na_status>(NA_INVALID_ARGUMENT); }
na_status NA_CALL na_validate_capability(const na_capability* cap) noexcept { return cap ? static_cast<na_status>(validate_capability(*cap)) : static_cast<na_status>(NA_INVALID_ARGUMENT); }
na_status NA_CALL na_validate_action(const na_action* a, const na_capability* cap, const na_validation_context* ctx) noexcept {
    return a && ctx ? static_cast<na_status>(validate_action(*a, cap, *ctx)) : static_cast<na_status>(NA_INVALID_ARGUMENT);
}
na_status NA_CALL na_validate_observation(const na_observation* obs, const na_validation_context* ctx, uint64_t max_age_ns) noexcept {
    return obs && ctx ? static_cast<na_status>(validate_observation(*obs, *ctx, max_age_ns)) : static_cast<na_status>(NA_INVALID_ARGUMENT);
}
na_status NA_CALL na_host_attach(na_handle runtime,const na_host_config* config,na_handle* result) noexcept {
    if(!result) return NA_INVALID_ARGUMENT;
    *result=0;
    if(!config || config->struct_size<sizeof(*config)) return NA_INVALID_ARGUMENT;
    return with_lifecycle(runtime,[&](auto& life) { return life.attach(*config,*result); },true);
}
na_status NA_CALL na_host_detach(na_handle runtime,na_handle host) noexcept {
    return with_entry(runtime,[&](Entry& e)->na_status {
#ifdef NA_WITH_RECOVERY
        if(e.recovery&&e.recovery_host==host)return NA_BUSY;
#endif
        if(!e.lifecycle)return NA_INVALID_HANDLE;
        auto rc=e.lifecycle->detach(host);refresh_scheduler(e);return rc;
    });
}
na_status NA_CALL na_host_get_info(na_handle runtime,na_handle host,na_host_info* out) noexcept {
    if(!out || out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_lifecycle(runtime,[&](auto& life) { return life.host_info(host,*out); });
}
na_status NA_CALL na_host_event(na_handle runtime,na_handle host,const na_host_event_data* event) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,0,128,7);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!event || event->struct_size<sizeof(*event)) return NA_INVALID_ARGUMENT;
    return with_lifecycle(runtime,[&](auto& life) { return life.event(host,*event); },false,event->type!=NA_HOST_FRAME);

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace.event.host=host;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_session_create(na_handle runtime,na_handle host,const na_session_config* config,na_handle* result) noexcept {
    if(!result) return NA_INVALID_ARGUMENT;
    *result=0;
    if(!config || config->struct_size<sizeof(*config)) return NA_INVALID_ARGUMENT;
    return with_lifecycle(runtime,[&](auto& life) { return life.session_create(host,*config,*result); });
}
na_status NA_CALL na_session_destroy(na_handle runtime,na_handle session) noexcept { return with_lifecycle(runtime,[&](auto& life) { return life.session_destroy(session); },false,true); }
na_status NA_CALL na_agent_bind(na_handle runtime,na_handle session,const na_agent_binding* binding,na_handle* result) noexcept {
    if(!result) return NA_INVALID_ARGUMENT;
    *result=0;
    if(!binding || binding->struct_size<sizeof(*binding)) return NA_INVALID_ARGUMENT;
    return with_lifecycle(runtime,[&](auto& life) { return life.agent_bind(session,*binding,*result); });
}
na_status NA_CALL na_agent_unbind(na_handle runtime,na_handle agent) noexcept { return with_lifecycle(runtime,[&](auto& life) { return life.agent_unbind(agent); },false,true,agent); }
na_status NA_CALL na_agent_get_info(na_handle runtime,na_handle agent,na_agent_info* out) noexcept {
    if(!out || out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_lifecycle(runtime,[&](auto& life) { return life.agent_info(agent,*out); });
}
na_status NA_CALL na_agent_observe(na_handle runtime,na_handle agent,const na_observation* observation) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,100,2);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!observation || observation->struct_size<sizeof(*observation)) return NA_INVALID_ARGUMENT;
    return with_lifecycle(runtime,[&](auto& life) { return life.observe(agent,*observation); },false,true,agent);

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_dispatch_begin(na_handle runtime,na_handle agent,const na_adapter_request* request,na_dispatch* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,110,4);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out || out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    if(!request || request->struct_size<sizeof(*request)) return NA_INVALID_ARGUMENT;
    return with_lifecycle(runtime,[&](auto& life) { return life.begin(agent,*request,*out); });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.related=out->lease;trace.event.action_id=out->packet.action_id;}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_dispatch_check(na_handle runtime,na_handle lease) noexcept { return with_lifecycle(runtime,[&](auto& life) { return life.check(lease); }); }
na_status NA_CALL na_dispatch_end(na_handle runtime,na_handle lease,const na_command_reply* reply,na_adapter_response* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,lease,111,4);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out || out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out); out->state=NA_OUTCOME_UNKNOWN;
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle) return NA_INVALID_HANDLE;
        const auto code=e.lifecycle->end(lease,reply,*out);
        if(out->observation.sequence) refresh_scheduler_agent(e,out->observation.identity.agent_id);
        return code;
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_perception_open(na_handle runtime,na_handle host,const na_perception_config* c) noexcept {
    if(!c||c->struct_size<sizeof(*c)||!c->frames||c->frames>32||!c->leases||c->leases>32||!c->per_agent_frames||c->per_agent_frames>4||c->per_agent_frames>c->frames||c->enable_images>1||c->max_image_bytes>NA_PERCEPTION_IMAGE_MAX||c->total_image_bytes>8388608u||c->reserved||!c->max_age_ns||c->max_age_ns>60000000000ULL||c->max_alignment_skew_ns>5000000ULL) return NA_INVALID_ARGUMENT;
    if(c->enable_images&&(!c->max_image_bytes||c->total_image_bytes<c->max_image_bytes)) return NA_INVALID_ARGUMENT;
#ifndef NA_WITH_VISION
    if(c->enable_images) return NA_UNSUPPORTED;
#endif
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle) return NA_INVALID_HANDLE;
        na_host_info h{}; auto rc=e.lifecycle->host_info(host,h); if(rc) return rc;
        if(!h.owner_thread) return NA_WRONG_THREAD;
        if(!h.connected) return NA_DISCONNECTED;
        if(e.perception) return NA_CONFLICT;
        e.perception=std::make_unique<detail::Perception>(*c,e.runtime->capacity()); return NA_OK;
    });
}
na_status NA_CALL na_perception_close(na_handle runtime,na_handle host) noexcept {
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle||!e.perception) return NA_INVALID_HANDLE;
        na_host_info h{}; const auto rc=e.lifecycle->host_info(host,h); if(rc) return rc;
        if(!h.owner_thread) return NA_WRONG_THREAD;
        if(e.perception->busy()) return NA_BUSY;
        e.perception.reset(); return NA_OK;
    });
}
na_status NA_CALL na_perception_publish(na_handle runtime,na_handle agent,const na_perception_frame* input,const uint8_t* pixels,uint32_t size,na_handle* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,112,2);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out) return NA_INVALID_ARGUMENT;
    *out=0; if(!input||input->struct_size<sizeof(*input)||size>NA_PERCEPTION_IMAGE_MAX||(size&&!pixels)) return NA_INVALID_ARGUMENT;
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle||!e.perception) return NA_INVALID_HANDLE;
        auto& p=*e.perception; p.prune(*e.lifecycle);
        na_agent_info a{}; na_validation_context ctx{}; std::uint64_t max_age=0;
        auto rc=e.lifecycle->perception_context(agent,a,ctx,max_age);
        na_perception_frame frame{};
        if(!rc) rc=p.prepare(*input,a,max_age,frame);
        if(!rc&&frame.kind==NA_EVENT_FRAME) {
            auto o=frame.observation; o.sampled_monotonic_ns=frame.sampled_monotonic_ns; o.state_count=frame.event_count;
            std::copy_n(frame.events,frame.event_count,o.state); rc=na_validate_observation(&o,&ctx,max_age);
        }
        if(!rc) rc=p.publish(frame,pixels,size,*out,*e.lifecycle);
        if(rc) p.reject(); else if(frame.kind==NA_SEMANTIC_FRAME) refresh_scheduler_agent(e,agent);
        return rc;
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out)trace.event.object=*out;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_perception_acquire(na_handle runtime,na_handle agent,na_handle frame,na_perception_view* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,frame,113,2);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle||!e.perception) return NA_INVALID_HANDLE;
        na_agent_info a{}; std::uint32_t direction=0; std::uint64_t team=0;
        const auto rc=e.lifecycle->memory_context(agent,a,direction,team); if(rc) return rc;
        return e.perception->acquire(agent,frame,a,*out);
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out)trace.event.related=out->lease;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_perception_read(na_handle runtime,na_handle lease,uint32_t offset,uint8_t* buffer,uint32_t size,uint32_t* copied) noexcept {
    if(!copied) return NA_INVALID_ARGUMENT;
    *copied=0; if((size&&!buffer)||size>NA_PERCEPTION_IMAGE_MAX) return NA_INVALID_ARGUMENT;
    std::shared_ptr<detail::Perception::Data> data;
    struct ReadPin {
        std::shared_ptr<detail::Perception::Budget> budget;
        ~ReadPin() { if(budget) budget->readers.fetch_sub(1); }
    } pin;
    const auto rc=with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle||!e.perception) return NA_INVALID_HANDLE;
        na_handle agent=0; if(!e.perception->leased(lease,agent)) return NA_INVALID_HANDLE;
        na_agent_info a{}; std::uint32_t direction=0; std::uint64_t team=0;
        auto status=e.lifecycle->memory_context(agent,a,direction,team); if(status) return status;
        e.perception->read(lease,data); status=e.perception->current(*data,a); if(status) return status;
        if(offset>data->pixels.size()||size>data->pixels.size()-offset) return NA_INVALID_ARGUMENT;
        pin.budget=data->budget; pin.budget->readers.fetch_add(1); return NA_OK;
    });
    if(rc) return rc;
    const auto begin=monotonic_time_ns();
    if(size) std::memcpy(buffer,data->pixels.data()+offset,size);
    const auto elapsed=monotonic_time_ns()-begin; *copied=size;
    // Data and its budget stay alive independently of the frame handle. No
    // metadata lock is held while copying bytes to an asynchronous consumer.
    with_entry(runtime,[&](Entry& e)->na_status { if(e.perception) e.perception->record_copy(size,elapsed); return NA_OK; });
    data.reset();
    return NA_OK;
}
na_status NA_CALL na_perception_complete(na_handle runtime,na_handle lease,const na_perception_output* input,na_perception_completion* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,lease,114,2);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out); out->result_status=NA_INVALID_HANDLE;
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle||!e.perception) return NA_INVALID_HANDLE;
        na_handle agent=0; if(!e.perception->leased(lease,agent)) return NA_INVALID_HANDLE;
        na_agent_info a{}; std::uint32_t direction=0; std::uint64_t team=0;
        const auto rc=e.lifecycle->memory_context(agent,a,direction,team);
        return e.perception->complete(lease,rc?nullptr:&a,input,*out);
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_perception_release(na_handle runtime,na_handle frame) noexcept {
    return with_entry(runtime,[&](Entry& e)->na_status { return e.perception?e.perception->release(frame):static_cast<na_status>(NA_INVALID_HANDLE); });
}
na_status NA_CALL na_perception_get_stats(na_handle runtime,na_handle host,na_perception_stats* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle||!e.perception) return NA_INVALID_HANDLE;
        na_host_info h{}; const auto rc=e.lifecycle->host_info(host,h); if(rc) return rc;
        e.perception->stats(*out); return NA_OK;
    });
}
na_status NA_CALL na_policy_load(na_handle runtime,na_handle agent,const na_policy_graph* graph) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,101,6);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!graph) return NA_INVALID_ARGUMENT;
#ifdef NA_WITH_POLICIES
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle) return NA_INVALID_HANDLE;
        if(!e.policies) e.policies=std::make_unique<detail::Policies>(e.runtime->capacity());
        return e.policies->load(agent,*graph,*e.lifecycle);
    });
#else
    (void)runtime; (void)agent; return NA_UNSUPPORTED;
#endif

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_policy_tick(na_handle runtime,na_handle agent,const na_policy_tick_input* input,na_policy_state* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,102,6);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out); if(!input) return NA_INVALID_ARGUMENT;
#ifdef NA_WITH_POLICIES
    return with_entry(runtime,[&](Entry& e)->na_status { return e.policies&&e.lifecycle?e.policies->tick(agent,*input,*out,*e.lifecycle):static_cast<na_status>(NA_NOT_FOUND); });
#else
    (void)runtime; (void)agent; return NA_UNSUPPORTED;
#endif

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.state=out->state;trace.event.node=out->node;trace.event.related=out->token;}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_policy_get(na_handle runtime,na_handle agent,na_policy_state* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
#ifdef NA_WITH_POLICIES
    return with_entry(runtime,[&](Entry& e)->na_status { return e.policies&&e.lifecycle?e.policies->get(agent,*out,*e.lifecycle):static_cast<na_status>(NA_NOT_FOUND); });
#else
    (void)runtime; (void)agent; return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_policy_resolve(na_handle runtime,na_handle agent,uint64_t token,uint32_t result) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,token,103,6);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

#ifdef NA_WITH_POLICIES
    return with_entry(runtime,[&](Entry& e)->na_status { return e.policies&&e.lifecycle?e.policies->resolve(agent,token,result,*e.lifecycle):static_cast<na_status>(NA_NOT_FOUND); });
#else
    (void)runtime; (void)agent; (void)token; (void)result; return NA_UNSUPPORTED;
#endif

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_policy_interrupt(na_handle runtime,na_handle agent) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,104,6);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

#ifdef NA_WITH_POLICIES
    return with_entry(runtime,[&](Entry& e)->na_status { return e.policies?e.policies->interrupt(agent):static_cast<na_status>(NA_NOT_FOUND); });
#else
    (void)runtime; (void)agent; return NA_UNSUPPORTED;
#endif

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_policy_restart(na_handle runtime,na_handle agent) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,105,6);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

#ifdef NA_WITH_POLICIES
    return with_entry(runtime,[&](Entry& e)->na_status { return e.policies&&e.lifecycle?e.policies->restart(agent,*e.lifecycle):static_cast<na_status>(NA_NOT_FOUND); });
#else
    (void)runtime; (void)agent; return NA_UNSUPPORTED;
#endif

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_policy_clear(na_handle runtime,na_handle agent) noexcept {
#ifdef NA_WITH_POLICIES
    return with_entry(runtime,[&](Entry& e)->na_status { return e.policies?e.policies->clear(agent):static_cast<na_status>(NA_NOT_FOUND); });
#else
    (void)runtime; (void)agent; return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_action_submit(na_handle runtime,na_handle agent,const na_action* input,na_handle* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,106,4);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out) return NA_INVALID_ARGUMENT;
    *out=0; if(!input) return NA_INVALID_ARGUMENT;
    return with_lifecycle(runtime,[&](detail::Lifecycle& l){ return l.action_submit(agent,*input,*out); });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.object=*out;if(input)trace.event.action_id=input->action_id;}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_action_get(na_handle runtime,na_handle action,na_action_info* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_lifecycle(runtime,[&](detail::Lifecycle& l){ return l.action_get(action,*out); });
}
na_status NA_CALL na_action_prepare(na_handle runtime,na_handle action,uint32_t operation,uint64_t deadline,na_dispatch* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,action,107,4);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_lifecycle(runtime,[&](detail::Lifecycle& l){ return l.action_prepare(action,operation,deadline,*out); });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.agent=out->agent;trace.event.related=out->lease;trace.event.action_id=out->packet.action_id;}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_action_complete(na_handle runtime,na_handle lease,const na_command_reply* reply,na_action_info* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,lease,108,4);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_lifecycle(runtime,[&](detail::Lifecycle& l){ return l.action_complete(lease,reply,*out); });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.agent=out->agent;trace.event.object=out->action;trace.event.state=out->state;trace.event.action_id=out->action_id;}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_action_cancel(na_handle runtime,na_handle action) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,action,109,4);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    return with_lifecycle(runtime,[&](detail::Lifecycle& l){ return l.action_cancel(action); });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_action_export(na_handle runtime,na_handle action,na_action_snapshot* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_lifecycle(runtime,[&](detail::Lifecycle& l){ return l.action_export(action,*out); });
}
na_status NA_CALL na_action_recover(na_handle runtime,na_handle action,const na_action_snapshot* snapshot) noexcept {
    if(!snapshot) return NA_INVALID_ARGUMENT;
    return with_lifecycle(runtime,[&](detail::Lifecycle& l){ return l.action_recover(action,*snapshot); });
}
na_status NA_CALL na_action_release(na_handle runtime,na_handle action) noexcept {
    return with_lifecycle(runtime,[&](detail::Lifecycle& l){ return l.action_release(action); });
}
na_status NA_CALL na_action_batch(na_handle runtime,const na_action_batch_request* request,na_action_batch_result* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    if(!request||request->struct_size<sizeof(*request)||!request->count||request->count>NA_ACTION_BATCH_MAX||request->reserved0||request->reserved1) return NA_INVALID_ARGUMENT;
    for(std::uint32_t i=0;i<request->count;++i) {
        const auto& s=request->steps[i]; out->items[i].status=NA_OPERATION_CANCELLED; out->items[i].operation=s.operation;
        if(s.operation<NA_ACTION_SUBMIT||s.operation>NA_ACTION_RELEASE||s.reserved||s.flags>1||(s.flags&&s.operation!=NA_ACTION_COMPLETE&&s.operation!=NA_ACTION_RECOVER)) return NA_INVALID_ARGUMENT;
    }
    const auto result=with_lifecycle(runtime,[&](detail::Lifecycle& l)->na_status {
        na_handle action=0,lease=0; const na_action_snapshot* snapshot=nullptr;
        for(std::uint32_t i=0;i<request->count;++i) {
            const auto& s=request->steps[i]; auto& item=out->items[i]; na_status code=NA_INVALID_ARGUMENT;
            const auto target=s.target?s.target:((s.operation==NA_ACTION_CHECK||s.operation==NA_ACTION_COMPLETE)?lease:action);
#ifdef NA_WITH_OBSERVABILITY
            const unsigned trace_op=s.operation==NA_ACTION_SUBMIT?106u:s.operation==NA_ACTION_PREPARE?107u:s.operation==NA_ACTION_COMPLETE?108u:s.operation==NA_ACTION_CANCEL?109u:129u;
            observability::Call trace(runtime,s.operation==NA_ACTION_SUBMIT?s.target:0,target,trace_op,NA_TRACE_SUBMIT);
            na_action_info trace_action{};
            if(trace){l.action_get(target,trace_action);na_agent_info a{};na_host_info h{};if(!l.agent_info(trace.event.agent?trace.event.agent:trace_action.agent,a)){l.host_info(a.host,h);trace.context(a,h);}trace.event.action_id=trace_action.action_id;}
#endif
            switch(s.operation) {
            case NA_ACTION_SUBMIT:code=l.action_submit(s.target,s.input.request,item.action); if(!code) action=item.action;break;
            case NA_ACTION_GET:code=l.action_get(target,item.info);break;
            case NA_ACTION_PREPARE:code=l.action_prepare(target,s.adapter_operation,s.deadline_monotonic_ns,item.output.dispatch); if(!code) lease=item.output.dispatch.lease;break;
            case NA_ACTION_CHECK:code=l.check(target);break;
            case NA_ACTION_COMPLETE:code=l.action_complete(target,s.flags?nullptr:&s.input.reply,item.info); if(item.info.action) action=item.info.action;break;
            case NA_ACTION_CANCEL:code=l.action_cancel(target);break;
            case NA_ACTION_EXPORT:code=l.action_export(target,item.output.snapshot,false); if(!code) snapshot=&item.output.snapshot;break;
            case NA_ACTION_RECOVER:code=s.flags?(snapshot?l.action_recover(target,*snapshot,true):static_cast<na_status>(NA_INVALID_ARGUMENT)):l.action_recover(target,s.input.snapshot);break;
            case NA_ACTION_RELEASE:code=l.action_release(target);break;
            default:break;
            }
            if(s.operation==NA_ACTION_COMPLETE) item.action=item.info.action;
            else if(s.operation!=NA_ACTION_SUBMIT) item.action=s.operation==NA_ACTION_CHECK?action:target;
            item.status=code; out->completed=i+1;
#ifdef NA_WITH_OBSERVABILITY
            if(trace){
                if(item.info.action)trace_action=item.info;else if(item.action)l.action_get(item.action,trace_action);
                trace.event.object=item.action;trace.event.action_id=trace_action.action_id;trace.event.state=trace_action.state;
                if(s.operation==NA_ACTION_PREPARE)trace.event.related=item.output.dispatch.lease;
                if(s.operation==NA_ACTION_COMPLETE)trace.event.related=target;
                na_agent_info a{};na_host_info h{};if(!l.agent_info(trace.event.agent?trace.event.agent:trace_action.agent,a)){l.host_info(a.host,h);trace.context(a,h);}trace.finish(code);
            }
#endif
            if(code) return code;
            if(s.operation!=NA_ACTION_CHECK&&s.operation!=NA_ACTION_COMPLETE&&s.operation!=NA_ACTION_SUBMIT) action=target;
        }
        return NA_OK;
    });
    for(std::uint32_t i=0;i<out->completed;++i) if(out->items[i].operation==NA_ACTION_EXPORT&&!out->items[i].status) out->items[i].output.snapshot.checksum=detail::Lifecycle::snapshot_checksum(out->items[i].output.snapshot);
    return result;
}
na_status NA_CALL na_scheduler_open(na_handle runtime,na_handle host,const na_scheduler_config* config) noexcept {
    if(!config||config->struct_size<sizeof(*config)||config->reserved0||config->reserved1) return NA_INVALID_ARGUMENT;
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle) return NA_INVALID_HANDLE;
        na_host_info info{}; auto rc=e.lifecycle->host_info(host,info); if(rc) return rc;
        if(!info.owner_thread) return NA_WRONG_THREAD;
        if(!info.connected) return NA_DISCONNECTED;
        if(config->agents>e.runtime->capacity()) return NA_INVALID_ARGUMENT;
        auto c=*config; c.struct_size=sizeof(c);
        if(e.scheduler&&std::memcmp(&e.scheduler->config,&c,sizeof(c))) return NA_CONFLICT;
        if(!e.scheduler) {
            auto endpoint=std::make_unique<SchedulerEndpoint>(c);
            rc=schedule_status(endpoint->pool.attach(host)); if(rc) return rc;
            endpoint->hosts[0]=host;
            std::lock_guard<detail::MetadataMutex> guard(registry_mutex);
            e.scheduler=std::move(endpoint); return NA_OK;
        }
        rc=schedule_status(e.scheduler->pool.attach(host)); if(rc) return rc;
        if(!e.scheduler->has_host(host)) for(auto& h:e.scheduler->hosts) if(!h) { h=host; break; }
        return NA_OK;
    });
}
na_status NA_CALL na_scheduler_close(na_handle runtime,na_handle host) noexcept {
    return protect([&]()->na_status {
        std::unique_ptr<SchedulerEndpoint> retired;
        const auto rc=with_entry(runtime,[&](Entry& e)->na_status {
            if(!e.scheduler||!e.scheduler->has_host(host)) return NA_INVALID_HANDLE;
            refresh_scheduler(e); auto& endpoint=*e.scheduler;
            // Serialize final pin check and endpoint retirement with admission.
            // Queue calls release their queue lock before dropping their pin.
            std::lock_guard<detail::MetadataMutex> guard(registry_mutex);
            const bool retire=endpoint.pool.stats().host_count>1||!e.scheduler_active;
            const auto code=schedule_status(endpoint.pool.close_host(host,retire)); if(code) return code;
            endpoint.agents.erase(std::remove_if(endpoint.agents.begin(),endpoint.agents.end(),[&](const auto& a) { return a.host==host; }),endpoint.agents.end());
            for(auto& h:endpoint.hosts) if(h==host) h=0;
            if(!endpoint.pool.stats().host_count) retired=std::move(e.scheduler);
            return NA_OK;
        });
        retired.reset(); return rc;
    });
}
na_status NA_CALL na_scheduler_stats(na_handle runtime,na_handle host,na_scheduler_stats_data* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_scheduler(runtime,[&](SchedulerEndpoint& e)->na_status {
        if(!e.has_host(host)) return NA_INVALID_HANDLE;
        const auto s=e.pool.stats();
        *out={sizeof(*out),s.host_count,s.outstanding,s.queued,s.running,s.ready,s.outstanding_peak,s.running_peak,s.ready_peak,s.cpu_running,s.inference_running,0,s.admitted,s.released,s.rejected,s.reserved_bytes}; return NA_OK;
    });
}
na_status NA_CALL na_schedule_submit(na_handle runtime,na_handle agent,const na_schedule_request* request,na_handle* task) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,115,7);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!task) return NA_INVALID_ARGUMENT;
    *task=0;
    if(!request||request->struct_size<sizeof(*request)||request->input_size>NA_TASK_BYTES||request->lane>1) return NA_INVALID_ARGUMENT;
    return protect([&]()->na_status {
        SchedulerPin pin;
        auto rc=admit_scheduler(runtime,pin); if(rc) return rc;
        auto& endpoint=*pin.endpoint;
        sched::Request r; r.agent=agent; r.observation=request->observation_sequence; r.deadline_ns=request->deadline_monotonic_ns; r.budget_ns=request->budget_ns;
        r.lane=static_cast<sched::Lane>(request->lane); r.priority=request->priority; r.input.size=request->input_size;
        std::copy_n(request->input,request->input_size,r.input.bytes.begin());
        na_agent_info info{};
        {
            auto& e=*pin.entry; std::lock_guard<detail::MetadataMutex> metadata(e.metadata_mutex);
            if(!e.lifecycle) return NA_INVALID_HANDLE;
            std::uint32_t direction=0; std::uint64_t team=0;
            rc=e.lifecycle->memory_context(agent,info,direction,team); if(rc) return rc;
            if(!endpoint.has_host(info.host)) return NA_INVALID_HANDLE;
            if(!info.observation_sequence) return NA_STALE_OBSERVATION;
            if(request->lane==NA_INFERENCE_LANE&&!endpoint.config.inference_workers) return NA_UNSUPPORTED;
            const bool tracked=std::any_of(endpoint.agents.begin(),endpoint.agents.end(),[&](const auto& a) { return a.agent==agent; });
            if(!tracked) {
                // First registration is atomic with Lifecycle updates. Once
                // tracked, every observation/lifetime change synchronizes this
                // queue before metadata is released; submit never restores it.
                rc=schedule_status(endpoint.pool.sync(schedule_context(info),info.paused!=0)); if(rc) return rc;
                rc=schedule_status(endpoint.pool.submit(r,*task,info.host));
                if(rc) endpoint.pool.invalidate(agent); else endpoint.agents.push_back({agent,info.host});
                return rc;
            }
        }
        // Queue admission revalidates current identity/observation after any
        // concurrent Lifecycle change, without holding Runtime metadata.
        return schedule_status(endpoint.pool.submit(r,*task,info.host));
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&task)trace.event.object=*task;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_schedule_batch(na_handle runtime,const na_schedule_batch_request* request,na_schedule_batch_result* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    if(!request||request->struct_size<sizeof(*request)||!request->count||request->count>NA_SCHEDULE_BATCH_MAX||request->reserved||request->operation<NA_SCHEDULE_BATCH_SUBMIT||request->operation>NA_SCHEDULE_BATCH_RELEASE) return NA_INVALID_ARGUMENT;
    return protect([&]()->na_status {
        SchedulerPin pin; auto rc=admit_scheduler(runtime,pin); if(rc) return rc;
        auto& endpoint=*pin.endpoint;
        if(request->operation==NA_SCHEDULE_BATCH_SUBMIT) {
            std::array<sched::Request,NA_SCHEDULE_BATCH_MAX> prepared;
            std::array<na_agent_info,NA_SCHEDULE_BATCH_MAX> infos{};
            std::array<bool,NA_SCHEDULE_BATCH_MAX> deferred{};
            bool wake_cpu=false,wake_inference=false;
            auto submit=[&](std::uint32_t i)->na_status {
#ifdef NA_WITH_OBSERVABILITY
                observability::Call trace(runtime,request->targets[i],0,130,NA_TRACE_LIFECYCLE);
                if(trace){na_host_info h{};trace.context(infos[i],h);}
#endif
                auto& item=out->items[i];const auto status=schedule_status(endpoint.pool.submit(prepared[i],item.task,infos[i].host,false));
#ifdef NA_WITH_OBSERVABILITY
                if(trace){trace.event.object=item.task;trace.finish(status);}
#endif
                return status;
            };
            for(std::uint32_t i=0;i<request->count;++i) {
                const auto& input=request->requests[i]; auto& item=out->items[i];
                if(input.struct_size<sizeof(input)||input.input_size>NA_TASK_BYTES||input.lane>1) { item.status=NA_INVALID_ARGUMENT; continue; }
                auto& r=prepared[i]; r.agent=request->targets[i]; r.observation=input.observation_sequence; r.deadline_ns=input.deadline_monotonic_ns; r.budget_ns=input.budget_ns;
                r.lane=static_cast<sched::Lane>(input.lane); r.priority=input.priority; r.input.size=input.input_size;
                std::copy_n(input.input,input.input_size,r.input.bytes.begin());
            }
            {
                auto& entry=*pin.entry; std::lock_guard<detail::MetadataMutex> metadata(entry.metadata_mutex);
                if(!entry.lifecycle) return NA_INVALID_HANDLE;
                for(std::uint32_t i=0;i<request->count;++i) {
                    auto& item=out->items[i]; if(item.status) continue;
                    std::uint32_t direction=0; std::uint64_t team=0;
                    item.status=entry.lifecycle->memory_context(request->targets[i],infos[i],direction,team); if(item.status) continue;
                    if(!endpoint.has_host(infos[i].host)) { item.status=NA_INVALID_HANDLE; continue; }
                    if(!infos[i].observation_sequence) { item.status=NA_STALE_OBSERVATION; continue; }
                    if(request->requests[i].lane==NA_INFERENCE_LANE&&!endpoint.config.inference_workers) { item.status=NA_UNSUPPORTED; continue; }
                    const bool tracked=std::any_of(endpoint.agents.begin(),endpoint.agents.end(),[&](const auto& a){ return a.agent==request->targets[i]; });
                    if(tracked) { deferred[i]=true; continue; }
                    item.status=schedule_status(endpoint.pool.sync(schedule_context(infos[i]),infos[i].paused!=0)); if(item.status) continue;
                    item.status=submit(i);
                    if(item.status) endpoint.pool.invalidate(request->targets[i]);
                    else endpoint.agents.push_back({request->targets[i],infos[i].host});
                }
            }
            // Revalidate queue context after all possible concurrent lifecycle
            // publications, just like the existing individual submit path.
            for(std::uint32_t i=0;i<request->count;++i) {
                auto& item=out->items[i];
                if(deferred[i]) item.status=submit(i);
                if(!item.status) { if(request->requests[i].lane==NA_CPU_LANE) wake_cpu=true; else wake_inference=true; }
            }
            if(wake_cpu) endpoint.pool.notify_workers(sched::Lane::cpu);
            if(wake_inference) endpoint.pool.notify_workers(sched::Lane::inference);
        } else for(std::uint32_t i=0;i<request->count;++i) {
            auto& item=out->items[i];
            if(request->operation==NA_SCHEDULE_BATCH_RELEASE) item.status=schedule_status(endpoint.pool.release(request->targets[i]));
            else {
                item.completion.struct_size=sizeof(item.completion); sched::Completion completion;
                item.status=schedule_status(endpoint.pool.take(request->targets[i],completion));
                if(!item.status) {
                    item.task=completion.work.ticket; item.completion.info=task_info(completion.work,completion.snapshot);
                    item.completion.output_size=completion.output.size;
                    std::copy_n(completion.output.bytes.begin(),completion.output.size,item.completion.output);
                }
            }
        }
        out->completed=request->count; return NA_OK;
    });
}
na_status NA_CALL na_schedule_claim(na_handle runtime,uint32_t flags,na_task_work* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,0,116,7);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out||out->struct_size<sizeof(*out)||(flags&~(NA_SCHEDULE_WAIT|1u))) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    const auto lane=flags&1u;
    return with_scheduler(runtime,[&](SchedulerEndpoint& e)->na_status {
        const auto immediate=claim_task(e,lane,*out);
        if(immediate!=NA_BUSY||!(flags&NA_SCHEDULE_WAIT)) return immediate;
        const auto ready=e.pool.wait_for_work(static_cast<sched::Lane>(lane),25000000);
        if(ready!=sched::Code::ok&&ready!=sched::Code::busy) return schedule_status(ready);
        return claim_task(e,lane,*out);
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.object=out->info.task;trace.event.related=out->lease;trace.event.state=out->info.state;trace_capture(trace);trace.timing(NA_TRACE_QUEUE,out->info.started_monotonic_ns-out->info.submitted_monotonic_ns);}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_schedule_check(na_handle runtime,na_handle lease) noexcept {
    return with_scheduler(runtime,[&](SchedulerEndpoint& e) { return schedule_status(e.pool.check(lease)); });
}
na_status NA_CALL na_schedule_complete(na_handle runtime,na_handle lease,const na_task_result* result) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,lease,117,7);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!result||result->struct_size<sizeof(*result)||result->output_size>NA_TASK_BYTES||result->reserved||(result->result_status!=NA_OK&&result->result_status!=NA_INTERNAL_ERROR)) return NA_INVALID_ARGUMENT;
    return with_scheduler(runtime,[&](SchedulerEndpoint& e) {
        sched::Buffer b; b.size=result->output_size; std::copy_n(result->output,b.size,b.bytes.begin());
        return schedule_status(e.pool.complete(lease,result->result_status==NA_OK?sched::Code::ok:sched::Code::execution_failed,b));
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&trace.event.object){na_task_info i{};i.struct_size=sizeof(i);if(!na_schedule_get(runtime,trace.event.object,&i)){trace.event.state=i.state;trace.timing(i.lane==NA_INFERENCE_LANE?NA_TRACE_INFERENCE:NA_TRACE_POLICY,i.finished_monotonic_ns-i.started_monotonic_ns,i.result_status);}}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_schedule_cancel(na_handle runtime,na_handle task) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,task,118,7);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    return with_scheduler(runtime,[&](SchedulerEndpoint& e) { return schedule_status(e.pool.cancel(task)); });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_schedule_get(na_handle runtime,na_handle task,na_task_info* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_scheduler(runtime,[&](SchedulerEndpoint& e)->na_status {
        sched::Work w; sched::Snapshot s; auto rc=e.pool.describe(task,w,s); if(rc!=sched::Code::ok) return schedule_status(rc);
        *out=task_info(w,s); return NA_OK;
    });
}
na_status NA_CALL na_schedule_take(na_handle runtime,na_handle host,na_task_completion* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,0,119,7);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return with_scheduler(runtime,[&](SchedulerEndpoint& e)->na_status {
        sched::Completion c; auto rc=e.pool.take(host,c); if(rc!=sched::Code::ok) return schedule_status(rc);
        out->info=task_info(c.work,c.snapshot); out->output_size=c.output.size; std::copy_n(c.output.bytes.begin(),c.output.size,out->output); return NA_OK;
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.object=out->info.task;trace.event.state=out->info.state;}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_schedule_release(na_handle runtime,na_handle task) noexcept {
    return with_scheduler(runtime,[&](SchedulerEndpoint& e) { return schedule_status(e.pool.release(task)); });
}
#ifdef NA_WITH_PERSISTENCE
na_status NA_CALL na_memory_open(na_handle runtime,na_handle host,const na_memory_config* config) noexcept {
    if(!config||config->struct_size<sizeof(*config)||config->flags||config->reserved||!config->directory[0]||!std::memchr(config->directory,0,sizeof(config->directory))) return NA_INVALID_ARGUMENT;
    return protect([&]()->na_status {
        MemoryPin pin; na_host_info original{}; std::size_t capacity=0;
        auto rc=with_entry(runtime,[&](Entry& e)->na_status {
            auto code=memory_host(e,host,true,original); if(code) return code;
            if(e.memory||e.memory_opening) return NA_BUSY;
            e.memory_opening=true; ++e.memory_active; pin.runtime=runtime; pin.opening=true; capacity=e.runtime->capacity(); return NA_OK;
        });
        if(rc) return rc;
        storage::Config c; c.directory=std::filesystem::u8path(config->directory); if(config->max_entries) c.max_entries=config->max_entries;
        auto endpoint=std::make_shared<MemoryEndpoint>(std::move(c),capacity);
        return with_entry(runtime,[&](Entry& e)->na_status {
            na_host_info current{}; auto code=memory_host(e,host,true,current); if(code) return code;
            if(current.world_generation!=original.world_generation) return NA_STALE_WORLD;
            e.memory=std::move(endpoint); return NA_OK;
        });
    });
}
na_status NA_CALL na_memory_close(na_handle runtime,na_handle host) noexcept {
    return protect([&]()->na_status {
        std::shared_ptr<MemoryEndpoint> retired;
        auto rc=with_entry(runtime,[&](Entry& e)->na_status {
            na_host_info info{}; auto code=memory_host(e,host,true,info); if(code) return code;
            if(e.memory_active||e.memory_opening) return NA_BUSY;
            if(!e.memory) return NA_INVALID_HANDLE;
            retired=std::move(e.memory); return NA_OK;
        });
        retired.reset(); return rc;
    });
}
na_status NA_CALL na_memory_bind(na_handle runtime,na_handle agent,const na_memory_identity* identity) noexcept {
    if(!identity||identity->struct_size<sizeof(*identity)||identity->reserved||!identity->session_key||!identity->actor_key) return NA_INVALID_ARGUMENT;
    return with_entry(runtime,[&](Entry& e)->na_status {
        if(!e.lifecycle) return NA_INVALID_HANDLE;
        na_agent_info info{}; storage::Principal p;
        auto rc=e.lifecycle->memory_context(agent,info,p.direction,p.team); if(rc) return rc;
        if(!info.owner_thread) return NA_WRONG_THREAD;
        if((p.direction==NA_QA_DIRECTION&&!(info.permissions&NA_QA))||(p.direction==NA_TEAMMATE_DIRECTION&&!(info.permissions&NA_TEAM))) return NA_PERMISSION_DENIED;
        if(e.memory_opening) return NA_BUSY;
        if(!e.memory) return NA_INVALID_HANDLE;
        p.host=info.identity.host_id; p.instance=info.identity.instance_id; p.world=info.identity.world_generation;
        p.session=identity->session_key; p.actor=identity->actor_key; p.permissions=info.permissions;
        auto& bindings=e.memory->bindings;
        for(auto it=bindings.begin();it!=bindings.end();) {
            na_agent_info other{}; if(e.lifecycle->agent_info(it->agent,other)) it=bindings.erase(it); else ++it;
        }
        for(const auto& b:bindings) {
            if(b.agent==agent) return b.principal.session==p.session&&b.principal.actor==p.actor?NA_OK:NA_CONFLICT;
            if(b.session==info.session&&b.principal.session!=p.session) return NA_CONFLICT;
            if(same_domain(b.principal,p)&&b.principal.session==p.session) {
                if(b.session!=info.session||b.principal.actor==p.actor) return NA_CONFLICT;
            }
        }
        if(bindings.size()>=e.runtime->capacity()) return NA_CAPACITY_EXCEEDED;
        bindings.push_back({agent,info.session,p}); return NA_OK;
    });
}
na_status NA_CALL na_memory_put(na_handle runtime,na_handle agent,const na_memory_update* update,na_memory_receipt* out) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,agent,0,120,5);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    if(!update||update->struct_size<sizeof(*update)||update->value_size>NA_MEMORY_VALUE_BYTES||!std::memchr(update->key,0,sizeof(update->key))) return NA_INVALID_ARGUMENT;
    if(std::strncmp(update->key,"n14.",4)==0)return NA_PERMISSION_DENIED;
    return protect([&]()->na_status {
        MemoryPin pin; storage::Principal p; auto rc=pin_agent(runtime,agent,update->scope,pin,p); if(rc) return rc;
        auto result=pin.endpoint->store.put(p,static_cast<storage::Scope>(update->scope),update->key,{update->data,update->data+update->value_size},update->expected_version,static_cast<storage::Tier>(update->tier));
        out->version=result.version; out->sequence=result.sequence; out->lock_wait_ns=result.lock_wait_ns; return memory_status(result.code);
    });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_memory_get(na_handle runtime,na_handle agent,const na_memory_query* query,na_memory_value* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    if(!query||query->struct_size<sizeof(*query)||!std::memchr(query->key,0,sizeof(query->key))) return NA_INVALID_ARGUMENT;
    return protect([&]()->na_status {
        MemoryPin pin; storage::Principal p; auto rc=pin_agent(runtime,agent,query->scope,pin,p); if(rc) return rc;
        storage::Value value; rc=memory_status(pin.endpoint->store.get(p,static_cast<storage::Scope>(query->scope),query->key,value)); if(rc) return rc;
        out->tier=static_cast<std::uint32_t>(value.tier); out->value_size=static_cast<std::uint32_t>(value.bytes.size()); out->durable=value.durable;
        out->version=value.version; out->sequence=value.sequence; std::copy(value.bytes.begin(),value.bytes.end(),out->data); return NA_OK;
    });
}
na_status NA_CALL na_memory_stats(na_handle runtime,na_handle host,na_memory_stats_data* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={}; out->struct_size=sizeof(*out);
    return protect([&]()->na_status {
        MemoryPin pin; auto rc=pin_host(runtime,host,false,pin); if(rc) return rc;
        const auto s=pin.endpoint->store.stats();
        *out={sizeof(*out),memory_status(s.health),s.accepted,s.durable_sequence,s.last_sequence,s.ordinary_pending,s.critical_pending,s.ordinary_peak,s.critical_peak,s.rejected,s.journal_bytes,s.checkpoint_bytes,s.entries,s.oldest_pending_ns,s.max_persist_ns,s.flushes}; return NA_OK;
    });
}
na_status NA_CALL na_memory_flush(na_handle runtime,na_handle host) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,0,121,5);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    return protect([&]()->na_status { MemoryPin pin; auto rc=pin_host(runtime,host,true,pin); return rc?rc:memory_status(pin.endpoint->store.barrier()); });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace.event.host=host;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_memory_checkpoint(na_handle runtime,na_handle host) noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(runtime,0,0,122,5);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    return protect([&]()->na_status { MemoryPin pin; auto rc=pin_host(runtime,host,true,pin); return rc?rc:memory_status(pin.endpoint->store.checkpoint()); });

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace.event.host=host;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
#else
na_status NA_CALL na_memory_open(na_handle,na_handle,const na_memory_config*) noexcept { return NA_UNSUPPORTED; }
na_status NA_CALL na_memory_close(na_handle,na_handle) noexcept { return NA_UNSUPPORTED; }
na_status NA_CALL na_memory_bind(na_handle,na_handle,const na_memory_identity*) noexcept { return NA_UNSUPPORTED; }
na_status NA_CALL na_memory_put(na_handle,na_handle,const na_memory_update*,na_memory_receipt* out) noexcept { if(out&&out->struct_size>=sizeof(*out)) { *out={}; out->struct_size=sizeof(*out); } return NA_UNSUPPORTED; }
na_status NA_CALL na_memory_get(na_handle,na_handle,const na_memory_query*,na_memory_value* out) noexcept { if(out&&out->struct_size>=sizeof(*out)) { *out={}; out->struct_size=sizeof(*out); } return NA_UNSUPPORTED; }
na_status NA_CALL na_memory_stats(na_handle,na_handle,na_memory_stats_data* out) noexcept { if(out&&out->struct_size>=sizeof(*out)) { *out={}; out->struct_size=sizeof(*out); } return NA_UNSUPPORTED; }
na_status NA_CALL na_memory_flush(na_handle,na_handle) noexcept { return NA_UNSUPPORTED; }
na_status NA_CALL na_memory_checkpoint(na_handle,na_handle) noexcept { return NA_UNSUPPORTED; }
#endif

#if defined(NA_WITH_PERSISTENCE) && defined(NA_WITH_LEARNING)
na_status NA_CALL na_memory_review_proposal(na_handle runtime,na_handle agent,const na_memory_proposal* q,const na_memory_rule* rule,uint32_t decision,na_memory_review* out) noexcept {
    if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    if(!q||!rule||q->struct_size!=sizeof(*q)||rule->struct_size!=sizeof(*rule)||q->reserved||rule->reserved||!q->key_id||q->key_id>1000000||q->key_id!=rule->key_id||!q->proposal_id||!q->source_revision||!q->world_generation||!q->observation_sequence||q->source<1||q->source>3||(rule->source_mask&~7u)||!learning::finite(q->value)||!learning::finite(rule->minimum)||!learning::finite(rule->maximum)||rule->minimum>rule->maximum||(decision!=NA_MEMORY_ACCEPT&&decision!=NA_MEMORY_REJECT))return NA_INVALID_ARGUMENT;
    if(!(rule->source_mask&(1u<<(q->source-1)))||(decision==NA_MEMORY_ACCEPT&&(q->value<rule->minimum||q->value>rule->maximum)))return NA_PERMISSION_DENIED;
    return protect([&]()->na_status{
        na_agent_info info{};info.struct_size=sizeof(info);auto rc=na_agent_get_info(runtime,agent,&info);if(rc)return rc;
        if(!info.owner_thread)return NA_WRONG_THREAD;
        if(info.paused)return NA_PAUSED;
        if(info.identity.world_generation!=q->world_generation)return NA_STALE_WORLD;
        if(info.observation_sequence!=q->observation_sequence)return NA_STALE_OBSERVATION;
        MemoryPin pin;storage::Principal p;rc=pin_agent(runtime,agent,NA_MEMORY_ACTOR,pin,p);if(rc)return rc;
        std::lock_guard<std::mutex> lock(pin.endpoint->proposal_mutex);
        learning::ProposalLedger ledger;storage::Value current;rc=memory_status(learning::load(pin.endpoint->store,p,q->key_id,ledger,current));if(rc)return rc;
        for(unsigned i=0;i<ledger.count;++i){const auto& item=ledger.items[i];if(item.proposal.proposal_id==q->proposal_id){
            if(std::memcmp(&item.proposal,q,sizeof(*q))||((item.state==NA_MEMORY_REJECT)!=(decision==NA_MEMORY_REJECT)))return NA_CONFLICT;
            if(!current.durable)return NA_PERSISTENCE_LATE;
            learning::review_output(ledger,current,q->proposal_id,item.state,true,*out);return NA_OK;
        }}
        if(current.version!=q->expected_version)return NA_CONFLICT;
        if(ledger.count==8)return NA_CAPACITY_EXCEEDED;
        auto& item=ledger.items[ledger.count++];item.proposal=*q;item.state=decision;item.before=ledger.value;item.before_has=ledger.has_value;item.previous_head=ledger.head;
        if(decision==NA_MEMORY_ACCEPT){ledger.value=q->value;ledger.has_value=1;ledger.head=q->proposal_id;}
        const auto result=learning::save(pin.endpoint->store,p,q->key_id,ledger,current.version);rc=memory_status(result.code);if(rc)return rc;
        current.version=result.version;current.sequence=result.sequence;learning::review_output(ledger,current,q->proposal_id,decision,false,*out);return NA_OK;
    });
}
na_status NA_CALL na_memory_revoke_proposal(na_handle runtime,na_handle agent,uint32_t key_id,uint64_t proposal_id,uint64_t expected,na_memory_review* out) noexcept {
    if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);if(!key_id||key_id>1000000||!proposal_id)return NA_INVALID_ARGUMENT;
    return protect([&]()->na_status{
        na_agent_info info{};info.struct_size=sizeof(info);auto rc=na_agent_get_info(runtime,agent,&info);if(rc)return rc;if(!info.owner_thread)return NA_WRONG_THREAD;if(info.paused)return NA_PAUSED;
        MemoryPin pin;storage::Principal p;rc=pin_agent(runtime,agent,NA_MEMORY_ACTOR,pin,p);if(rc)return rc;
        std::lock_guard<std::mutex> lock(pin.endpoint->proposal_mutex);
        learning::ProposalLedger ledger;storage::Value current;rc=memory_status(learning::load(pin.endpoint->store,p,key_id,ledger,current));if(rc)return rc;
        for(unsigned i=0;i<ledger.count;++i){auto& item=ledger.items[i];if(item.proposal.proposal_id!=proposal_id)continue;
            if(item.state==NA_MEMORY_REVOKED){if(item.revoke_expected!=expected)return NA_CONFLICT;if(!current.durable)return NA_PERSISTENCE_LATE;learning::review_output(ledger,current,proposal_id,item.state,true,*out);return NA_OK;}
            if(item.state!=NA_MEMORY_ACCEPT||ledger.head!=proposal_id||current.version!=expected)return NA_CONFLICT;
            ledger.value=item.before;ledger.has_value=item.before_has;ledger.head=item.previous_head;item.state=NA_MEMORY_REVOKED;item.revoke_expected=expected;
            const auto result=learning::save(pin.endpoint->store,p,key_id,ledger,current.version);rc=memory_status(result.code);if(rc)return rc;current.version=result.version;current.sequence=result.sequence;
            learning::review_output(ledger,current,proposal_id,item.state,false,*out);return NA_OK;
        }return NA_NOT_FOUND;
    });
}
na_status NA_CALL na_memory_get_review(na_handle runtime,na_handle agent,uint32_t key_id,na_memory_review* out) noexcept {
    if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);if(!key_id||key_id>1000000)return NA_INVALID_ARGUMENT;
    return protect([&]()->na_status{MemoryPin pin;storage::Principal p;auto rc=pin_agent(runtime,agent,NA_MEMORY_ACTOR,pin,p);if(rc)return rc;
        std::lock_guard<std::mutex> lock(pin.endpoint->proposal_mutex);learning::ProposalLedger ledger;storage::Value current;rc=memory_status(learning::load(pin.endpoint->store,p,key_id,ledger,current));if(rc)return rc;if(!current.version)return NA_NOT_FOUND;if(!current.durable)return NA_PERSISTENCE_LATE;
        const auto& last=ledger.items[ledger.count-1];learning::review_output(ledger,current,last.proposal.proposal_id,last.state,false,*out);return NA_OK;});
}
#else
na_status NA_CALL na_memory_review_proposal(na_handle,na_handle,const na_memory_proposal*,const na_memory_rule*,uint32_t,na_memory_review*) noexcept {return NA_UNSUPPORTED;}
na_status NA_CALL na_memory_revoke_proposal(na_handle,na_handle,uint32_t,uint64_t,uint64_t,na_memory_review*) noexcept {return NA_UNSUPPORTED;}
na_status NA_CALL na_memory_get_review(na_handle,na_handle,uint32_t,na_memory_review*) noexcept {return NA_UNSUPPORTED;}
#endif
}

extern "C" {
na_status NA_CALL na_coop_open(na_handle rt,na_handle host,const na_coop_config* q) noexcept {
    if(!q||q->struct_size<sizeof(*q)) return NA_INVALID_ARGUMENT;
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.open(l,host,*q);},true);
}
na_status NA_CALL na_coop_close(na_handle rt,na_handle host) noexcept {
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.close(l,host);});
}

na_status NA_CALL na_coop_send(na_handle rt,na_handle a,const na_coop_message_request* q,na_coop_message* out) noexcept {
    if(!q||!out||q->struct_size<sizeof(*q)||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.send(l,a,*q,*out);});
}

na_status NA_CALL na_coop_receive(na_handle rt,na_handle a,const na_coop_receive_query* q,na_coop_message* out) noexcept {
    if(!q||!out||q->struct_size<sizeof(*q)||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.receive(l,a,*q,*out);});
}

na_status NA_CALL na_coop_claim(na_handle rt,na_handle a,const na_coop_claim_request* q,na_coop_claim_view* out) noexcept {
    if(!q||!out||q->struct_size<sizeof(*q)||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.claim(l,a,*q,*out);});
}

na_status NA_CALL na_coop_inspect(na_handle rt,na_handle a,const na_coop_claim_query* q,na_coop_claim_view* out) noexcept {
    if(!q||!out||q->struct_size<sizeof(*q)||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.inspect(l,a,*q,*out);});
}

na_status NA_CALL na_coop_update(na_handle rt,na_handle a,const na_coop_change* q,na_coop_claim_view* out) noexcept {
    if(!q||!out||q->struct_size<sizeof(*q)||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.update(l,a,*q,*out);});
}

na_status NA_CALL na_coop_resolve(na_handle rt,na_handle a,const na_coop_resolution* q,na_coop_claim_view* out) noexcept {
    if(!q||!out||q->struct_size<sizeof(*q)||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.resolve(l,a,*q,*out);});
}

na_status NA_CALL na_coop_get_stats(na_handle rt,na_handle a,na_coop_stats* out) noexcept {
    if(!out||out->struct_size<sizeof(*out)) return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return with_cooperation(rt,[&](detail::Cooperation& c,detail::Lifecycle& l){return c.stats(l,a,*out);});
}
}
namespace {
template<class T>bool recovery_output(T* p){if(!p||p->struct_size<sizeof(*p))return false;*p={};p->struct_size=sizeof(*p);return true;}
template<class F>na_status with_recovery(na_handle rt,na_handle host,F f)noexcept {
#ifdef NA_WITH_RECOVERY
    return with_entry(rt,[&](Entry& e)->na_status{if(!e.lifecycle||!e.recovery||e.recovery_host!=host)return NA_INVALID_HANDLE;na_host_info h{};auto rc=e.lifecycle->host_info(host,h);if(rc)return rc;if(!h.owner_thread)return NA_WRONG_THREAD;
        detail::Cooperation* coop=nullptr;
#ifdef NA_WITH_COOPERATION
        coop=e.cooperation.get();
#endif
        return f(*e.recovery,*e.lifecycle,coop);});
#else
    (void)rt;(void)host;(void)f;return NA_UNSUPPORTED;
#endif
}
}
extern "C" {
na_status NA_CALL na_recovery_open(na_handle rt,na_handle host,const na_recovery_config* q)noexcept {
    if(!q)return NA_INVALID_ARGUMENT;
#ifdef NA_WITH_RECOVERY
    return with_entry(rt,[&](Entry& e)->na_status{if(!e.lifecycle)return NA_INVALID_HANDLE;if(e.recovery)return NA_BUSY;na_host_info h{};auto rc=e.lifecycle->host_info(host,h);if(rc)return rc;if(!h.owner_thread)return NA_WRONG_THREAD;if(!h.connected)return NA_DISCONNECTED;
        auto recovery=std::make_unique<detail::Recovery>(*q);
#ifdef NA_WITH_COOPERATION
        if(!e.cooperation)e.cooperation=std::make_unique<detail::Cooperation>();
#endif
        e.recovery=std::move(recovery);e.recovery_host=host;return NA_OK;});
#else
    (void)rt;(void)host;return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_recovery_commit(na_handle rt,na_handle host,na_handle weights,uint64_t expected,na_recovery_info* out)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(rt,0,0,123,5);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_recovery(rt,host,[&](auto& r,auto& l,auto* c){auto rc=r.commit(l,c,host,weights,expected);r.info(*out);return rc;});

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace.event.host=host;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_recovery_restore(na_handle rt,na_handle host,na_handle* weights,na_recovery_info* out)noexcept {
    if(!weights||!recovery_output(out))return NA_INVALID_ARGUMENT;
    *weights=0;
    return with_recovery(rt,host,[&](auto& r,auto& l,auto* c){auto rc=r.restore(l,c,host,*weights);r.info(*out);return rc;});
}
na_status NA_CALL na_recovery_charge_budget(na_handle rt,na_handle host,const na_recovery_charge* q,na_recovery_info* out)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(rt,0,0,126,5);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!q||!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_recovery(rt,host,[&](auto& r,auto& l,auto* c){auto rc=r.charge(l,c,host,*q);r.info(*out);return rc;});

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace.event.host=host;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_recovery_prepare(na_handle rt,na_handle host,na_handle action,uint32_t op,uint64_t deadline,na_dispatch* out)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(rt,0,action,124,5);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_recovery(rt,host,[&](auto& r,auto& l,auto* c){return r.prepare(l,c,host,action,op,deadline,*out);});

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.agent=out->agent;trace.event.related=out->lease;trace.event.action_id=out->packet.action_id;}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_recovery_complete(na_handle rt,na_handle host,na_handle lease,const na_command_reply* reply,na_action_info* out)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(rt,0,lease,125,5);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif

    if(!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_recovery(rt,host,[&](auto& r,auto& l,auto* c){return r.complete(l,c,host,lease,reply,*out);});

#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){if(!status&&out){trace.event.agent=out->agent;trace.event.object=out->action;trace.event.state=out->state;trace.event.action_id=out->action_id;}trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_recovery_checkpoint(na_handle rt,na_handle host)noexcept{
#ifdef NA_WITH_OBSERVABILITY
    observability::Call trace(rt,0,0,127,5);trace_capture(trace);
    const auto status=[&]() -> na_status {
#endif
return with_recovery(rt,host,[&](auto& r,auto&,auto*){return r.checkpoint();});
#ifdef NA_WITH_OBSERVABILITY
    }();
    if(trace){trace.event.host=host;trace_capture(trace);trace.finish(status);}
    return status;
#endif
}
na_status NA_CALL na_recovery_get_info(na_handle rt,na_handle host,na_recovery_info* out)noexcept {
    if(!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_recovery(rt,host,[&](auto& r,auto&,auto*){r.info(*out);return static_cast<na_status>(NA_OK);});
}
na_status NA_CALL na_recovery_get_agent(na_handle rt,na_handle host,uint32_t index,na_recovery_agent* out)noexcept {
    if(!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_recovery(rt,host,[&](auto& r,auto&,auto*){return r.agent(index,*out);});
}
na_status NA_CALL na_recovery_get_action(na_handle rt,na_handle host,uint32_t index,na_handle* out)noexcept {
    if(!out)return NA_INVALID_ARGUMENT;
    *out=0;return with_recovery(rt,host,[&](auto& r,auto&,auto*){return r.action(index,*out);});
}
na_status NA_CALL na_recovery_close(na_handle rt,na_handle host)noexcept {
#ifdef NA_WITH_RECOVERY
    return with_entry(rt,[&](Entry& e)->na_status{if(!e.recovery||e.recovery_host!=host)return NA_INVALID_HANDLE;na_host_info h{};auto rc=e.lifecycle->host_info(host,h);if(rc)return rc;if(!h.owner_thread)return NA_WRONG_THREAD;e.recovery.reset();e.recovery_host=0;return NA_OK;});
#else
    (void)rt;(void)host;return NA_UNSUPPORTED;
#endif
}
}

extern "C" {
na_status NA_CALL na_debug_open(na_handle rt,const na_debug_config* q)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    if(!q)return NA_INVALID_ARGUMENT;
    return with_entry(rt,[&](Entry& e){return observability::open(rt,*q,e.runtime->capacity());});
#else
    (void)rt;(void)q;return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_debug_close(na_handle rt)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    return with_entry(rt,[&](Entry&){return observability::close(rt);});
#else
    (void)rt;return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_trace_read(na_handle rt,const na_trace_query* q,na_trace_page* out)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    if(!q||q->struct_size<sizeof(*q)||q->reserved||!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_entry(rt,[&](Entry&){return observability::read(rt,*q,*out);});
#else
    (void)rt;(void)q;(void)out;return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_trace_get_stats(na_handle rt,na_trace_stats* out)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    if(!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_entry(rt,[&](Entry&){return observability::stats(rt,*out);});
#else
    (void)rt;(void)out;return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_debug_list(na_handle rt,na_handle host,uint32_t index,na_handle* out)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    if(!out)return NA_INVALID_ARGUMENT;
    *out=0;return with_entry(rt,[&](Entry& e)->na_status {return e.lifecycle?e.lifecycle->debug_list(host,index,*out):static_cast<na_status>(NA_INVALID_HANDLE);});
#else
    (void)rt;(void)host;(void)index;(void)out;return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_debug_goal(na_handle rt,na_handle agent,uint64_t goal_id)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    return with_entry(rt,[&](Entry& e)->na_status {na_agent_info a{};if(!e.lifecycle)return NA_INVALID_HANDLE;auto rc=e.lifecycle->agent_info(agent,a);if(rc)return rc;observability::prune(rt,*e.lifecycle);return observability::goal(rt,agent,goal_id);});
#else
    (void)rt;(void)agent;(void)goal_id;return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_debug_agent(na_handle rt,na_handle agent,na_debug_agent_state* out)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    if(!recovery_output(out))return NA_INVALID_ARGUMENT;
    return with_entry(rt,[&](Entry& e)->na_status {
        if(!e.lifecycle)return NA_INVALID_HANDLE;
        na_agent_info a{};auto rc=e.lifecycle->agent_info(agent,a);if(rc)return rc;
        out->agent=agent;out->host=a.host;out->session=a.session;out->identity=a.identity;out->observation_sequence=a.observation_sequence;
        if(!a.observation_sequence)out->wait_flags|=NA_WAIT_OBSERVATION;
        if(a.paused)out->wait_flags|=NA_WAIT_PAUSED;
        na_host_info h{};e.lifecycle->host_info(a.host,h);out->host_tick=h.host_tick;out->simulation_ns=h.simulation_ns;
        e.lifecycle->debug_actions(agent,*out);
#ifdef NA_WITH_POLICIES
        if(e.policies){na_policy_state p{};if(!e.policies->peek(agent,p)){out->available|=NA_DEBUG_POLICY;out->policy_state=p.state;out->policy_node=p.node;out->policy_revision=p.revision;out->policy_token=p.token;if(p.state==NA_POLICY_RUNNING&&p.token)out->wait_flags|=NA_WAIT_POLICY;}}
#endif
        if(e.scheduler){sched::Work w;sched::Snapshot s;e.scheduler->pool.debug_agent(agent,w,s,out->queued_tasks,out->running_tasks);out->available|=NA_DEBUG_SCHEDULER;out->task=s.ticket;out->task_state=static_cast<uint32_t>(s.state);if(out->queued_tasks)out->wait_flags|=NA_WAIT_QUEUE;if(out->running_tasks)out->wait_flags|=NA_WAIT_WORKER;}
#ifdef NA_WITH_RECOVERY
        if(e.recovery&&e.recovery_host==a.host){na_recovery_info r{};e.recovery->info(r);out->available|=NA_DEBUG_BUDGET;out->action_used=r.action_used;out->action_limit=r.action_limit;out->model_requests_used=r.model_requests_used;out->model_request_limit=r.model_request_limit;out->cost_used_micro_cny=r.cost_used_micro_cny;out->cost_limit_micro_cny=r.cost_limit_micro_cny;if(r.action_used>=r.action_limit||r.model_requests_used>=r.model_request_limit||r.cost_used_micro_cny>=r.cost_limit_micro_cny)out->wait_flags|=NA_WAIT_BUDGET;}
#endif
        observability::prune(rt,*e.lifecycle);observability::query(rt,agent,*out);return NA_OK;
    });
#else
    (void)rt;(void)agent;(void)out;return NA_UNSUPPORTED;
#endif
}
na_status NA_CALL na_trace_model_sample(na_handle rt,na_handle agent,na_handle model,na_handle task)noexcept {
#ifdef NA_WITH_OBSERVABILITY
    na_model_result result{};result.struct_size=sizeof(result);auto rc=na_model_get(model,task,&result);if(rc)return rc;
    return with_entry(rt,[&](Entry& e)->na_status {na_agent_info a{};if(!e.lifecycle)return NA_INVALID_HANDLE;auto code=e.lifecycle->agent_info(agent,a);if(code)return code;if(result.observation_sequence!=a.observation_sequence)return NA_STALE_OBSERVATION;return observability::model_sample(rt,a,model,task,result);});
#else
    (void)rt;(void)agent;(void)model;(void)task;return NA_UNSUPPORTED;
#endif
}
}

