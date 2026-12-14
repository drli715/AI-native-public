#ifndef NATIVE_AGENT_ADAPTER_H
#define NATIVE_AGENT_ADAPTER_H
#include "c_api.h"
#define NA_ADAPTER_MAX_MAPPINGS 8u
#define NA_ADAPTER_MAX_REQUIREMENTS 16u
#define NA_ADAPTER_MAX_GAPS 32u
enum na_direction { NA_QA_DIRECTION=1, NA_GAMER_DIRECTION=2, NA_TEAMMATE_DIRECTION=4, NA_NPC_DIRECTION=8 };
enum na_host_feature { NA_HOST_OBSERVE=1, NA_HOST_RESULTS=2, NA_HOST_QUERY=4, NA_HOST_CANCEL=8, NA_HOST_RESET=16, NA_HOST_IDEMPOTENT=32, NA_HOST_LIFECYCLE=64 };
enum na_adapter_operation { NA_ADAPTER_OBSERVE=1, NA_ADAPTER_EXECUTE=2, NA_ADAPTER_QUERY=3, NA_ADAPTER_CANCEL=4 };
enum na_adapter_gap_code { NA_GAP_IDENTITY=1, NA_GAP_OBSERVATION=2, NA_GAP_FEEDBACK=3, NA_GAP_DIRECTION=4, NA_GAP_CAPABILITY=5, NA_GAP_MANIFEST=6 };
typedef struct na_command_mapping {
    na_capability capability;
    char execute_command[NA_NAME_BYTES], query_command[NA_NAME_BYTES], cancel_command[NA_NAME_BYTES];
    uint32_t directions, reserved;
    char argument_names[NA_MAX_PARAMETERS][NA_NAME_BYTES];
} na_command_mapping;
typedef struct na_observation_mapping {
    char source[NA_NAME_BYTES], target[NA_NAME_BYTES];
    uint32_t kind, permissions, required, reserved;
} na_observation_mapping;
typedef struct na_direction_requirement { char capability[NA_NAME_BYTES]; uint32_t directions, reserved; } na_direction_requirement;
typedef struct na_adapter_manifest {
    uint32_t struct_size, schema_major, schema_minor, mapping_count;
    uint32_t observation_count, requirement_count, directions, features;
    uint32_t granted_permissions, transport_kind, observation_thread, reserved;
    char adapter_id[NA_NAME_BYTES], game_build[NA_NAME_BYTES], host_protocol[NA_NAME_BYTES], observe_command[NA_NAME_BYTES], coordinate_frame[NA_NAME_BYTES];
    uint64_t host_id, instance_id, world_generation, max_observation_age_ns;
    double coordinate_scale;
    na_command_mapping mappings[NA_ADAPTER_MAX_MAPPINGS];
    na_observation_mapping observations[NA_MAX_PARAMETERS];
    na_direction_requirement requirements[NA_ADAPTER_MAX_REQUIREMENTS];
} na_adapter_manifest;
typedef struct na_adapter_gap {
    uint32_t code, directions;
    char capability[NA_NAME_BYTES], remediation[NA_TEXT_BYTES];
} na_adapter_gap;
typedef struct na_adapter_report { uint32_t struct_size, ready, gap_count, omitted_count; na_adapter_gap gaps[NA_ADAPTER_MAX_GAPS]; } na_adapter_report;
typedef struct na_adapter_request {
    uint32_t struct_size, operation, direction, reserved;
    uint64_t request_id, deadline_monotonic_ns;
    na_action action;
} na_adapter_request;
typedef struct na_command_packet {
    uint32_t struct_size, operation, parameter_count, execution_thread;
    na_identity identity;
    uint64_t request_id, action_id, deadline_monotonic_ns;
    char adapter_id[NA_NAME_BYTES], capability[NA_NAME_BYTES], command[NA_NAME_BYTES];
    na_parameter parameters[NA_MAX_PARAMETERS];
} na_command_packet;
typedef struct na_command_reply {
    uint32_t struct_size, transport_status, state, value_count;
    na_identity identity;
    uint64_t request_id, action_id;
    uint32_t confirmed, reserved;
    uint64_t sequence, host_tick, simulation_ns, sampled_monotonic_ns, wall_utc_ms;
    na_parameter values[NA_MAX_PARAMETERS];
} na_command_reply;
typedef struct na_adapter_response {
    uint32_t struct_size, state, outcome_known, reserved;
    uint64_t action_id;
    na_observation observation;
} na_adapter_response;
#ifdef __cplusplus
extern "C" {
#endif
NA_API na_status NA_CALL na_adapter_preflight(const na_adapter_manifest* manifest, uint32_t directions, na_adapter_report* report) NA_NOEXCEPT;
NA_API na_status NA_CALL na_adapter_add_mapping(na_adapter_manifest* manifest, const na_command_mapping* mapping) NA_NOEXCEPT;
NA_API na_status NA_CALL na_adapter_prepare(const na_adapter_manifest* manifest, const na_adapter_request* request, const na_validation_context* context, na_command_packet* packet) NA_NOEXCEPT;
NA_API na_status NA_CALL na_adapter_complete(const na_adapter_manifest* manifest, const na_command_packet* packet, const na_command_reply* reply, const na_validation_context* context, na_adapter_response* response) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
