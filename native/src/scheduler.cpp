#include "scheduler.hpp"
#include "sync_primitives.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace native_agent::scheduling {
std::uint64_t now_ns() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
Code StopToken::reason() const noexcept {
    const auto code=reason_->load(std::memory_order_acquire);
    return code!=Code::ok?code:(now_ns()>=deadline_?Code::deadline:Code::ok);
}
namespace {
std::atomic<std::uint64_t> next_ticket{1};
std::uint64_t ticket_id(std::uint64_t kind=7) {
    auto value=next_ticket.load(std::memory_order_relaxed);
    for(;;) {
        if(value>=((std::uint64_t{1}<<56)-1)) return 0;
        if(next_ticket.compare_exchange_weak(value,value+1,std::memory_order_relaxed)) return (kind<<56)|value;
    }
}
bool same_life(const Context& a,const Context& b) {
    return a.host==b.host&&a.session==b.session&&a.agent==b.agent&&a.world==b.world&&a.entity_generation==b.entity_generation&&a.host_id==b.host_id&&a.instance_id==b.instance_id&&a.entity_id==b.entity_id&&a.permissions==b.permissions;
}
State failed_state(Code c) {
    switch(c) {
    case Code::cancelled: case Code::stopped: return State::cancelled;
    case Code::deadline: return State::expired;
    case Code::stale: return State::stale;
    case Code::invalidated: return State::invalidated;
    default: return State::failed;
    }
}
Config checked(Config c) {
    const auto slots=std::uint64_t(c.cpu_slots)+c.inference_slots;
    if(!c.cpu_workers||c.cpu_workers>16||c.inference_workers>16||c.cpu_workers+c.inference_workers>16||
       c.cpu_slots<c.cpu_workers||c.inference_slots<c.inference_workers||
       ((!c.inference_workers)!=(!c.inference_slots))||slots>4096||
       !c.agents||c.agents>65536||!c.hosts||c.hosts>8||
       !c.per_agent_limit||c.per_agent_limit>slots||!c.host_ready_limit||c.host_ready_limit>slots||
       !c.max_execution_ns||c.max_execution_ns>60000000000ULL)
        throw std::invalid_argument("invalid bounded scheduler configuration");
    return c;
}
}
struct Scheduler::Impl {
    struct Slot {
        Work work;
        Snapshot info;
        Buffer output;
        std::atomic<Code> stop{Code::ok};
        std::uint64_t execution_deadline=0,finish_order=0;
        std::size_t agent_index=0;
    };
    struct Host { std::uint64_t id=0; std::thread::id owner; bool paused=false,closing=false; std::uint32_t ready=0; };
    struct Agent { Context context; std::uint64_t delivered=0; bool active=false; std::uint32_t outstanding=0; std::array<std::uint32_t,2> running{}; };
    Config config;
    Executor* executor;
    const std::size_t count;
    std::unique_ptr<Slot[]> slots;
    std::vector<Agent> agents;
    std::vector<Host> hosts;
    std::vector<std::thread> threads;
    detail::MetadataMutex mutex;
    detail::MetadataCondition cv[2];
    std::size_t cursor[2]{};
    std::uint64_t finish_order=0;
    std::uint64_t next_deadline=std::numeric_limits<std::uint64_t>::max();
    Stats counters;
    std::array<std::uint32_t,2> queued_by_lane{};
    void wake_all() { for(auto& condition:cv) condition.notify_all(); }

