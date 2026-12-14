#ifndef NATIVE_AGENT_POLICY_H
#define NATIVE_AGENT_POLICY_H
#include "lifecycle.h"
#define NA_POLICY_NODES 32u
#define NA_POLICY_CHILDREN 8u
#define NA_POLICY_PARAMETERS 2u
#define NA_POLICY_AGENTS 64u
enum na_policy_node_kind { NA_POLICY_SEQUENCE=1,NA_POLICY_SELECTOR=2,NA_POLICY_CONDITION=3,NA_POLICY_ACTION=4,NA_POLICY_EXTERNAL=5 };
enum na_policy_status { NA_POLICY_IDLE=0,NA_POLICY_RUNNING=1,NA_POLICY_SUCCEEDED=2,NA_POLICY_FAILED=3,NA_POLICY_INTERRUPTED=4 };
enum na_policy_comparison { NA_POLICY_EQUAL=0,NA_POLICY_NOT_EQUAL=1,NA_POLICY_AT_LEAST=2,NA_POLICY_HAS_BITS=3 };
typedef struct na_policy_node {
    uint32_t kind,child_count,parameter_count,comparison;
    uint32_t children[NA_POLICY_CHILDREN];
    char key[64];
    uint32_t expected_kind,reserved;
    int64_t expected;
    uint64_t timeout_ns;
    na_parameter parameters[NA_POLICY_PARAMETERS];
} na_policy_node;
typedef struct na_policy_graph {
    uint32_t struct_size,version,node_count,root;
    na_policy_node nodes[NA_POLICY_NODES];
} na_policy_graph;
typedef struct na_policy_tick_input {
    uint32_t struct_size,max_visits;
    uint64_t budget_ns;
    na_observation observation;
} na_policy_tick_input;
typedef struct na_policy_state {
    uint32_t struct_size,state,visits,node,request_kind,cancel_requested,result_status,parameter_count;
    uint64_t token,revision,observation_sequence,deadline_monotonic_ns;
    char key[64];
    na_parameter parameters[NA_POLICY_PARAMETERS];
    uint64_t tick_ns,ticks;
} na_policy_state;
#ifdef __cplusplus
extern "C" {
#endif
/* No callbacks, engine pointers or code are retained. Tick is an interpreter;
   external execution and confirmed cancellation belong to the host bridge. */
NA_API na_status NA_CALL na_policy_load(na_handle runtime,na_handle agent,const na_policy_graph*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_policy_tick(na_handle runtime,na_handle agent,const na_policy_tick_input*,na_policy_state*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_policy_get(na_handle runtime,na_handle agent,na_policy_state*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_policy_resolve(na_handle runtime,na_handle agent,uint64_t token,uint32_t result) NA_NOEXCEPT;
NA_API na_status NA_CALL na_policy_interrupt(na_handle runtime,na_handle agent) NA_NOEXCEPT;
NA_API na_status NA_CALL na_policy_restart(na_handle runtime,na_handle agent) NA_NOEXCEPT;
NA_API na_status NA_CALL na_policy_clear(na_handle runtime,na_handle agent) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
