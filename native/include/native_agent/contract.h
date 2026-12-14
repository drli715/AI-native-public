#ifndef NATIVE_AGENT_CONTRACT_H
#define NATIVE_AGENT_CONTRACT_H
#include <stdint.h>

#define NA_PROTOCOL_MAJOR 1u
#define NA_PROTOCOL_MINOR 0u
#define NA_MAX_PARAMETERS 8u
#define NA_MAX_ENTITIES 64u
#define NA_NAME_BYTES 64u
#define NA_TEXT_BYTES 96u

enum na_value_kind { NA_BOOL=1, NA_INT=2, NA_REAL=3, NA_TEXT=4, NA_VECTOR3=5, NA_ENTITY=6 };
enum na_permission { NA_PLAYER=1, NA_TEAM=2, NA_QA=4, NA_ENV_ADMIN=8 };
enum na_execution_thread { NA_ANY_THREAD=0, NA_HOST_MAIN_THREAD=1 };
enum na_action_state { NA_ACCEPTED=1, NA_RUNNING=2, NA_SUCCEEDED=3, NA_FAILED=4, NA_CANCEL_REQUESTED=5, NA_CANCELLED=6, NA_OUTCOME_UNKNOWN=7 };
enum na_idempotency { NA_NOT_IDEMPOTENT=0, NA_IDEMPOTENT=1 };

typedef struct na_protocol_version {
    uint32_t major, minor, min_reader_minor, reserved;
} na_protocol_version;
typedef struct na_vector3 { double x, y, z; } na_vector3;
typedef struct na_value {
    uint32_t kind, reserved;
    int64_t integer;
    double real;
    na_vector3 vector;
    uint64_t entity;
    char text[NA_TEXT_BYTES];
} na_value;
typedef struct na_parameter {
    char name[NA_NAME_BYTES];
    na_value value;
} na_parameter;
typedef struct na_parameter_spec {
    char name[NA_NAME_BYTES];
    uint32_t kind, required;
    int64_t integer_min, integer_max;
    double real_min, real_max;
} na_parameter_spec;
typedef struct na_capability {
    uint32_t struct_size, parameter_count;
    char name[NA_NAME_BYTES];
    uint32_t required_permissions, execution_thread, idempotency, supports_query;
    na_parameter_spec parameters[NA_MAX_PARAMETERS];
} na_capability;
typedef struct na_identity {
    uint64_t host_id, instance_id, world_generation, session_id, agent_id;
} na_identity;
typedef struct na_action {
    uint32_t struct_size, parameter_count;
    na_protocol_version protocol;
    na_identity identity;
    uint64_t action_id, observation_sequence, deadline_monotonic_ns, valid_until_tick;
    int32_t priority;
    uint32_t reserved;
    char capability[NA_NAME_BYTES];
    na_parameter parameters[NA_MAX_PARAMETERS];
} na_action;
typedef struct na_observation {
    uint32_t struct_size, state_count;
    na_protocol_version protocol;
    na_identity identity;
    uint64_t sequence, host_tick, simulation_ns, sampled_monotonic_ns, wall_utc_ms;
    uint32_t permissions, reserved;
    na_parameter state[NA_MAX_PARAMETERS];
} na_observation;
// Context is an immutable host snapshot for a single validation call. No pointers.
typedef struct na_validation_context {
    uint32_t struct_size, live_entity_count;
    na_identity identity;
    uint64_t host_tick, simulation_ns, now_monotonic_ns, observation_sequence;
    uint32_t granted_permissions, agent_alive;
    uint64_t live_entities[NA_MAX_ENTITIES];
} na_validation_context;
#endif
