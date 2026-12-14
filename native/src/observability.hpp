#pragma once
#include "native_agent/debug.h"
#include "native_agent/model.h"
#include <memory>
#include <cstdint>
namespace native_agent::detail {class Lifecycle;}
namespace native_agent::observability {
class Trace;
std::shared_ptr<Trace> find(na_handle) noexcept;
na_status open(na_handle,const na_debug_config&,std::uint32_t);
na_status close(na_handle);
na_status read(na_handle,const na_trace_query&,na_trace_page&);
na_status stats(na_handle,na_trace_stats&);
na_status goal(na_handle,na_handle,std::uint64_t);
void prune(na_handle,detail::Lifecycle&);
void query(na_handle,na_handle,na_debug_agent_state&);
na_status model_sample(na_handle,const na_agent_info&,na_handle,na_handle,const na_model_result&);
struct Call {
    std::shared_ptr<Trace> trace;
    na_trace_event event{};
    std::uint64_t started=0;
    Call(na_handle runtime,na_handle agent,na_handle object,std::uint32_t operation,std::uint32_t stage) noexcept;
    explicit operator bool() const noexcept { return bool(trace); }
    void context(const na_agent_info&,const na_host_info&) noexcept;
    void finish(na_status) noexcept;
    void timing(std::uint32_t,std::uint64_t,na_status=NA_OK) noexcept;
};
}
