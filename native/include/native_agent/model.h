#ifndef NATIVE_AGENT_MODEL_H
#define NATIVE_AGENT_MODEL_H
#include "c_api.h"
#define NA_MODEL_CONTEXTS 8u
#define NA_MODEL_SLOTS 4u
#define NA_MODEL_CANDIDATES 8u
#define NA_MODEL_IMAGE_BYTES 8192u
enum na_model_provider { NA_MODEL_MIMO=1, NA_MODEL_QWEN=2 };
enum na_model_state { NA_MODEL_QUEUED=1, NA_MODEL_RUNNING=2, NA_MODEL_SUCCEEDED=3, NA_MODEL_FAILED=4, NA_MODEL_CANCELLED=5 };
// No credential value or arbitrary endpoint is accepted by this ABI.
typedef struct na_model_config {
    uint32_t struct_size,provider,queue_capacity,max_requests;
    uint32_t timeout_ms,max_output_tokens,reserved0,reserved1;
    uint64_t max_cost_micro_cny;
    char credential_file[512]; // UTF-8 absolute .env path; empty = environment only
} na_model_config;
typedef struct na_model_request {
    uint32_t struct_size,candidate_count,feature_count,image_bytes;
    uint64_t observation_sequence,deadline_monotonic_ns;
    char instruction[512]; // bounded public adapter instruction; never a file/tool command
    int64_t candidate_ids[NA_MODEL_CANDIDATES];
    double features[NA_MODEL_CANDIDATES][8];
    double observation[8];
} na_model_request;
typedef struct na_model_result {
    uint32_t struct_size,state,result_status,http_status;
    uint32_t input_tokens,output_tokens,cached_tokens,outcome_unknown;
    int64_t candidate_id;
    uint64_t observation_sequence,queue_ns,request_ns,total_ns;
    uint64_t reserved_micro_cny,cost_micro_cny;
    char response_id[96];
} na_model_result;
typedef struct na_model_info {
    uint32_t struct_size,provider,live_tasks,running;
    uint32_t admitted,transmitted,completed,max_requests;
    uint64_t reserved_micro_cny,cost_micro_cny,max_cost_micro_cny;
    char model[64];
} na_model_info;
#ifdef __cplusplus
extern "C" {
#endif
// open reads local credentials only. All HTTPS work runs on a private worker.
NA_API na_status NA_CALL na_model_open(const na_model_config*,na_handle*) NA_NOEXCEPT;
// Copies request and PNG before returning. No callback or borrowed buffer retained.
NA_API na_status NA_CALL na_model_submit(na_handle,const na_model_request*,const uint8_t*,uint32_t,na_handle*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_model_get(na_handle,na_handle,na_model_result*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_model_cancel(na_handle,na_handle) NA_NOEXCEPT;
NA_API na_status NA_CALL na_model_release(na_handle,na_handle) NA_NOEXCEPT;
NA_API na_status NA_CALL na_model_get_info(na_handle,na_model_info*) NA_NOEXCEPT;
// BUSY while any queued/running/unreleased task exists. Close all models before DLL unload.
NA_API na_status NA_CALL na_model_close(na_handle) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
