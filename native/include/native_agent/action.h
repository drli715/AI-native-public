#ifndef NATIVE_AGENT_ACTION_H
#define NATIVE_AGENT_ACTION_H
#include "lifecycle.h"
#define NA_MAX_ACTIONS 128u
#define NA_ACTIONS_PER_AGENT 8u
#define NA_ACTION_MAX_ATTEMPTS 3u
typedef struct na_action_info {
    uint32_t struct_size,state,permissions,validity_status;
    uint32_t attempts,active_dispatches,cancel_requested,reconciliation_required;
    na_handle action,host,agent;
    na_identity identity;
    uint64_t action_id,entity_id,entity_generation,receipt_sequence;
    uint32_t idempotent,supports_query,supports_cancel,reserved;
} na_action_info;
// Same live-session recovery only; not a portable save or authenticated input.
typedef struct na_action_snapshot {
    uint32_t struct_size,version;
    na_action_info info;
    na_action request;
    uint64_t checksum;
} na_action_snapshot;
#define NA_ACTION_BATCH_MAX 8u
enum na_action_batch_operation { NA_ACTION_SUBMIT=1,NA_ACTION_GET=2,NA_ACTION_PREPARE=3,NA_ACTION_CHECK=4,NA_ACTION_COMPLETE=5,NA_ACTION_CANCEL=6,NA_ACTION_EXPORT=7,NA_ACTION_RECOVER=8,NA_ACTION_RELEASE=9 };
typedef union na_action_batch_input { na_action request; na_command_reply reply; na_action_snapshot snapshot; } na_action_batch_input;
typedef union na_action_batch_output { na_dispatch dispatch; na_action_snapshot snapshot; } na_action_batch_output;
// target=0 uses the previous logical action (or lease for check/complete).
// flags=1: complete without a reply, or recover the preceding exported snapshot.
typedef struct na_action_batch_step { uint32_t operation,flags; na_handle target; uint32_t adapter_operation,reserved; uint64_t deadline_monotonic_ns; na_action_batch_input input; } na_action_batch_step;
typedef struct na_action_batch_request { uint32_t struct_size,count,reserved0,reserved1; na_action_batch_step steps[NA_ACTION_BATCH_MAX]; } na_action_batch_request;
typedef struct na_action_batch_item { uint32_t status,operation; na_handle action; na_action_info info; na_action_batch_output output; } na_action_batch_item;
typedef struct na_action_batch_result { uint32_t struct_size,completed,reserved0,reserved1; na_action_batch_item items[NA_ACTION_BATCH_MAX]; } na_action_batch_result;
#ifdef __cplusplus
extern "C" {
#endif
NA_API na_status NA_CALL na_action_submit(na_handle runtime,na_handle agent,const na_action*,na_handle* action) NA_NOEXCEPT;
NA_API na_status NA_CALL na_action_get(na_handle runtime,na_handle action,na_action_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_action_prepare(na_handle runtime,na_handle action,uint32_t operation,uint64_t deadline_monotonic_ns,na_dispatch*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_action_complete(na_handle runtime,na_handle lease,const na_command_reply*,na_action_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_action_cancel(na_handle runtime,na_handle action) NA_NOEXCEPT;
NA_API na_status NA_CALL na_action_export(na_handle runtime,na_handle action,na_action_snapshot*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_action_recover(na_handle runtime,na_handle action,const na_action_snapshot*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_action_release(na_handle runtime,na_handle action) NA_NOEXCEPT;
NA_API na_status NA_CALL na_action_batch(na_handle runtime,const na_action_batch_request*,na_action_batch_result*) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
