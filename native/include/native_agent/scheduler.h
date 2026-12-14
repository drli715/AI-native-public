#ifndef NATIVE_AGENT_SCHEDULER_H
#define NATIVE_AGENT_SCHEDULER_H
#include "lifecycle.h"
#define NA_TASK_BYTES 1024u
#define NA_SCHEDULE_WAIT 0x80000000u /* claim modifier: wait for notification, at most 25ms */
enum na_schedule_lane { NA_CPU_LANE=0, NA_INFERENCE_LANE=1 };
enum na_task_state { NA_TASK_FREE=0,NA_TASK_QUEUED=1,NA_TASK_RUNNING=2,NA_TASK_READY=3,NA_TASK_DELIVERED=4,NA_TASK_FAILED=5,NA_TASK_CANCELLED=6,NA_TASK_EXPIRED=7,NA_TASK_STALE=8,NA_TASK_INVALIDATED=9 };
typedef struct na_scheduler_config {
    uint32_t struct_size,cpu_workers,inference_workers,cpu_slots,inference_slots,agents,per_agent_limit,host_ready_limit;
    uint64_t max_execution_ns;
    uint32_t reserved0,reserved1;
} na_scheduler_config;
typedef struct na_schedule_request {
    uint32_t struct_size,lane,priority,input_size;
    uint64_t observation_sequence,deadline_monotonic_ns,budget_ns;
    uint8_t input[NA_TASK_BYTES];
} na_schedule_request;
typedef struct na_task_info {
    uint32_t struct_size,state,result_status,stop_requested,lane,priority,permissions,reserved;
    na_handle task,host;
    na_identity identity;
    uint64_t entity_id,entity_generation,observation_sequence;
    uint64_t submitted_monotonic_ns,started_monotonic_ns,finished_monotonic_ns,deadline_monotonic_ns,budget_ns;
} na_task_info;
typedef struct na_task_work { uint32_t struct_size,input_size; na_handle lease; na_task_info info; uint8_t input[NA_TASK_BYTES]; } na_task_work;
// result_status is NA_OK or NA_INTERNAL_ERROR. Completion acknowledgement ends
// a worker lease; query task_info for cancellation, stale, deadline or backpressure.
typedef struct na_task_result { uint32_t struct_size,result_status,output_size,reserved; uint8_t output[NA_TASK_BYTES]; } na_task_result;
typedef struct na_task_completion { uint32_t struct_size,output_size; na_task_info info; uint8_t output[NA_TASK_BYTES]; } na_task_completion;
typedef struct na_scheduler_stats_data {
    uint32_t struct_size,host_count,outstanding,queued,running,ready,outstanding_peak,running_peak,ready_peak,cpu_running,inference_running,reserved;
    uint64_t admitted,released,rejected,reserved_bytes;
} na_scheduler_stats_data;
#define NA_SCHEDULE_BATCH_MAX 8u
enum na_schedule_batch_operation { NA_SCHEDULE_BATCH_SUBMIT=1,NA_SCHEDULE_BATCH_TAKE=2,NA_SCHEDULE_BATCH_RELEASE=3 };
typedef struct na_schedule_batch_request {
    uint32_t struct_size,operation,count,reserved;
    na_handle targets[NA_SCHEDULE_BATCH_MAX];
    na_schedule_request requests[NA_SCHEDULE_BATCH_MAX];
} na_schedule_batch_request;
typedef struct na_schedule_batch_item { uint32_t status,reserved; na_handle task; na_task_completion completion; } na_schedule_batch_item;
typedef struct na_schedule_batch_result { uint32_t struct_size,completed,reserved0,reserved1; na_schedule_batch_item items[NA_SCHEDULE_BATCH_MAX]; } na_schedule_batch_result;
#ifdef __cplusplus
extern "C" {
#endif
NA_API na_status NA_CALL na_scheduler_open(na_handle runtime,na_handle host,const na_scheduler_config*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_scheduler_close(na_handle runtime,na_handle host) NA_NOEXCEPT;
NA_API na_status NA_CALL na_scheduler_stats(na_handle runtime,na_handle host,na_scheduler_stats_data*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_schedule_submit(na_handle runtime,na_handle agent,const na_schedule_request*,na_handle* task) NA_NOEXCEPT;
NA_API na_status NA_CALL na_schedule_claim(na_handle runtime,uint32_t lane,na_task_work*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_schedule_check(na_handle runtime,na_handle lease) NA_NOEXCEPT;
NA_API na_status NA_CALL na_schedule_complete(na_handle runtime,na_handle lease,const na_task_result*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_schedule_cancel(na_handle runtime,na_handle task) NA_NOEXCEPT;
NA_API na_status NA_CALL na_schedule_get(na_handle runtime,na_handle task,na_task_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_schedule_take(na_handle runtime,na_handle host,na_task_completion*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_schedule_release(na_handle runtime,na_handle task) NA_NOEXCEPT;
// Homogeneous bounded batch. NA_OK means processed; inspect every item status.
NA_API na_status NA_CALL na_schedule_batch(na_handle runtime,const na_schedule_batch_request*,na_schedule_batch_result*) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
