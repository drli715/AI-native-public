#pragma once
#include "native_agent.hpp"
#include <native_agent/action.h>
#include <cstdint>
namespace native_agent_c {
class Actions final {
public:
    explicit Actions(Runtime& runtime):runtime_(runtime) {}
    na_handle submit(na_handle agent,const na_action& request) { na_handle action=0; check(na_action_submit(runtime_.handle(),agent,&request,&action)); return action; }
    na_action_info get(na_handle action) const { na_action_info info{}; info.struct_size=sizeof(info); check(na_action_get(runtime_.handle(),action,&info)); return info; }
    na_dispatch prepare(na_handle action,std::uint32_t operation,std::uint64_t deadline) { na_dispatch d{}; d.struct_size=sizeof(d); check(na_action_prepare(runtime_.handle(),action,operation,deadline,&d)); return d; }
    na_status complete(na_handle lease,const na_command_reply* reply,na_action_info& info) { info={}; info.struct_size=sizeof(info); return na_action_complete(runtime_.handle(),lease,reply,&info); }
    void cancel(na_handle action) { check(na_action_cancel(runtime_.handle(),action)); }
    na_action_snapshot snapshot(na_handle action) const { na_action_snapshot s{}; s.struct_size=sizeof(s); check(na_action_export(runtime_.handle(),action,&s)); return s; }
    void recover(na_handle action,const na_action_snapshot& s) { check(na_action_recover(runtime_.handle(),action,&s)); }
    na_status batch(const na_action_batch_request& request,na_action_batch_result& result) { result.struct_size=sizeof(result); return na_action_batch(runtime_.handle(),&request,&result); }
    void release(na_handle action) { check(na_action_release(runtime_.handle(),action)); }
private:
    Runtime& runtime_;
};
// One host-owner thread per buffer; Runtime must outlive it. No callbacks or
// engine pointers are retained. Inspect partial results before recovery.
class ActionCycleBuffer final {
public:
    explicit ActionCycleBuffer(Runtime& runtime):actions_(runtime) {
        pre_.struct_size=sizeof(pre_); pre_.count=4;
        pre_.steps[0].operation=NA_ACTION_SUBMIT; pre_.steps[1].operation=NA_ACTION_SUBMIT;
        pre_.steps[2].operation=NA_ACTION_PREPARE; pre_.steps[2].adapter_operation=NA_ADAPTER_EXECUTE; pre_.steps[3].operation=NA_ACTION_CHECK;
        post_.struct_size=sizeof(post_); post_.count=5; post_.steps[0].operation=NA_ACTION_COMPLETE;
        post_.steps[1].operation=NA_ACTION_EXPORT; post_.steps[2].operation=NA_ACTION_RECOVER; post_.steps[2].flags=1;
        post_.steps[3].operation=NA_ACTION_GET; post_.steps[4].operation=NA_ACTION_RELEASE;
    }
    ActionCycleBuffer(const ActionCycleBuffer&)=delete;
    ActionCycleBuffer& operator=(const ActionCycleBuffer&)=delete;
    na_status begin(na_handle agent,const na_action& request,std::uint64_t deadline) {
        for(unsigned i=0;i<2;++i) { pre_.steps[i].target=agent; pre_.steps[i].input.request=request; }
        pre_.steps[2].deadline_monotonic_ns=deadline; return actions_.batch(pre_,pre_result_);
    }
    na_status finish(na_handle lease,const na_command_reply* reply) {
        post_.steps[0].target=lease; post_.steps[0].flags=reply?0u:1u;
        if(reply) post_.steps[0].input.reply=*reply;
        const bool terminal=reply&&!reply->transport_status&&reply->confirmed&&(reply->state==NA_SUCCEEDED||reply->state==NA_FAILED||reply->state==NA_CANCELLED);
        post_.count=terminal?5u:4u; return actions_.batch(post_,post_result_);
    }
    const na_action_batch_result& begun() const noexcept { return pre_result_; }
    const na_action_batch_result& finished() const noexcept { return post_result_; }
private:
    Actions actions_;
    na_action_batch_request pre_{},post_{};
    na_action_batch_result pre_result_{},post_result_{};
};

}
