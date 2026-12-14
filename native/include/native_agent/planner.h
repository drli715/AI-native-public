#ifndef NATIVE_AGENT_PLANNER_H
#define NATIVE_AGENT_PLANNER_H
#include "model.h"
#include "lifecycle.h"
#define NA_PLAN_STEPS 4u
#define NA_PLAN_OPTIONS 8u
#define NA_PLAN_MEMORIES 4u
#define NA_PLAN_GOALS 4u
typedef struct na_planner_config {
    uint32_t struct_size,allow_remote,reserved0,reserved1;
    na_model_config backend;
} na_planner_config;
typedef struct na_plan_goal { uint32_t id,reserved; double target; } na_plan_goal;
typedef struct na_plan_option { uint32_t id,reserved; double features[8]; } na_plan_option;
typedef struct na_plan_memory_rule {
    uint32_t key_id,reserved;
    uint64_t expected_version;
    double minimum,maximum;
} na_plan_memory_rule;
typedef struct na_plan_memory {
    uint32_t key_id,reserved;
    uint64_t expected_version;
    double value;
} na_plan_memory;
// Only these explicitly selected numeric fields cross the network. No runtime,
// Agent/world identifiers, credentials, memory contents, free text or tools.
typedef struct na_planner_request {
    uint32_t struct_size,goal_count,option_count,memory_count,feature_count,reserved;
    uint64_t observation_sequence,plan_revision,deadline_monotonic_ns;
    double observation[8];
    na_plan_goal goals[NA_PLAN_GOALS];
    na_plan_option options[NA_PLAN_OPTIONS];
    na_plan_memory_rule memories[NA_PLAN_MEMORIES];
} na_planner_request;
typedef struct na_planner_proposal {
    uint32_t struct_size,provider,goal_id,step_count,memory_count,reserved;
    uint64_t world_generation,observation_sequence,plan_revision;
    uint32_t steps[NA_PLAN_STEPS];
    na_plan_memory memories[NA_PLAN_MEMORIES];
    na_model_result transport;
} na_planner_proposal;
#ifdef __cplusplus
extern "C" {
#endif
NA_API na_status NA_CALL na_planner_open(const na_planner_config*,na_handle*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_planner_submit(na_handle planner,na_handle runtime,na_handle agent,const na_planner_request*,na_handle*) NA_NOEXCEPT;
// Polling never changes policy, memory, host truth or permissions.
NA_API na_status NA_CALL na_planner_get(na_handle planner,na_handle task,na_planner_proposal*) NA_NOEXCEPT;
// Owner thread: checks bound Agent, world, current observation, policy revision,
// pause and expiry. Returns only a proposal; use normal action/memory APIs later.
NA_API na_status NA_CALL na_planner_review(na_handle planner,na_handle task,na_handle runtime,na_handle agent,na_planner_proposal*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_planner_cancel(na_handle planner,na_handle task) NA_NOEXCEPT;
NA_API na_status NA_CALL na_planner_release(na_handle planner,na_handle task) NA_NOEXCEPT;
NA_API na_status NA_CALL na_planner_get_info(na_handle planner,na_model_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_planner_close(na_handle planner) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
