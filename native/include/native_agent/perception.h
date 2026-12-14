#ifndef NATIVE_AGENT_PERCEPTION_H
#define NATIVE_AGENT_PERCEPTION_H
#include "lifecycle.h"
#define NA_PERCEPTION_FRAMES 32u
#define NA_PERCEPTION_LEASES 32u
#define NA_PERCEPTION_IMAGE_MAX 4194304u
enum na_perception_kind { NA_SEMANTIC_FRAME=1, NA_IMAGE_FRAME=2, NA_EVENT_FRAME=3 };
enum na_pixel_format { NA_GRAY8=1, NA_RGB8=2, NA_RGBA8=3 };
enum na_image_transfer { NA_CPU_IMAGE=0, NA_D3D11_READBACK=1 };
typedef struct na_perception_config {
    uint32_t struct_size,frames,leases,per_agent_frames;
    uint32_t enable_images,max_image_bytes,total_image_bytes,reserved;
    uint64_t max_age_ns,max_alignment_skew_ns;
} na_perception_config;
typedef struct na_perception_frame {
    uint32_t struct_size,kind,permissions,event_count;
    na_observation observation;
    uint64_t sequence,base_sequence,previous_event_sequence,sampled_monotonic_ns;
    uint32_t pixel_format,width,height,row_stride;
    uint32_t image_bytes,transfer,reserved0,reserved1;
    uint64_t gpu_readback_ns;
    char source[NA_NAME_BYTES];
    na_parameter events[NA_MAX_PARAMETERS];
} na_perception_frame;
typedef struct na_perception_view {
    uint32_t struct_size,reserved;
    na_handle frame,lease;
    na_perception_frame data;
} na_perception_view;
typedef struct na_perception_output {
    uint32_t struct_size,state_count;
    na_parameter state[NA_MAX_PARAMETERS];
} na_perception_output;
// Derived data only. Never automatically applied as a new host observation.
typedef struct na_perception_completion {
    uint32_t struct_size,result_status;
    na_handle frame;
    uint64_t processing_ns;
    na_observation observation;
} na_perception_completion;
typedef struct na_perception_stats {
    uint32_t struct_size,frames,leases,images_enabled;
    uint64_t live_image_bytes,peak_image_bytes,published,rejected;
    uint64_t copy_bytes,copy_ns,gpu_readback_count,gpu_readback_ns;
    uint64_t completed,failed,perception_ns,max_perception_ns;
    uint64_t reserved_bytes;
} na_perception_stats;
#ifdef __cplusplus
extern "C" {
#endif
NA_API na_status NA_CALL na_perception_open(na_handle runtime,na_handle host,const na_perception_config*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_perception_close(na_handle runtime,na_handle host) NA_NOEXCEPT;
// pixels is borrowed only for this call; caller must not mutate it during the call.
NA_API na_status NA_CALL na_perception_publish(na_handle runtime,na_handle agent,const na_perception_frame*,const uint8_t* pixels,uint32_t size,na_handle* frame) NA_NOEXCEPT;
NA_API na_status NA_CALL na_perception_acquire(na_handle runtime,na_handle agent,na_handle frame,na_perception_view*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_perception_read(na_handle runtime,na_handle lease,uint32_t offset,uint8_t* buffer,uint32_t size,uint32_t* copied) NA_NOEXCEPT;
// Consumes a valid lease on success or failure, including stale completion.
NA_API na_status NA_CALL na_perception_complete(na_handle runtime,na_handle lease,const na_perception_output*,na_perception_completion*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_perception_release(na_handle runtime,na_handle frame) NA_NOEXCEPT;
NA_API na_status NA_CALL na_perception_get_stats(na_handle runtime,na_handle host,na_perception_stats*) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
