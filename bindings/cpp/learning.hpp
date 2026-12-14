#pragma once
#include "native_agent.hpp"
#include "native_agent/learning.h"
#include <cstdint>
namespace native_agent_c {
class Learning {
public:
    static void seal(na_weight_package& p){check(na_weights_seal(&p));}
    static na_weight_package train(const na_training_request& q){na_weight_package p{};check(na_trainer_train(&q,&p));return p;}
    static na_handle open(const na_weights_config& q){na_handle h=0;check(na_weights_open(&q,&h));return h;}
    static na_weight_report add(na_handle h,const na_weight_package& p){na_weight_report r{};r.struct_size=sizeof(r);check(na_weights_register(h,&p,&r));return r;}
    static na_weights_info activate(na_handle h,std::uint64_t v,std::uint64_t g){na_weights_info r{};r.struct_size=sizeof(r);check(na_weights_activate(h,v,g,&r));return r;}
    static na_weights_info rollback(na_handle h,std::uint64_t g){na_weights_info r{};r.struct_size=sizeof(r);check(na_weights_rollback(h,g,&r));return r;}
    static na_handle acquire(na_handle h){na_handle l=0;check(na_weights_acquire(h,&l));return l;}
    static na_weight_output predict(na_handle h,na_handle l,const na_weight_input& x){na_weight_output r{};r.struct_size=sizeof(r);check(na_weights_predict(h,l,&x,&r));return r;}
    static void release(na_handle h,na_handle l){check(na_weights_release(h,l));}
    static void close(na_handle h){check(na_weights_close(h));}
    static na_weights_info info(na_handle h){na_weights_info r{};r.struct_size=sizeof(r);check(na_weights_get_info(h,&r));return r;}
    static na_weight_package package(na_handle h,std::uint64_t v){na_weight_package r{};r.struct_size=sizeof(r);check(na_weights_get_package(h,v,&r));return r;}
    static na_memory_review review(na_handle rt,na_handle a,const na_memory_proposal& p,const na_memory_rule& rule,unsigned decision){na_memory_review r{};r.struct_size=sizeof(r);check(na_memory_review_proposal(rt,a,&p,&rule,decision,&r));return r;}
    static na_memory_review revoke(na_handle rt,na_handle a,unsigned key,std::uint64_t id,std::uint64_t expected){na_memory_review r{};r.struct_size=sizeof(r);check(na_memory_revoke_proposal(rt,a,key,id,expected,&r));return r;}
    static na_memory_review memory(na_handle rt,na_handle a,unsigned key){na_memory_review r{};r.struct_size=sizeof(r);check(na_memory_get_review(rt,a,key,&r));return r;}
};
}
