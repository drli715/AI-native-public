#pragma once
#include "adapter.hpp"
#include <native_agent/lifecycle.h>
namespace native_agent_c {
struct DispatchResult { na_status status=0; na_dispatch dispatch{}; na_command_reply reply{}; na_adapter_response value{}; };
class Lifecycle final {
public:
    explicit Lifecycle(Runtime& owner):owner_(owner) {}
    na_handle attach(const na_host_config& config) { na_handle id=0; check(na_host_attach(owner_.handle(),&config,&id)); return id; }
    void detach(na_handle id) { check(na_host_detach(owner_.handle(),id)); }
    na_host_info host_info(na_handle id) const { na_host_info out{}; out.struct_size=sizeof(out); check(na_host_get_info(owner_.handle(),id,&out)); return out; }
    void event(na_handle id,const na_host_event_data& event) { check(na_host_event(owner_.handle(),id,&event)); }
    na_handle session(na_handle host,const na_session_config& config) { na_handle id=0; check(na_session_create(owner_.handle(),host,&config,&id)); return id; }
    void close_session(na_handle id) { check(na_session_destroy(owner_.handle(),id)); }
    na_handle bind(na_handle session,const na_agent_binding& binding) { na_handle id=0; check(na_agent_bind(owner_.handle(),session,&binding,&id)); return id; }
    void unbind(na_handle id) { check(na_agent_unbind(owner_.handle(),id)); }
    na_agent_info agent_info(na_handle id) const { na_agent_info out{}; out.struct_size=sizeof(out); check(na_agent_get_info(owner_.handle(),id,&out)); return out; }
    void observe(na_handle id,const na_observation& observation) { check(na_agent_observe(owner_.handle(),id,&observation)); }
    template<class Exchange> DispatchResult dispatch(na_handle agent,const na_adapter_request& request,Exchange&& exchange) {
        DispatchResult result{}; result.value.struct_size=sizeof(result.value); result.value.state=NA_OUTCOME_UNKNOWN; result.dispatch.struct_size=sizeof(result.dispatch);
        const auto runtime=owner_.handle();
        result.status=na_dispatch_begin(runtime,agent,&request,&result.dispatch); if(result.status) return result;
        const auto lease=result.dispatch.lease;
        result.status=na_dispatch_check(runtime,lease);
        if(result.status) { na_dispatch_end(runtime,lease,nullptr,&result.value); return result; }
        result.reply.struct_size=sizeof(result.reply);
        try { result.reply.transport_status=exchange(std::as_const(result.dispatch),result.reply); }
        catch(...) { result.reply={}; result.reply.struct_size=sizeof(result.reply); result.reply.transport_status=NA_INTERNAL_ERROR; }
        result.status=na_dispatch_end(runtime,lease,&result.reply,&result.value); return result;
    }
private:
    Runtime& owner_;
};
}
