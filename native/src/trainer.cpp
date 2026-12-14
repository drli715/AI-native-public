#include "learning_internal.hpp"
extern "C" na_status NA_CALL na_trainer_train(const na_training_request* r,na_weight_package* out) noexcept {
    if(!out)return NA_INVALID_ARGUMENT;
    *out={};
#ifndef NA_WITH_TRAINING
    (void)r;return NA_UNSUPPORTED;
#else
    using namespace native_agent::learning;
    if(!r||r->struct_size!=sizeof(*r)||r->reserved0||r->reserved1||!r->epochs||r->epochs>10000||!r->target_version||r->target_version==r->initial.version||!finite(r->learning_rate)||r->learning_rate<=0||r->learning_rate>1||!finite(r->l2)||r->l2<0||r->l2>1)return NA_INVALID_ARGUMENT;
    auto rc=package(r->initial);if(rc)return rc;rc=dataset(r->training);if(rc)return rc;
    if(r->training.feature_count!=r->initial.feature_count)return NA_INVALID_ARGUMENT;
    auto p=r->initial;
    for(unsigned epoch=0;epoch<r->epochs;++epoch)for(unsigned i=0;i<r->training.sample_count;++i) {
        const auto& s=r->training.samples[i];const auto e=predict(p,s.features)-s.target;
        for(unsigned j=0;j<p.feature_count;++j)p.weights[j]-=r->learning_rate*(e*s.features[j]+r->l2*p.weights[j]);
        p.bias-=r->learning_rate*e;
        if(!finite(p.bias))return NA_CORRUPT_DATA;
        for(unsigned j=0;j<p.feature_count;++j)if(!finite(p.weights[j]))return NA_CORRUPT_DATA;
    }
    p.version=r->target_version;p.parent_version=r->initial.version;p.dataset_id=r->training.dataset_id;p.trainer_id=1;p.training_steps=std::uint64_t(r->epochs)*r->training.sample_count;p.checksum=checksum(p);*out=p;return NA_OK;
#endif
}
