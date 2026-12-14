#ifndef NATIVE_AGENT_LEARNING_H
#define NATIVE_AGENT_LEARNING_H
#include "memory.h"
#define NA_LEARNING_SAMPLES 64u
#define NA_LEARNING_HISTORY 8u
enum na_memory_decision { NA_MEMORY_ACCEPT=1, NA_MEMORY_REJECT=2, NA_MEMORY_REVOKED=3 };
enum na_memory_source { NA_SOURCE_MIMO=1, NA_SOURCE_QWEN=2, NA_SOURCE_HOST=3 };
typedef struct na_memory_proposal {
    uint32_t struct_size,key_id,source,reserved;
    uint64_t proposal_id,source_revision,expected_version,world_generation,observation_sequence;
    double value;
} na_memory_proposal;
// Trusted application policy; never take these limits from model output.
typedef struct na_memory_rule {
    uint32_t struct_size,key_id,source_mask,reserved;
    double minimum,maximum;
} na_memory_rule;
typedef struct na_memory_review {
    uint32_t struct_size,decision,duplicate,has_value;
    uint64_t version,sequence,proposal_id;
    double value;
} na_memory_review;
typedef struct na_learning_sample { double features[8],target; } na_learning_sample;
typedef struct na_learning_dataset {
    uint32_t struct_size,feature_count,sample_count,reserved;
    uint64_t dataset_id;
    na_learning_sample samples[NA_LEARNING_SAMPLES];
} na_learning_dataset;
// Immutable numeric package; checksum is corruption detection, not a signature.
// Version1: little-endian IEEE754 binary64, zero unused features.
typedef struct na_weight_package {
    uint32_t struct_size,format_version,feature_count,trainer_id;
    uint64_t version,parent_version,dataset_id,training_steps;
    double weights[8],bias;
    uint64_t checksum;
} na_weight_package;
typedef struct na_training_request {
    uint32_t struct_size,epochs,reserved0,reserved1;
    uint64_t target_version;
    double learning_rate,l2;
    na_weight_package initial;
    na_learning_dataset training;
} na_training_request;
typedef struct na_weights_config {
    uint32_t struct_size,max_versions,max_leases,reserved;
    double max_mse,min_improvement;
    na_learning_dataset evaluation;
} na_weights_config;
typedef struct na_weight_report {
    uint32_t struct_size,accepted,sample_count,reserved;
    uint64_t version,parent_version,evaluation_dataset_id;
    double mse,parent_mse;
} na_weight_report;
typedef struct na_weights_info {
    uint32_t struct_size,versions,leases,reserved;
    uint64_t generation,active_version,previous_version;
} na_weights_info;
typedef struct na_weight_input { uint32_t struct_size,feature_count; double features[8]; } na_weight_input;
typedef struct na_weight_output { uint32_t struct_size,reserved; uint64_t version,generation; double value; } na_weight_output;
#ifdef __cplusplus
extern "C" {
#endif
// Owner thread, one durable transaction per key. Rejected proposals are audited.
NA_API na_status NA_CALL na_memory_review_proposal(na_handle runtime,na_handle agent,const na_memory_proposal*,const na_memory_rule*,uint32_t decision,na_memory_review*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_revoke_proposal(na_handle runtime,na_handle agent,uint32_t key_id,uint64_t proposal_id,uint64_t expected_version,na_memory_review*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_memory_get_review(na_handle runtime,na_handle agent,uint32_t key_id,na_memory_review*) NA_NOEXCEPT;
// Pure bounded training, synchronous: call on an application worker, join before
// DLL unload. No runtime lock, network, callbacks, or active weight mutations.
NA_API na_status NA_CALL na_trainer_train(const na_training_request*,na_weight_package*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_seal(na_weight_package*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_open(const na_weights_config*,na_handle*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_register(na_handle,const na_weight_package*,na_weight_report*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_activate(na_handle,uint64_t version,uint64_t expected_generation,na_weights_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_rollback(na_handle,uint64_t expected_generation,na_weights_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_acquire(na_handle,na_handle*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_predict(na_handle,na_handle,const na_weight_input*,na_weight_output*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_release(na_handle,na_handle) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_get_info(na_handle,na_weights_info*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_get_package(na_handle,uint64_t version,na_weight_package*) NA_NOEXCEPT;
NA_API na_status NA_CALL na_weights_close(na_handle) NA_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#endif
