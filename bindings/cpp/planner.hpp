#pragma once
#include "native_agent.hpp"
#include "native_agent/planner.h"
namespace native_agent_c {
class Planner {
public:
    na_handle open(const na_planner_config& c){na_handle h=0;check(na_planner_open(&c,&h));return h;}
    na_handle submit(na_handle h,na_handle runtime,na_handle agent,const na_planner_request& q){na_handle t=0;check(na_planner_submit(h,runtime,agent,&q,&t));return t;}
    na_planner_proposal get(na_handle h,na_handle t){na_planner_proposal r{};r.struct_size=sizeof(r);check(na_planner_get(h,t,&r));return r;}
    na_planner_proposal review(na_handle h,na_handle t,na_handle rt,na_handle agent){na_planner_proposal r{};r.struct_size=sizeof(r);check(na_planner_review(h,t,rt,agent,&r));return r;}
    na_model_info info(na_handle h){na_model_info r{};r.struct_size=sizeof(r);check(na_planner_get_info(h,&r));return r;}
    void cancel(na_handle h,na_handle t){check(na_planner_cancel(h,t));}
    void release(na_handle h,na_handle t){check(na_planner_release(h,t));}
    void close(na_handle h){check(na_planner_close(h));}
};
}
