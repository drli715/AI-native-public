#pragma once
// Private N08 kernel. Not a C ABI, engine bridge, model, or action executor.
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace native_agent::scheduling {
constexpr std::size_t payload_capacity=1024;
enum class Code : std::uint32_t {
    ok, invalid_argument, capacity, backpressure, invalid_handle, wrong_thread,
    busy, cancelled, deadline, stale, invalidated, paused, execution_failed, stopped
};
enum class Lane : std::uint32_t { cpu, inference };
enum class State : std::uint32_t { free, queued, running, ready, delivered, failed, cancelled, expired, stale, invalidated };
struct Buffer { std::uint32_t size=0; std::array<std::uint8_t,payload_capacity> bytes{}; };
struct Context {
    std::uint64_t host=0,session=0,agent=0,world=0,entity_generation=0,observation=0;
    std::uint64_t host_id=0,instance_id=0,entity_id=0;
    std::uint32_t permissions=0;
};
struct Config {
    std::uint32_t cpu_workers=2,inference_workers=1,cpu_slots=128,inference_slots=32;
    std::uint32_t agents=64,hosts=8,per_agent_limit=8,host_ready_limit=32;
    std::uint64_t max_execution_ns=500000000;
    bool external_workers=false; // claim/complete protocol instead of retained Executor
};
struct Request {
    std::uint64_t agent=0,observation=0,deadline_ns=0,budget_ns=0;
    Lane lane=Lane::cpu;
    std::uint32_t priority=1; // 0 low, 1 normal, 2 high
    Buffer input;
};
struct Work { std::uint64_t ticket=0; Context context; Request request; std::uint64_t lease=0; };
struct Snapshot {
    std::uint64_t ticket=0,submitted_ns=0,started_ns=0,finished_ns=0;
    State state=State::free;
    Code code=Code::ok;
    bool cancel_requested=false;
};
struct Completion { Work work; Snapshot snapshot; Buffer output; };
struct Stats {
    std::uint32_t outstanding=0,queued=0,running=0,ready=0;
    std::uint32_t outstanding_peak=0,running_peak=0,ready_peak=0;
    std::uint32_t cpu_running=0,inference_running=0;
    std::uint64_t admitted=0,released=0,rejected=0;
    std::size_t reserved_bytes=0;
    bool stopping=false;
    std::uint32_t host_count=0;
};
std::uint64_t now_ns() noexcept;
class StopToken final {
public:
    StopToken(const std::atomic<Code>& reason,std::uint64_t deadline) noexcept:reason_(&reason),deadline_(deadline) {}
    Code reason() const noexcept;
    bool stop_requested() const noexcept { return reason()!=Code::ok; }
private:
    const std::atomic<Code>* reason_;
    std::uint64_t deadline_;
};
// A backend must cooperate with StopToken and keep its own allocations bounded.
// It must outlive Scheduler, and must never access owner-thread engine objects.
// Exceptions are caught per task. No backend callback runs under the kernel lock.
class Executor {
public:
    virtual ~Executor()=default;
    virtual Code execute(const Work&,const StopToken&,Buffer& output)=0;
};
class Scheduler final {
public:
    Scheduler(Config,Executor&);
    explicit Scheduler(Config); // requires external_workers=true
    ~Scheduler(); // requests stop then joins; do not destroy under a registry lock
    Scheduler(const Scheduler&)=delete;
    Scheduler& operator=(const Scheduler&)=delete;
    Code bind(const Context&); // trusted lifecycle bridge; captures actual owner thread
    Code advance(std::uint64_t agent,std::uint64_t observation);
    Code retire(std::uint64_t agent);
    Code detach(std::uint64_t host);
    Code attach(std::uint64_t host);
    Code close_host(std::uint64_t host,bool retire=true); // owner; stops admission, busy until leases/pins ended
    Code sync(const Context&,bool paused); // trusted Lifecycle bridge, never a public raw-context API
    Code invalidate(std::uint64_t agent); // trusted lifecycle invalidation, any caller thread
    Code pause(std::uint64_t host,bool paused);
    Code submit(const Request&,std::uint64_t& ticket,std::uint64_t expected_host=0,bool notify=true); // trusted bridge preserves closing-host status
    void notify_workers(Lane);
    Code cancel(std::uint64_t ticket);
    Code inspect(std::uint64_t ticket,Snapshot&);
    Code describe(std::uint64_t ticket,Work&,Snapshot&);
    void debug_agent(std::uint64_t,Work&,Snapshot&,std::uint32_t& queued,std::uint32_t& running);
    Code take(std::uint64_t host,Completion&); // owner-thread plan handoff, no game mutation
    Code release(std::uint64_t ticket); // running/queued -> busy; terminal storage explicit
    Code claim(Lane,Work&);
    Code wait_for_work(Lane,std::uint64_t timeout_ns); // no registry lock; never claims a job
    Code check(std::uint64_t lease);
    Code complete(std::uint64_t lease,Code,const Buffer&);
    void request_stop(); // nonblocking cooperative cancellation; inspect/release remain usable
    Stats stats();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
