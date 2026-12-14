#ifndef NATIVE_AGENT_RECOVERY_H
#define NATIVE_AGENT_RECOVERY_H
#include "action.h"
#define NA_RECOVERY_PATH_BYTES 512u
typedef struct na_recovery_config {
    uint32_t struct_size,journal_bytes_max,reserved0,reserved1;
    uint64_t action_limit,model_request_limit,cost_limit_micro_cny;
    char directory[NA_RECOVERY_PATH_BYTES];
} na_recovery_config;
typedef struct na_recovery_info {
    uint32_t struct_size,restored,agents,actions;
    uint64_t generation,action_used,model_requests_used,cost_used_micro_cny;
    uint64_t action_limit,model_request_limit,cost_limit_micro_cny,restore_count;
    uint32_t dropped_messages,released_claims;
} na_recovery_info;
typedef struct na_recovery_charge {
    uint32_t struct_size,reserved;
    uint64_t request_id,expected_generation,actions,model_requests,cost_micro_cny;
} na_recovery_charge;
typedef struct na_recovery_agent {
    uint32_t struct_size,reserved;
    na_handle saved_agent,agent,saved_session,session;
} na_recovery_agent;
#ifdef __cplusplus
extern "C" {
#endif
// Trusted owner-thread safe-boundary operations. One recovery endpoint/runtime.
// Open never creates a game or resets its state. Existing data is not restored
// until restore succeeds against an attached, authenticated live host manifest.
NA_API na_status NA_CALL na_recovery_open(na_handle runtime,na_handle host,const na_recovery_config*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_commit(na_handle runtime,na_handle host,na_handle weights,uint64_t expected_generation,na_recovery_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_restore(na_handle runtime,na_handle host,na_handle* weights,na_recovery_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_charge_budget(na_handle runtime,na_handle host,const na_recovery_charge*,na_recovery_info*) NA_NOEXCEPT;
// Durable intent/attempt/debit before handing a packet to the external host.
// Only use this dispatch path for recoverable actions. Complete acknowledges
// the receipt to the caller only after its snapshot has reached durable media.
NA_API na_status NA_CALL na_recovery_prepare(na_handle runtime,na_handle host,na_handle action,uint32_t operation,uint64_t deadline_monotonic_ns,na_dispatch*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_complete(na_handle runtime,na_handle host,na_handle lease,const na_command_reply*,na_action_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_checkpoint(na_handle runtime,na_handle host) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_get_info(na_handle runtime,na_handle host,na_recovery_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_get_agent(na_handle runtime,na_handle host,uint32_t index,na_recovery_agent*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_get_action(na_handle runtime,na_handle host,uint32_t index,na_handle*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_recovery_close(na_handle runtime,na_handle host) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
