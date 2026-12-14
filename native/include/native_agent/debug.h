#ifndef NATIVE_AGENT_DEBUG_H
#define NATIVE_AGENT_DEBUG_H
#include "action.h"
#define NA_TRACE_PAGE_EVENTS 32u
#define NA_TRACE_STAGES 7u
#define NA_TRACE_BUCKETS 16u
enum na_trace_stage { NA_TRACE_QUEUE=1,NA_TRACE_PERCEPTION=2,NA_TRACE_INFERENCE=3,NA_TRACE_SUBMIT=4,NA_TRACE_PERSISTENCE=5,NA_TRACE_POLICY=6,NA_TRACE_LIFECYCLE=7 };
enum na_trace_flags { NA_TRACE_EXTERNAL=1,NA_TRACE_CONTEXT_MISSING=2,NA_TRACE_TIMING_ONLY=4 };
enum na_debug_wait { NA_WAIT_OBSERVATION=1,NA_WAIT_PAUSED=2,NA_WAIT_QUEUE=4,NA_WAIT_WORKER=8,NA_WAIT_HOST=16,NA_WAIT_RECONCILE=32,NA_WAIT_POLICY=64,NA_WAIT_BUDGET=128,NA_WAIT_MODEL=256 };
enum na_debug_available { NA_DEBUG_POLICY=1,NA_DEBUG_ACTION=2,NA_DEBUG_SCHEDULER=4,NA_DEBUG_BUDGET=8,NA_DEBUG_GOAL=16,NA_DEBUG_MODEL=32 };
/* Operation IDs and names are frozen in debug-operations-v1.json. */
typedef struct na_debug_config { uint32_t struct_size,capacity,stage_mask,reserved; } na_debug_config;
typedef struct na_trace_event {
    uint32_t struct_size,operation,stage,status,state,flags,node,reserved;
    uint64_t sequence,monotonic_ns,duration_ns;
    na_handle runtime,host,session,agent;
    na_identity identity;
    uint64_t observation_sequence,host_tick,simulation_ns,object,related,action_id;
} na_trace_event;
typedef struct na_trace_query { uint32_t struct_size,reserved;uint64_t after_sequence;na_handle agent; } na_trace_query;
typedef struct na_trace_page {
    uint32_t struct_size,count;uint64_t oldest_sequence,newest_sequence,next_sequence,lost_events;
    na_trace_event events[NA_TRACE_PAGE_EVENTS];
} na_trace_page;
typedef struct na_trace_metric { uint64_t count,errors,total_ns,max_ns,buckets[NA_TRACE_BUCKETS]; } na_trace_metric;
typedef struct na_trace_stats {
    uint32_t struct_size,capacity,stage_mask,reserved;
    uint64_t recorded,overwritten,reserved_bytes,correlation_misses;
    na_trace_metric stages[NA_TRACE_STAGES];
} na_trace_stats;
typedef struct na_debug_agent_state {
    uint32_t struct_size,available,wait_flags,policy_state,policy_node,action_state,task_state,failure_status;
    uint32_t failure_operation,failure_node,active_actions,queued_tasks,running_tasks,model_state,reserved0,reserved1;
    na_handle agent,host,session,action,task,model,model_task;
    na_identity identity;
    uint64_t observation_sequence,goal_id,policy_revision,policy_token,action_id;
    uint64_t action_used,action_limit,model_requests_used,model_request_limit,cost_used_micro_cny,cost_limit_micro_cny;
    uint64_t failure_sequence,host_tick,simulation_ns;
} na_debug_agent_state;
#ifdef __cplusplus
extern "C" {
#endif
/* Trusted host debug API; no game permissions are granted by these calls.
   Collection starts explicitly. No strings, payloads, callbacks or files retained. */
NA_API na_status NA_CALL na_debug_open(na_handle runtime,const na_debug_config*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_debug_close(na_handle runtime) NA_NOEXCEPT;
NA_API na_status NA_CALL na_trace_read(na_handle runtime,const na_trace_query*,na_trace_page*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_trace_get_stats(na_handle runtime,na_trace_stats*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_debug_agent(na_handle runtime,na_handle agent,na_debug_agent_state*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_debug_list(na_handle runtime,na_handle host,uint32_t index,na_handle*) NA_NOEXCEPT;
/* Goal IDs are application-defined references, not a command to change a goal. */
NA_API na_status NA_CALL na_debug_goal(na_handle runtime,na_handle agent,uint64_t goal_id) NA_NOEXCEPT;
/* Samples the actual existing model task; terminal timing is counted once.
   Repeat while queued/running and after completion. No HTTPS request is issued. */
NA_API na_status NA_CALL na_trace_model_sample(na_handle runtime,na_handle agent,na_handle model,na_handle task) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
