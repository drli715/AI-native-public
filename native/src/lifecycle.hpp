#pragma once
#include "native_agent/lifecycle.h"
#include "native_agent/action.h"
#include "native_agent/runtime.hpp"
#include "native_agent/recovery.h"
#include "native_agent/debug.h"
#include "snapshot.hpp"
#include <memory>
namespace native_agent::detail {
// Access is serialized by the C API registry. No engine callbacks are stored here.
class Lifecycle final {
public:
    explicit Lifecycle(Runtime& runtime);
    ~Lifecycle();
    bool busy() const noexcept;
    std::size_t storage_bytes() const noexcept;
    na_status attach(const na_host_config&,na_handle&);
    na_status detach(na_handle);
    na_status host_info(na_handle,na_host_info&);
    na_status event(na_handle,const na_host_event_data&);
    na_status session_create(na_handle,const na_session_config&,na_handle&);
    na_status session_destroy(na_handle);
    na_status agent_bind(na_handle,const na_agent_binding&,na_handle&);
    na_status agent_unbind(na_handle);
    na_status agent_info(na_handle,na_agent_info&);
    na_status debug_list(na_handle,std::uint32_t,na_handle&);
    void debug_actions(na_handle,na_debug_agent_state&);
    na_status memory_context(na_handle,na_agent_info&,std::uint32_t& direction,std::uint64_t& team);
    na_status perception_context(na_handle,na_agent_info&,na_validation_context&,std::uint64_t& max_age);
    na_status observe(na_handle,const na_observation&,bool validated=false);
    na_status begin(na_handle,const na_adapter_request&,na_dispatch&);
    na_status check(na_handle);
    na_status lease_host(na_handle,na_handle&);
    na_status end(na_handle,const na_command_reply*,na_adapter_response&);
    na_status action_submit(na_handle,const na_action&,na_handle&);
    na_status action_get(na_handle,na_action_info&);
    na_status action_prepare(na_handle,std::uint32_t,std::uint64_t,na_dispatch&);
    na_status action_complete(na_handle,const na_command_reply*,na_action_info&);
    na_status action_cancel(na_handle);
    na_status action_export(na_handle,na_action_snapshot&,bool checksum=true);
    static std::uint64_t snapshot_checksum(const na_action_snapshot&);
    na_status action_recover(na_handle,const na_action_snapshot&,bool verified=false);
    na_status action_release(na_handle);
    na_status save_host(na_handle,snapshot::Bytes&);
    na_status restore_host(na_handle,const snapshot::Bytes&,std::vector<na_recovery_agent>&,std::vector<na_handle>&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
