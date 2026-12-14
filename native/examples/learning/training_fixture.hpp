#pragma once
#include "learning.hpp"
#include <fstream>
namespace learning_example {
inline na_learning_dataset data(bool evaluation){
    na_learning_dataset d{};d.struct_size=sizeof(d);d.dataset_id=evaluation?2026102602ULL:2026102601ULL;d.feature_count=2;d.sample_count=evaluation?32:64;
    for(unsigned i=0;i<d.sample_count;++i){auto& s=d.samples[i];s.features[0]=double(i%8)/4.0-0.9+(evaluation?0.037:0);s.features[1]=double(i/8)/4.0-0.8+(evaluation?0.061:0);s.target=0.7*s.features[0]-0.4*s.features[1]+0.2;}return d;
}
inline na_weight_package initial(){na_weight_package p{};p.struct_size=sizeof(p);p.format_version=1;p.feature_count=2;p.version=1;p.dataset_id=2026102600ULL;native_agent_c::Learning::seal(p);return p;}
inline na_training_request request(){na_training_request r{};r.struct_size=sizeof(r);r.epochs=1000;r.learning_rate=0.02;r.target_version=2;r.initial=initial();r.training=data(false);return r;}
inline na_weights_config config(){na_weights_config c{};c.struct_size=sizeof(c);c.max_versions=16;c.max_leases=32;c.max_mse=2;c.min_improvement=0.01;c.evaluation=data(true);return c;}
template<class T>void save(const char* path,const T& value){std::ofstream file(path,std::ios::binary);file.write(reinterpret_cast<const char*>(&value),sizeof(value));if(!file)throw std::runtime_error("save example artifact");}
}