    Impl(Config c,Executor* e):config(checked(c)),executor(e),count(std::size_t(config.cpu_slots)+config.inference_slots),
        slots(new Slot[count]),agents(config.agents),hosts(config.hosts) {
        if(!config.external_workers&&!executor) throw std::invalid_argument("native executor required");
        threads.reserve(config.external_workers?0:config.cpu_workers+config.inference_workers);
        counters.reserved_bytes=sizeof(Impl)+count*sizeof(Slot)+agents.capacity()*sizeof(Agent)+hosts.capacity()*sizeof(Host)+threads.capacity()*sizeof(std::thread);
        try {
            if(config.external_workers) return;
            for(std::uint32_t i=0;i<config.cpu_workers;++i) threads.emplace_back([this] { run(Lane::cpu); });
            for(std::uint32_t i=0;i<config.inference_workers;++i) threads.emplace_back([this] { run(Lane::inference); });
        } catch(...) {
            { std::lock_guard<detail::MetadataMutex> lock(mutex); counters.stopping=true; }
            wake_all();
            for(auto& t:threads) t.join();
            throw;
        }
    }
    Host* host(std::uint64_t id) { for(auto& h:hosts) if(id&&h.id==id) return &h; return nullptr; }
    Agent* agent(std::uint64_t id) { for(auto& a:agents) if(a.active&&id&&a.context.agent==id) return &a; return nullptr; }
    Slot* slot(std::uint64_t id) { for(std::size_t i=0;i<count;++i) if(id&&slots[i].info.ticket==id) return &slots[i]; return nullptr; }
    Slot* lease(std::uint64_t id) { for(std::size_t i=0;i<count;++i) if(id&&slots[i].work.lease==id&&slots[i].info.state==State::running) return &slots[i]; return nullptr; }
    void transition(Slot& s,State state) {
        const auto old=s.info.state;
        auto change=[](std::uint32_t& value,bool before,bool after) { if(before&&!after) --value; else if(!before&&after) ++value; };
        change(counters.outstanding,old!=State::free,state!=State::free);
        change(counters.queued,old==State::queued,state==State::queued);
        change(queued_by_lane[static_cast<std::size_t>(s.work.request.lane)],old==State::queued,state==State::queued);
        change(counters.running,old==State::running,state==State::running);
        change(counters.ready,old==State::ready,state==State::ready);
        change(s.work.request.lane==Lane::cpu?counters.cpu_running:counters.inference_running,old==State::running,state==State::running);
        auto& a=agents[s.agent_index];
        if(a.context.agent==s.work.context.agent) {
            change(a.outstanding,old!=State::free,state!=State::free);
            change(a.running[static_cast<std::size_t>(s.work.request.lane)],old==State::running,state==State::running);
        }
        if(auto* h=host(s.work.context.host)) change(h->ready,old==State::ready,state==State::ready);
        s.info.state=state;
    }
    void account() {
        counters.host_count=0; for(const auto& h:hosts) if(h.id) ++counters.host_count;
#ifdef NA_SCHEDULER_INVARIANTS
        Stats actual; std::array<std::uint32_t,2> actual_queued{};
        for(std::size_t i=0;i<count;++i) {
            const auto& s=slots[i];
            if(s.info.state!=State::free) ++actual.outstanding;
            if(s.info.state==State::queued) { ++actual.queued; ++actual_queued[static_cast<std::size_t>(s.work.request.lane)]; }
            if(s.info.state==State::ready) ++actual.ready;
            if(s.info.state==State::running) {
                ++actual.running;
                if(s.work.request.lane==Lane::cpu) ++actual.cpu_running; else ++actual.inference_running;
            }
        }
        if(actual.outstanding!=counters.outstanding||actual.queued!=counters.queued||actual.running!=counters.running||actual.ready!=counters.ready||actual.cpu_running!=counters.cpu_running||actual.inference_running!=counters.inference_running||actual_queued!=queued_by_lane) throw std::logic_error("scheduler global counter invariant");
        for(std::size_t index=0;index<agents.size();++index) {
            const auto& a=agents[index]; std::uint32_t outstanding=0; std::array<std::uint32_t,2> running{};
            for(std::size_t i=0;i<count;++i) if(slots[i].info.state!=State::free&&slots[i].agent_index==index&&slots[i].work.context.agent==a.context.agent) {
                ++outstanding; if(slots[i].info.state==State::running) ++running[static_cast<std::size_t>(slots[i].work.request.lane)];
            }
            if(outstanding!=a.outstanding||running!=a.running||running[0]>1||running[1]>1) throw std::logic_error("scheduler Agent counter invariant");
        }
        for(const auto& h:hosts) if(h.id) {
            std::uint32_t ready=0; for(std::size_t i=0;i<count;++i) if(slots[i].info.state==State::ready&&slots[i].work.context.host==h.id) ++ready;
            if(ready!=h.ready) throw std::logic_error("scheduler host queue invariant");
        }
#endif
        counters.outstanding_peak=std::max(counters.outstanding_peak,counters.outstanding);
        counters.running_peak=std::max(counters.running_peak,counters.running);
        counters.ready_peak=std::max(counters.ready_peak,counters.ready);
    }
    void finish(Slot& s,Code code) {
        transition(s,failed_state(code)); s.info.code=code; s.info.finished_ns=now_ns(); s.output={};
    }
    void interrupt(Slot& s,Code code) {
        if(s.info.state==State::running) {
            auto expected=Code::ok; s.stop.compare_exchange_strong(expected,code,std::memory_order_release);
        } else if(s.info.state==State::queued||s.info.state==State::ready) finish(s,code);
    }
    void sweep() {
        const auto now=now_ns();
        if(now<next_deadline) return;
        next_deadline=std::numeric_limits<std::uint64_t>::max();
        for(std::size_t i=0;i<count;++i) {
            auto& s=slots[i];
            if((s.info.state==State::queued||s.info.state==State::ready)&&now>=s.work.request.deadline_ns) finish(s,Code::deadline);
            if(s.info.state==State::queued||s.info.state==State::ready) next_deadline=std::min(next_deadline,s.work.request.deadline_ns);
            if(s.info.state==State::running&&now>=s.execution_deadline&&s.stop.load(std::memory_order_relaxed)==Code::ok) {
                auto expected=Code::ok; s.stop.compare_exchange_strong(expected,Code::deadline,std::memory_order_release);
            }
            if(s.info.state==State::running&&s.stop.load(std::memory_order_relaxed)==Code::ok) next_deadline=std::min(next_deadline,s.execution_deadline);
        }
        account();
    }
    Code validity(const Slot& s) {
        const auto* a=agent(s.work.context.agent);
        if(!a||!same_life(a->context,s.work.context)) return Code::invalidated;
        if(a->context.observation!=s.work.context.observation||a->delivered>s.work.ticket) return Code::stale;
        return Code::ok;
    }
    bool eligible(const Slot& s,Lane lane) {
        if(s.info.state!=State::queued||s.work.request.lane!=lane) return false;
        auto* h=host(s.work.context.host); if(!h||h->paused||h->closing) return false;
        const auto& a=agents[s.agent_index];
        return a.active&&a.context.agent==s.work.context.agent&&!a.running[static_cast<std::size_t>(lane)];
    }
    Slot* select(Lane lane,bool advance=true) {
        static constexpr std::uint32_t priorities[]={2,2,1,2,1,2,0};
        if(!queued_by_lane[static_cast<std::size_t>(lane)]) return nullptr;
        // Preserve the seven-position service order, but find each priority's
        // oldest eligible task in one scan of this lane's fixed slots.
        std::array<Slot*,3> candidates{};
        const auto begin=lane==Lane::cpu?0u:config.cpu_slots;
        const auto end=lane==Lane::cpu?config.cpu_slots:static_cast<std::uint32_t>(count);
        for(auto i=begin;i<end;++i) if(eligible(slots[i],lane)) {
            auto& best=candidates[slots[i].work.request.priority];
            if(!best||slots[i].work.ticket<best->work.ticket) best=&slots[i];
        }
        auto& position=cursor[static_cast<std::size_t>(lane)];
        for(std::size_t step=0;step<7;++step) {
            const auto pos=(position+step)%7; auto* best=candidates[priorities[pos]];
            if(best) { if(advance) position=(pos+1)%7; return best; }
        }
        return nullptr;
    }
    std::uint32_t host_ready(std::uint64_t id) {
        const auto* h=host(id); return h?h->ready:0;
    }
    bool start(Slot& s) {
        const auto lease=ticket_id(8); if(!lease) { finish(s,Code::capacity); return false; }
        s.work.lease=lease; s.info.started_ns=now_ns();
        s.execution_deadline=std::min(s.work.request.deadline_ns,s.info.started_ns+s.work.request.budget_ns);
        next_deadline=std::min(next_deadline,s.execution_deadline); transition(s,State::running);
        account(); return true;
    }
    void completed(Slot& s,Code code,const Buffer& output) {
        StopToken token(s.stop,s.execution_deadline);
        const auto reason=token.reason(); if(reason!=Code::ok) code=reason;
        if(code==Code::ok) code=validity(s);
        if(code==Code::ok&&output.size>payload_capacity) code=Code::invalid_argument;
        if(code==Code::ok&&host_ready(s.work.context.host)>=config.host_ready_limit) code=Code::backpressure;
        s.work.lease=0;
        if(code!=Code::ok) finish(s,code);
        else {
            s.output=output; transition(s,State::ready); s.info.code=Code::ok;
            s.info.finished_ns=now_ns(); s.finish_order=++finish_order;
        }
        account();
    }
    void run(Lane lane) {
        for(;;) {
            std::unique_lock<detail::MetadataMutex> lock(mutex);
            sweep();
            if(counters.stopping) return;
            auto* s=select(lane);
            if(!s) { cv[static_cast<std::size_t>(lane)].wait_for(lock,std::chrono::milliseconds(2)); continue; }
            if(!start(*s)) continue;
            const Work work=s->work;
            StopToken token(s->stop,s->execution_deadline);
            account(); lock.unlock();
            Buffer output; Code code=Code::execution_failed;
            try { code=executor->execute(work,token,output); } catch(...) { code=Code::execution_failed; }
            lock.lock();
            completed(*s,code,output); const auto index=static_cast<std::size_t>(lane); const bool wake=queued_by_lane[index]!=0;
            lock.unlock(); if(wake) cv[index].notify_one();
        }
    }
};
Scheduler::Scheduler(Config c,Executor& e):impl_(std::make_unique<Impl>(c,&e)) {}
Scheduler::Scheduler(Config c):impl_(std::make_unique<Impl>(c,nullptr)) {}
Scheduler::~Scheduler() {
    request_stop();
    for(auto& t:impl_->threads) t.join();
}
Code Scheduler::bind(const Context& context) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    if(!context.host||!context.session||!context.agent||!context.world||!context.entity_generation||!context.observation) return Code::invalid_argument;
    if(p.counters.stopping) return Code::stopped;
    // Reusing a retired Agent id while an old result exists is forbidden.
    if(p.agent(context.agent)) return Code::invalid_argument;
    for(std::size_t i=0;i<p.count;++i) if(p.slots[i].info.ticket&&p.slots[i].work.context.agent==context.agent) return Code::busy;
    auto* h=p.host(context.host);
    if(h&&h->owner!=std::this_thread::get_id()) return Code::wrong_thread;
    auto a=std::find_if(p.agents.begin(),p.agents.end(),[](const auto& value) { return !value.active; });
    if(a==p.agents.end()) return Code::capacity;
    if(!h) {
        for(auto& value:p.hosts) if(!value.id) { h=&value; break; }
        if(!h) return Code::capacity;
        h->id=context.host; h->owner=std::this_thread::get_id(); h->paused=false;
    }
    *a={context,0,true}; p.account(); return Code::ok;
}
Code Scheduler::advance(std::uint64_t id,std::uint64_t observation) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    auto* a=p.agent(id); if(!a) return Code::invalid_handle;
    if(observation<=a->context.observation) return Code::stale;
    a->context.observation=observation;
    for(std::size_t i=0;i<p.count;++i) if(p.slots[i].work.context.agent==id&&p.slots[i].work.context.observation<observation) p.interrupt(p.slots[i],Code::stale);
    p.account(); return Code::ok;
}
Code Scheduler::retire(std::uint64_t id) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    auto* a=p.agent(id); if(!a) return Code::invalid_handle;
    if(p.host(a->context.host)->owner!=std::this_thread::get_id()) return Code::wrong_thread;
    a->active=false;
    for(std::size_t i=0;i<p.count;++i) if(p.slots[i].work.context.agent==id) p.interrupt(p.slots[i],Code::invalidated);
    p.account(); return Code::ok;
}
Code Scheduler::pause(std::uint64_t id,bool paused) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    auto* h=p.host(id); if(!h) return Code::invalid_handle;
    if(h->owner!=std::this_thread::get_id()) return Code::wrong_thread;
    h->paused=paused; p.wake_all(); return Code::ok;
}
Code Scheduler::detach(std::uint64_t id) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    auto* h=p.host(id); if(!h) return Code::invalid_handle;
    if(h->owner!=std::this_thread::get_id()) return Code::wrong_thread;
    for(auto& a:p.agents) if(a.active&&a.context.host==id) a.active=false;
    for(std::size_t i=0;i<p.count;++i) if(p.slots[i].work.context.host==id) p.interrupt(p.slots[i],Code::invalidated);
    *h={}; p.account(); p.wake_all(); return Code::ok;
}
Code Scheduler::attach(std::uint64_t id) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    if(!id) return Code::invalid_argument;
    if(p.counters.stopping) return Code::stopped;
    if(auto* h=p.host(id)) return h->owner==std::this_thread::get_id()?(h->closing?Code::busy:Code::ok):Code::wrong_thread;
    for(auto& h:p.hosts) if(!h.id) { h.id=id; h.owner=std::this_thread::get_id(); p.account(); return Code::ok; }
    return Code::capacity;
}
Code Scheduler::close_host(std::uint64_t id,bool retire) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    auto* h=p.host(id); if(!h) return Code::invalid_handle;
    if(h->owner!=std::this_thread::get_id()) return Code::wrong_thread;
    h->closing=true;
    for(auto& a:p.agents) if(a.active&&a.context.host==id) a.active=false;
    bool running=false;
    for(std::size_t i=0;i<p.count;++i) if(p.slots[i].info.ticket&&p.slots[i].work.context.host==id) {
        auto& s=p.slots[i]; p.interrupt(s,Code::stopped); if(s.info.state==State::running) running=true;
    }
    p.account(); p.wake_all(); if(running||!retire) return Code::busy;
    for(std::size_t i=0;i<p.count;++i) if(p.slots[i].info.ticket&&p.slots[i].work.context.host==id) {
        auto& s=p.slots[i]; p.transition(s,State::free); s.info={}; s.work={}; s.output={}; s.stop.store(Code::ok,std::memory_order_release); ++p.counters.released;
    }
    *h={}; p.account(); return Code::ok;
}
Code Scheduler::sync(const Context& c,bool paused) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    if(!c.host||!c.session||!c.agent||!c.world||!c.entity_generation||!c.observation) return Code::invalid_argument;
    auto* h=p.host(c.host); if(!h) return Code::invalid_handle;
    if(h->closing||p.counters.stopping) return Code::stopped;
    const bool resumed=h->paused&&!paused; h->paused=paused;
    if(resumed) p.wake_all();
    auto* a=p.agent(c.agent);
    if(!a) {
        for(std::size_t i=0;i<p.count;++i) if(p.slots[i].info.state!=State::free&&p.slots[i].work.context.agent==c.agent) return Code::busy;
        for(auto& value:p.agents) if(!value.active) { value={c,0,true}; return Code::ok; }
        return Code::capacity;
    }
    if(same_life(a->context,c)&&a->context.observation==c.observation) return Code::ok;
    if(same_life(a->context,c)&&c.observation<a->context.observation) return Code::stale;
    const auto reason=same_life(a->context,c)?Code::stale:Code::invalidated;
    if(a->outstanding) for(std::size_t i=0;i<p.count;++i) if(p.slots[i].work.context.agent==c.agent) p.interrupt(p.slots[i],reason);
    a->context=c; if(reason==Code::invalidated) a->delivered=0;
    p.account(); return Code::ok;
}
Code Scheduler::invalidate(std::uint64_t id) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    auto* a=p.agent(id); if(!a) return Code::invalid_handle; a->active=false;
    for(std::size_t i=0;i<p.count;++i) if(p.slots[i].work.context.agent==id) p.interrupt(p.slots[i],Code::invalidated);
    p.account(); return Code::ok;
}
Code Scheduler::claim(Lane lane,Work& out) {
    out={}; auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.sweep();
    if(!p.config.external_workers||static_cast<unsigned>(lane)>1) return Code::invalid_argument;
    if(p.counters.stopping) return Code::stopped;
    const auto active=lane==Lane::cpu?p.counters.cpu_running:p.counters.inference_running;
    const auto limit=lane==Lane::cpu?p.config.cpu_workers:p.config.inference_workers;
    if(!limit||active>=limit) return Code::busy;
    auto* s=p.select(lane); if(!s) return Code::busy;
    if(!p.start(*s)) return Code::capacity;
    out=s->work; return Code::ok;
}
Code Scheduler::wait_for_work(Lane lane,std::uint64_t timeout) {
    auto& p=*impl_; std::unique_lock<detail::MetadataMutex> lock(p.mutex);
    if(!p.config.external_workers||static_cast<unsigned>(lane)>1||timeout>25000000) return Code::invalid_argument;
    auto stopping=[&] {
        if(p.counters.stopping) return true;
        for(const auto& h:p.hosts) if(h.id&&!h.closing) return false;
        return true;
    };
    auto ready=[&] {
        if(stopping()) return true;
        const auto active=lane==Lane::cpu?p.counters.cpu_running:p.counters.inference_running;
        const auto limit=lane==Lane::cpu?p.config.cpu_workers:p.config.inference_workers;
        return active<limit&&p.select(lane,false)!=nullptr;
    };
    const bool woke=p.cv[static_cast<std::size_t>(lane)].wait_for(lock,std::chrono::nanoseconds(timeout),ready);
    if(stopping()) return Code::stopped;
    return woke?Code::ok:Code::busy;
}
Code Scheduler::check(std::uint64_t id) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.sweep();
    auto* s=p.lease(id); if(!s) return Code::invalid_handle;
    return StopToken(s->stop,s->execution_deadline).reason();
}
Code Scheduler::complete(std::uint64_t id,Code code,const Buffer& output) {
    auto& p=*impl_; std::unique_lock<detail::MetadataMutex> lock(p.mutex); p.sweep();
    auto* s=p.lease(id); if(!s) return Code::invalid_handle;
    if(!p.config.external_workers) return Code::invalid_argument;
    const auto lane=static_cast<std::size_t>(s->work.request.lane);
    p.completed(*s,code,output); const bool wake=p.queued_by_lane[lane]!=0;
    lock.unlock(); if(wake) p.cv[lane].notify_one(); return Code::ok;
}
Code Scheduler::submit(const Request& request,std::uint64_t& ticket,std::uint64_t expected_host,bool notify) {
    ticket=0; auto& p=*impl_; std::unique_lock<detail::MetadataMutex> lock(p.mutex); p.sweep();
    auto reject=[&](Code code) { ++p.counters.rejected; return code; };
    if(p.counters.stopping) return reject(Code::stopped);
    if(static_cast<std::uint32_t>(request.lane)>1||request.priority>2||request.input.size>payload_capacity||!request.budget_ns||request.budget_ns>p.config.max_execution_ns) return reject(Code::invalid_argument);
    auto* expected=expected_host?p.host(expected_host):nullptr;
    if(expected_host&&!expected) return reject(Code::invalid_handle);
    if(expected&&expected->closing) return reject(Code::stopped);
    auto* a=p.agent(request.agent); if(!a) return reject(Code::invalid_handle);
    if(expected&&a->context.host!=expected_host) return reject(Code::invalid_handle);
    auto* h=expected?expected:p.host(a->context.host); if(!h||h->closing) return reject(Code::stopped);
    if(a->context.observation!=request.observation) return reject(Code::stale);
    if(request.deadline_ns<=now_ns()) return reject(Code::deadline);
    if(a->outstanding>=p.config.per_agent_limit) return reject(Code::backpressure);
    const auto begin=request.lane==Lane::cpu?0u:p.config.cpu_slots;
    const auto end=request.lane==Lane::cpu?p.config.cpu_slots:static_cast<std::uint32_t>(p.count);
    for(auto i=begin;i<end;++i) if(p.slots[i].info.state==State::free) {
        const auto id=ticket_id(); if(!id) return reject(Code::capacity);
        auto& s=p.slots[i]; s.work={id,a->context,request}; s.output={}; s.stop.store(Code::ok,std::memory_order_release);
        s.info={id,now_ns(),0,0,State::free,Code::ok,false}; s.execution_deadline=s.finish_order=0;
        s.agent_index=static_cast<std::size_t>(a-p.agents.data()); p.transition(s,State::queued); p.next_deadline=std::min(p.next_deadline,request.deadline_ns);
        ++p.counters.admitted; ticket=id; p.account();
        lock.unlock(); if(notify) p.cv[static_cast<std::size_t>(request.lane)].notify_one(); return Code::ok;
    }
    return reject(Code::backpressure);
}
void Scheduler::notify_workers(Lane lane) {
    auto& p=*impl_; const auto index=static_cast<std::size_t>(lane); if(index>1) return;
    unsigned count=0;
    { std::lock_guard<detail::MetadataMutex> lock(p.mutex); count=std::min(p.queued_by_lane[index],index?p.config.inference_workers:p.config.cpu_workers); }
    for(unsigned i=0;i<count;++i) p.cv[index].notify_one();
}
Code Scheduler::cancel(std::uint64_t id) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.sweep();
    auto* s=p.slot(id); if(!s) return Code::invalid_handle;
    p.interrupt(*s,Code::cancelled); p.account(); return Code::ok;
}
Code Scheduler::inspect(std::uint64_t id,Snapshot& out) {
    out={}; auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.sweep();
    auto* s=p.slot(id); if(!s) return Code::invalid_handle;
    out=s->info; out.cancel_requested=s->stop.load(std::memory_order_acquire)!=Code::ok; return Code::ok;
}
void Scheduler::debug_agent(std::uint64_t id,Work& work,Snapshot& out,std::uint32_t& queued,std::uint32_t& running) {
    auto& p=*impl_;std::lock_guard<detail::MetadataMutex> lock(p.mutex);
    for(std::size_t i=0;i<p.count;++i){const auto& s=p.slots[i];if(s.info.ticket&&s.work.context.agent==id){
        if(s.info.state==State::queued)++queued;
        if(s.info.state==State::running)++running;
        const bool active=s.info.state==State::queued||s.info.state==State::running;
        const bool chosen_active=out.state==State::queued||out.state==State::running;
        if(!out.ticket||(active&&!chosen_active)||(active==chosen_active&&s.info.ticket>out.ticket)){work=s.work;out=s.info;}
    }}
}
Code Scheduler::describe(std::uint64_t id,Work& work,Snapshot& out) {
    out={}; work={}; auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.sweep();
    auto* s=p.slot(id); if(!s) return Code::invalid_handle;
    work=s->work; out=s->info; out.cancel_requested=s->stop.load(std::memory_order_acquire)!=Code::ok; return Code::ok;
}
Code Scheduler::take(std::uint64_t id,Completion& out) {
    out={}; auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.sweep();
    auto* h=p.host(id); if(!h) return Code::invalid_handle;
    if(h->owner!=std::this_thread::get_id()) return Code::wrong_thread;
    if(h->paused) return Code::paused;
    if(!h->ready) { p.account(); return Code::busy; }
    for(;;) {
        Impl::Slot* best=nullptr;
        for(std::size_t i=0;i<p.count;++i) {
            auto& s=p.slots[i];
            if(s.info.state==State::ready&&s.work.context.host==id&&(!best||s.finish_order<best->finish_order)) best=&s;
        }
        if(!best) { p.account(); return Code::busy; }
        const auto code=p.validity(*best);
        if(code!=Code::ok) { p.finish(*best,code); continue; }
        auto* a=p.agent(best->work.context.agent); a->delivered=best->work.ticket;
        p.transition(*best,State::delivered); out={best->work,best->info,best->output};
        if(a->outstanding>1) for(std::size_t i=0;i<p.count;++i) {
            auto& s=p.slots[i];
            if(s.work.context.agent==a->context.agent&&s.work.ticket<best->work.ticket) p.interrupt(s,Code::stale);
        }
        p.account(); return Code::ok;
    }
}
Code Scheduler::release(std::uint64_t id) {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.sweep();
    auto* s=p.slot(id); if(!s) return Code::invalid_handle;
    if(s->info.state==State::running||s->info.state==State::queued) return Code::busy;
    p.transition(*s,State::free); s->info={}; s->work={}; s->output={}; s->stop.store(Code::ok,std::memory_order_release);
    ++p.counters.released; p.account(); return Code::ok;
}
void Scheduler::request_stop() {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.counters.stopping=true;
    for(std::size_t i=0;i<p.count;++i) p.interrupt(p.slots[i],Code::stopped);
    p.account(); p.wake_all();
}
Stats Scheduler::stats() {
    auto& p=*impl_; std::lock_guard<detail::MetadataMutex> lock(p.mutex); p.sweep(); return p.counters;
}
}
