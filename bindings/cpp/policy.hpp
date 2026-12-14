#pragma once
#include "native_agent.hpp"
#include <native_agent/policy.h>
#include <cstdint>
namespace native_agent_c {
class Policy final {
public:
    explicit Policy(Runtime& r):runtime_(r) {}
    void load(na_handle agent,const na_policy_graph& g) { check(na_policy_load(runtime_.handle(),agent,&g)); }
    na_policy_state tick(na_handle agent,const na_observation& o,unsigned visits=64,std::uint64_t budget=1000000) {
        na_policy_tick_input in{sizeof(in),visits,budget,o}; na_policy_state s{}; s.struct_size=sizeof(s);
        check(na_policy_tick(runtime_.handle(),agent,&in,&s)); return s;
    }
    na_policy_state get(na_handle agent) const { na_policy_state s{}; s.struct_size=sizeof(s); check(na_policy_get(runtime_.handle(),agent,&s)); return s; }
    void resolve(na_handle agent,std::uint64_t token,unsigned result) { check(na_policy_resolve(runtime_.handle(),agent,token,result)); }
    void interrupt(na_handle agent) { check(na_policy_interrupt(runtime_.handle(),agent)); }
    void restart(na_handle agent) { check(na_policy_restart(runtime_.handle(),agent)); }
    void clear(na_handle agent) { check(na_policy_clear(runtime_.handle(),agent)); }
private:
    Runtime& runtime_;
};
// Adapter for an existing engine tree/state machine. The bridge's caller owns
// execution/thread affinity and backend lifetime. Never call it inside core tick.
// begin/poll/cancel are called by the host pump or a bounded worker, as appropriate.
class ExistingPolicy {
public:
    virtual ~ExistingPolicy()=default;
    virtual void begin(const na_policy_state& request)=0;
    virtual unsigned poll()=0; // Running / Succeeded / Failed
    virtual bool cancel()=0; // true only after execution has actually stopped
};
class ExistingPolicyBridge final {
public:
    explicit ExistingPolicyBridge(ExistingPolicy& backend):backend_(backend) {}
    unsigned pump(const na_policy_state& s) noexcept {
        try {
            if(!s.token||s.request_kind!=NA_POLICY_EXTERNAL) return NA_POLICY_FAILED;
            if(s.cancel_requested) return token_!=s.token||backend_.cancel()?static_cast<unsigned>(NA_POLICY_INTERRUPTED):static_cast<unsigned>(NA_POLICY_RUNNING);
            if(token_!=s.token) { backend_.begin(s); token_=s.token; }
            const auto result=backend_.poll();
            return result>=NA_POLICY_RUNNING&&result<=NA_POLICY_FAILED?result:static_cast<unsigned>(NA_POLICY_FAILED);
        } catch(...) { return s.cancel_requested?static_cast<unsigned>(NA_POLICY_RUNNING):static_cast<unsigned>(NA_POLICY_FAILED); }
    }
private:
    ExistingPolicy& backend_;
    std::uint64_t token_=0;
};
}
