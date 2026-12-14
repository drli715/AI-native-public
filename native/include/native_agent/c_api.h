#ifndef NATIVE_AGENT_C_API_H
#define NATIVE_AGENT_C_API_H
#include "contract.h"
#include "export.h"
#if defined(_WIN32)
#define NA_CALL __cdecl
#else
#define NA_CALL
#endif
#ifdef __cplusplus
#define NA_NOEXCEPT noexcept
extern "C" {
#else
#define NA_NOEXCEPT
#endif
#define NA_ABI_MAJOR 1u
#define NA_ABI_MINOR 15u
typedef uint64_t na_handle;
typedef uint32_t na_status;
enum na_status_code {
    NA_OK=0, NA_INVALID_ARGUMENT=1, NA_UNSUPPORTED_VERSION=2, NA_INVALID_HANDLE=3,
    NA_CAPACITY_EXCEEDED=4, NA_UNKNOWN_CAPABILITY=5, NA_STALE_WORLD=6,
    NA_PERMISSION_DENIED=7, NA_DEADLINE_EXCEEDED=8, NA_UNSUPPORTED=9,
    NA_BUFFER_TOO_SMALL=10, NA_INTERNAL_ERROR=11, NA_STALE_OBSERVATION=12,
    NA_WRONG_THREAD=13, NA_PAUSED=14, NA_DISCONNECTED=15, NA_CONFLICT=16, NA_BUSY=17,
    NA_IO_ERROR=18, NA_CORRUPT_DATA=19, NA_NOT_FOUND=20, NA_BACKPRESSURE=21, NA_PERSISTENCE_LATE=22,
    NA_OPERATION_CANCELLED=23
};
typedef struct na_runtime_config {
    uint32_t struct_size, abi_major, abi_minor, max_agents;
} na_runtime_config;
typedef struct na_runtime_info {
    uint32_t struct_size, capacity;
    uint64_t reserved_storage_bytes;
} na_runtime_info;

NA_API na_status NA_CALL na_abi_version(uint32_t* major, uint32_t* minor) NA_NOEXCEPT;
NA_API na_status NA_CALL na_get_version(char* buffer, uint32_t capacity, uint32_t* required) NA_NOEXCEPT;
NA_API na_status NA_CALL na_error_name(na_status code, char* buffer, uint32_t capacity, uint32_t* required) NA_NOEXCEPT;
NA_API na_status NA_CALL na_monotonic_ns(uint64_t* result) NA_NOEXCEPT;
NA_API na_status NA_CALL na_runtime_create(const na_runtime_config* config, na_handle* result) NA_NOEXCEPT;
NA_API na_status NA_CALL na_runtime_destroy(na_handle runtime) NA_NOEXCEPT;
NA_API na_status NA_CALL na_runtime_get_info(na_handle runtime, na_runtime_info* info) NA_NOEXCEPT;
NA_API na_status NA_CALL na_agent_reserve(na_handle runtime, na_handle* result) NA_NOEXCEPT;
NA_API na_status NA_CALL na_agent_release(na_handle runtime, na_handle agent) NA_NOEXCEPT;
NA_API na_status NA_CALL na_agent_is_active(na_handle runtime, na_handle agent, uint32_t* result) NA_NOEXCEPT;
NA_API na_status NA_CALL na_validate_protocol(const na_protocol_version* version) NA_NOEXCEPT;
NA_API na_status NA_CALL na_validate_capability(const na_capability* capability) NA_NOEXCEPT;
NA_API na_status NA_CALL na_validate_action(const na_action* action, const na_capability* capability, const na_validation_context* context) NA_NOEXCEPT;
NA_API na_status NA_CALL na_validate_observation(const na_observation* observation, const na_validation_context* context, uint64_t max_age_ns) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
