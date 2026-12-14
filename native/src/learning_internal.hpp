#pragma once
#include "native_agent/learning.h"
#include <cmath>
#include <cstring>
#include <cstdint>
namespace native_agent::learning {
inline bool finite(double v) { return std::isfinite(v)&&std::abs(v)<=1e6; }
inline na_status dataset(const na_learning_dataset& d) {
    if(d.struct_size!=sizeof(d)||d.reserved||!d.dataset_id||!d.feature_count||d.feature_count>8||!d.sample_count||d.sample_count>64)return NA_INVALID_ARGUMENT;
    for(unsigned i=0;i<64;++i) {
        const auto& s=d.samples[i];
        if(!finite(s.target)||(i>=d.sample_count&&s.target!=0))return NA_INVALID_ARGUMENT;
        for(unsigned j=0;j<8;++j)if(!finite(s.features[j])||((i>=d.sample_count||j>=d.feature_count)&&s.features[j]!=0))return NA_INVALID_ARGUMENT;
    }
    return NA_OK;
}
inline std::uint64_t checksum(const na_weight_package& p) {
    auto copy=p;copy.checksum=0;std::uint64_t h=14695981039346656037ULL;
    for(std::size_t i=0;i<sizeof(copy);++i){h^=reinterpret_cast<const unsigned char*>(&copy)[i];h*=1099511628211ULL;}return h;
}
inline na_status package(const na_weight_package& p,bool sealed=true) {
    if(p.struct_size!=sizeof(p)||p.format_version!=1)return NA_UNSUPPORTED_VERSION;
    if(!p.version||!p.dataset_id||!p.feature_count||p.feature_count>8||p.parent_version==p.version||p.trainer_id>65535||!finite(p.bias))return NA_INVALID_ARGUMENT;
    if((p.parent_version==0&&(p.trainer_id||p.training_steps))||(p.parent_version!=0&&(!p.trainer_id||!p.training_steps)))return NA_INVALID_ARGUMENT;
    for(unsigned i=0;i<8;++i)if(!finite(p.weights[i])||(i>=p.feature_count&&p.weights[i]!=0))return NA_INVALID_ARGUMENT;
    return sealed&&p.checksum!=checksum(p)?static_cast<na_status>(NA_CORRUPT_DATA):static_cast<na_status>(NA_OK);
}
inline double predict(const na_weight_package& p,const double* x) { double v=p.bias;for(unsigned i=0;i<p.feature_count;++i)v+=p.weights[i]*x[i];return v; }
inline double mse(const na_weight_package& p,const na_learning_dataset& d) { double sum=0;for(unsigned i=0;i<d.sample_count;++i){const auto e=predict(p,d.samples[i].features)-d.samples[i].target;sum+=e*e;}return sum/d.sample_count; }
}
