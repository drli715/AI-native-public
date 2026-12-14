#pragma once
#include "native_agent.hpp"
#include <native_agent/model.h>
#include <cstdint>
namespace native_agent_c {
class Models final {
public:
    static na_model_config defaults(unsigned provider) {na_model_config c{};c.struct_size=sizeof(c);c.provider=provider;c.queue_capacity=4;c.max_requests=12;c.timeout_ms=30000;c.max_output_tokens=128;c.max_cost_micro_cny=200000;return c;}
    na_handle open(const na_model_config& c) {na_handle h=0;check(na_model_open(&c,&h));return h;}
    na_handle submit(na_handle h,const na_model_request& q,const std::uint8_t* image=nullptr,unsigned size=0) {na_handle t=0;check(na_model_submit(h,&q,image,size,&t));return t;}
    na_model_result get(na_handle h,na_handle t) {na_model_result r{};r.struct_size=sizeof(r);check(na_model_get(h,t,&r));return r;}
    na_model_info info(na_handle h) {na_model_info i{};i.struct_size=sizeof(i);check(na_model_get_info(h,&i));return i;}
    void cancel(na_handle h,na_handle t) {check(na_model_cancel(h,t));}
    void release(na_handle h,na_handle t) {check(na_model_release(h,t));}
    void close(na_handle h) {check(na_model_close(h));}
};
}
