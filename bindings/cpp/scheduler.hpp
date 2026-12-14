#pragma once
#include "native_agent.hpp"
#include <native_agent/scheduler.h>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <vector>
namespace native_agent_c {
inline na_scheduler_config scheduler_defaults(std::uint32_t agents=64) {
    return {sizeof(na_scheduler_config),2,1,128,32,agents,8,32,500000000,0,0};
}
class Scheduler final {
public:
    explicit Scheduler(const Runtime& r):runtime_(r.handle()) {}
    void open(na_handle host,const na_scheduler_config& c) const { check(na_scheduler_open(runtime_,host,&c)); }
    void close(na_handle host) const { check(na_scheduler_close(runtime_,host)); }
    na_handle submit(na_handle agent,const na_schedule_request& r) const { na_handle task=0; check(na_schedule_submit(runtime_,agent,&r,&task)); return task; }
    na_task_info get(na_handle task) const { na_task_info out{}; out.struct_size=sizeof(out); check(na_schedule_get(runtime_,task,&out)); return out; }
    na_status batch(const na_schedule_batch_request& r,na_schedule_batch_result& out) const { out.struct_size=sizeof(out); return na_schedule_batch(runtime_,&r,&out); }
    void cancel(na_handle task) const { check(na_schedule_cancel(runtime_,task)); }
    void release(na_handle task) const { check(na_schedule_release(runtime_,task)); }
    na_status claim(std::uint32_t lane,na_task_work& out) const { out={}; out.struct_size=sizeof(out); return na_schedule_claim(runtime_,lane,&out); }
    na_status take(na_handle host,na_task_completion& out) const { out={}; out.struct_size=sizeof(out); return na_schedule_take(runtime_,host,&out); }
    na_status check_work(na_handle lease) const { return na_schedule_check(runtime_,lease); }
    void complete(na_handle lease,const na_task_result& r) const { check(na_schedule_complete(runtime_,lease,&r)); }
    na_scheduler_stats_data stats(na_handle host) const { na_scheduler_stats_data out{}; out.struct_size=sizeof(out); check(na_scheduler_stats(runtime_,host,&out)); return out; }
private:
    na_handle runtime_;
};
class WorkStopToken final {
public:
    WorkStopToken(na_handle runtime,na_handle lease,const std::atomic<bool>& stop):runtime_(runtime),lease_(lease),stop_(stop) {}
    na_status reason() const noexcept { return stop_.load()?static_cast<na_status>(NA_OPERATION_CANCELLED):na_schedule_check(runtime_,lease_); }
    bool stop_requested() const noexcept { return reason()!=NA_OK; }
private:
    na_handle runtime_,lease_;
    const std::atomic<bool>& stop_;
};
// Native execution convenience over the SAME public claim/complete protocol.
// Executor and captures live in this object, never in the C ABI. No engine
// object may be touched here. Stop is cooperative; join outside host/registry locks.
class WorkerPool final {
public:
    using Executor=std::function<void(const na_task_work&,const WorkStopToken&,na_task_result&)>;
    WorkerPool(const Runtime& runtime,const na_scheduler_config& config,Executor executor):runtime_(runtime.handle()),executor_(std::move(executor)) {
        const auto count=std::uint64_t(config.cpu_workers)+config.inference_workers;
        if(!executor_||!config.cpu_workers||count>16) throw std::invalid_argument("invalid worker pool");
        threads_.reserve(static_cast<std::size_t>(count));
        try {
            for(std::uint32_t i=0;i<count;++i) threads_.emplace_back([this,i,lane=i<config.cpu_workers?NA_CPU_LANE:NA_INFERENCE_LANE] { run(i,static_cast<std::uint32_t>(lane)); });
        } catch(...) { stop(); join(); throw; }
    }
    ~WorkerPool() { stop(); join(); }
    WorkerPool(const WorkerPool&)=delete;
    WorkerPool& operator=(const WorkerPool&)=delete;
    void stop() noexcept {
        stop_=true;
        for(const auto& task:active_) if(const auto id=task.load()) (void)na_schedule_cancel(runtime_,id);
    }
    void join() { for(auto& thread:threads_) if(thread.joinable()) thread.join(); }
private:
    void run(std::uint32_t worker,std::uint32_t lane) noexcept {
        bool notification_wait=true;
        while(!stop_.load()) {
            na_task_work work{}; work.struct_size=sizeof(work); const auto code=na_schedule_claim(runtime_,notification_wait?(lane|NA_SCHEDULE_WAIT):lane,&work);
            if(code==NA_INVALID_ARGUMENT&&notification_wait) { notification_wait=false; continue; }
            if(code==NA_BUSY) { if(!notification_wait) std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
            if(code!=NA_OK) return;
            active_[worker]=work.info.task;
            na_task_result result{}; result.struct_size=sizeof(result);
            if(stop_.load()) (void)na_schedule_cancel(runtime_,work.info.task);
            else {
                try { executor_(work,WorkStopToken(runtime_,work.lease,stop_),result); }
                catch(...) { result={}; result.struct_size=sizeof(result); result.result_status=NA_INTERNAL_ERROR; }
            }
            if(stop_.load()) (void)na_schedule_cancel(runtime_,work.info.task);
            // A malformed backend result must still close its work lease.
            if(na_schedule_complete(runtime_,work.lease,&result)!=NA_OK) {
                result={}; result.struct_size=sizeof(result); result.result_status=NA_INTERNAL_ERROR;
                (void)na_schedule_complete(runtime_,work.lease,&result);
            }
            active_[worker]=0;
        }
    }
    na_handle runtime_;
    Executor executor_;
    std::atomic<bool> stop_{false};
    std::array<std::atomic<na_handle>,16> active_{};
    std::vector<std::thread> threads_;
};
}
