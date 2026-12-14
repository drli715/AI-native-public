#ifndef NATIVE_AGENT_COOPERATION_H
#define NATIVE_AGENT_COOPERATION_H
#include "lifecycle.h"
#define NA_COOP_MAX_SLOTS 128u
#define NA_COOP_DATA_BYTES 256u
enum na_coop_kind { NA_COOP_TASK=1, NA_COOP_RESOURCE=2 };
enum na_coop_state { NA_COOP_AVAILABLE=0, NA_COOP_HELD=1, NA_COOP_DONE=2 };
enum na_coop_update_kind { NA_COOP_RELEASE=1, NA_COOP_COMPLETE=2 };
typedef struct na_coop_config {
    uint32_t struct_size,max_messages,max_claims,max_members;
    uint64_t max_ttl_ns;
} na_coop_config;
typedef struct na_coop_message_request {
    uint32_t struct_size,channel,data_size,reserved;
    uint64_t message_id,target,ttl_ns;
    uint8_t data[NA_COOP_DATA_BYTES];
} na_coop_message_request;
typedef struct na_coop_message {
    uint32_t struct_size,channel,data_size,reserved;
    uint64_t sequence,message_id,sender,target,expires_monotonic_ns;
    uint8_t data[NA_COOP_DATA_BYTES];
} na_coop_message;
typedef struct na_coop_receive_query { uint32_t struct_size,channel; uint64_t after_sequence; } na_coop_receive_query;
typedef struct na_coop_claim_request {
    uint32_t struct_size,kind;
    uint64_t key,request_id,expected_version,ttl_ns;
} na_coop_claim_request;
typedef struct na_coop_claim_query { uint32_t struct_size,kind; uint64_t key; } na_coop_claim_query;
typedef struct na_coop_claim_view {
    uint32_t struct_size,kind,state,reserved;
    uint64_t key,owner,version,expires_monotonic_ns;
} na_coop_claim_view;
typedef struct na_coop_change {
    uint32_t struct_size,kind,operation,reserved;
    uint64_t key,expected_version;
} na_coop_change;
/* Application conflict policy chooses a target; this CAS commits it. target=0
 * makes a record available (including resetting a completed task). */
typedef struct na_coop_resolution {
    uint32_t struct_size,kind;
    uint64_t key,expected_version,target,ttl_ns;
} na_coop_resolution;
typedef struct na_coop_stats {
    uint32_t struct_size,messages,claims,held;
    uint64_t latest_sequence,reserved_bytes;
} na_coop_stats;
#ifdef __cplusplus
extern "C" {
#endif
NA_API na_status NA_CALL na_coop_open(na_handle runtime,na_handle host,const na_coop_config*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_coop_close(na_handle runtime,na_handle host) NA_NOEXCEPT;
NA_API na_status NA_CALL na_coop_send(na_handle runtime,na_handle agent,const na_coop_message_request*,na_coop_message*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_coop_receive(na_handle runtime,na_handle agent,const na_coop_receive_query*,na_coop_message*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_coop_claim(na_handle runtime,na_handle agent,const na_coop_claim_request*,na_coop_claim_view*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_coop_inspect(na_handle runtime,na_handle agent,const na_coop_claim_query*,na_coop_claim_view*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_coop_update(na_handle runtime,na_handle agent,const na_coop_change*,na_coop_claim_view*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_coop_resolve(na_handle runtime,na_handle agent,const na_coop_resolution*,na_coop_claim_view*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_coop_get_stats(na_handle runtime,na_handle agent,na_coop_stats*) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
