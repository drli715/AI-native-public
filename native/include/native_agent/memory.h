#ifndef NATIVE_AGENT_MEMORY_H
#define NATIVE_AGENT_MEMORY_H
#include "lifecycle.h"
#define NA_MEMORY_VALUE_BYTES 1024u
enum na_memory_scope { NA_MEMORY_ACTOR=1, NA_MEMORY_SESSION=2, NA_MEMORY_TEAM=3 };
enum na_memory_tier { NA_MEMORY_VOLATILE=0, NA_MEMORY_ORDINARY=1, NA_MEMORY_CRITICAL=2 };
typedef struct na_memory_config { uint32_t struct_size,flags,max_entries,reserved; char directory[512]; } na_memory_config;
typedef struct na_memory_identity { uint32_t struct_size,reserved; uint64_t session_key,actor_key; } na_memory_identity;
typedef struct na_memory_query { uint32_t struct_size,scope; char key[64]; } na_memory_query;
typedef struct na_memory_update {
    uint32_t struct_size,scope,tier,value_size;
    uint64_t expected_version;
    char key[64]; uint8_t data[NA_MEMORY_VALUE_BYTES];
} na_memory_update;
typedef struct na_memory_receipt { uint32_t struct_size,reserved; uint64_t version,sequence,lock_wait_ns; } na_memory_receipt;
typedef struct na_memory_value { uint32_t struct_size,tier,value_size,durable; uint64_t version,sequence; uint8_t data[NA_MEMORY_VALUE_BYTES]; } na_memory_value;
typedef struct na_memory_stats_data {
    uint32_t struct_size,health;
    uint64_t accepted,durable_sequence,last_sequence,ordinary_pending,critical_pending,ordinary_peak,critical_peak;
    uint64_t rejected,journal_bytes,checkpoint_bytes,entries,oldest_pending_ns,max_persist_ns,flushes;
} na_memory_stats_data;
#ifdef __cplusplus
extern "C" {
#endif
NA_API na_status NA_CALL na_memory_open(na_handle runtime,na_handle host,const na_memory_config*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_close(na_handle runtime,na_handle host) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_bind(na_handle runtime,na_handle agent,const na_memory_identity*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_put(na_handle runtime,na_handle agent,const na_memory_update*,na_memory_receipt*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_get(na_handle runtime,na_handle agent,const na_memory_query*,na_memory_value*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_stats(na_handle runtime,na_handle host,na_memory_stats_data*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_flush(na_handle runtime,na_handle host) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_checkpoint(na_handle runtime,na_handle host) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
