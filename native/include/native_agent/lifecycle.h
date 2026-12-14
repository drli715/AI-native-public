#ifndef NATIVE_AGENT_LIFECYCLE_H
#define NATIVE_AGENT_LIFECYCLE_H
#include "adapter.h"
#define NA_MAX_HOSTS 8u
#define NA_MAX_SESSIONS 32u
#define NA_MAX_DISPATCHES 32u
enum na_host_event_kind { NA_HOST_FRAME=1,NA_HOST_PAUSE=2,NA_HOST_RESUME=3,NA_HOST_WORLD_CHANGED=4,NA_HOST_ENTITY_ADDED=5,NA_HOST_ENTITY_DESTROYED=6,NA_HOST_DISCONNECTED=7 };
typedef struct na_host_entity { uint64_t entity_id,entity_generation; } na_host_entity;
typedef struct na_host_config {
    uint32_t struct_size,entity_count,paused,reserved;
    na_adapter_manifest manifest;
    uint64_t host_tick,simulation_ns;
    na_host_entity entities[NA_MAX_ENTITIES];
} na_host_config;
typedef struct na_host_info {
    uint32_t struct_size,paused,connected,owner_thread;
    uint32_t session_count,agent_count,active_dispatches,entity_count;
    uint64_t host_id,instance_id,world_generation,host_tick,simulation_ns,last_event_sequence;
} na_host_info;
typedef struct na_host_event_data {
    uint32_t struct_size,type,reserved0,reserved1;
    uint64_t sequence,world_generation,host_tick,simulation_ns,entity_id,entity_generation;
} na_host_event_data;
typedef struct na_session_config { uint32_t struct_size,direction,permissions,reserved; uint64_t team_id; } na_session_config;
typedef struct na_agent_binding { uint32_t struct_size,permissions; uint64_t entity_id,entity_generation; } na_agent_binding;
typedef struct na_agent_info {
    uint32_t struct_size,permissions,paused,owner_thread;
    na_handle host,session,agent;
    uint64_t entity_id,entity_generation;
    na_identity identity;
    uint64_t observation_sequence,last_sampled_monotonic_ns;
} na_agent_info;
typedef struct na_dispatch {
    uint32_t struct_size,reserved;
    na_handle lease,host,session,agent;
    uint64_t entity_id,entity_generation;
    na_command_packet packet;
} na_dispatch;
#ifdef __cplusplus
extern "C" {
#endif
NA_API na_status NA_CALL na_host_attach(na_handle runtime,const na_host_config* config,na_handle* host) NA_NOEXCEPT;
NA_API na_status NA_CALL na_host_detach(na_handle runtime,na_handle host) NA_NOEXCEPT;
NA_API na_status NA_CALL na_host_get_info(na_handle runtime,na_handle host,na_host_info* info) NA_NOEXCEPT;
NA_API na_status NA_CALL na_host_event(na_handle runtime,na_handle host,const na_host_event_data* event) NA_NOEXCEPT;
NA_API na_status NA_CALL na_session_create(na_handle runtime,na_handle host,const na_session_config* config,na_handle* session) NA_NOEXCEPT;
NA_API na_status NA_CALL na_session_destroy(na_handle runtime,na_handle session) NA_NOEXCEPT;
NA_API na_status NA_CALL na_agent_bind(na_handle runtime,na_handle session,const na_agent_binding* binding,na_handle* agent) NA_NOEXCEPT;
NA_API na_status NA_CALL na_agent_unbind(na_handle runtime,na_handle agent) NA_NOEXCEPT;
NA_API na_status NA_CALL na_agent_get_info(na_handle runtime,na_handle agent,na_agent_info* info) NA_NOEXCEPT;
NA_API na_status NA_CALL na_agent_observe(na_handle runtime,na_handle agent,const na_observation* observation) NA_NOEXCEPT;
NA_API na_status NA_CALL na_dispatch_begin(na_handle runtime,na_handle agent,const na_adapter_request* request,na_dispatch* dispatch) NA_NOEXCEPT;
NA_API na_status NA_CALL na_dispatch_check(na_handle runtime,na_handle lease) NA_NOEXCEPT;
NA_API na_status NA_CALL na_dispatch_end(na_handle runtime,na_handle lease,const na_command_reply* reply,na_adapter_response* response) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
