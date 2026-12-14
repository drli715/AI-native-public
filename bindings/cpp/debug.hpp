#pragma once
#include "native_agent/debug.h"
#include "native_agent.hpp"
#include <cstdint>
namespace native_agent_c {
class Debug final {
    na_handle rt_;bool opened_=true;
public:
    explicit Debug(na_handle rt,unsigned capacity=4096,unsigned mask=127):rt_(rt){na_debug_config c{sizeof(c),capacity,mask,0};check(na_debug_open(rt,&c));}
    ~Debug(){if(opened_)na_debug_close(rt_);}
    Debug(const Debug&)=delete;Debug& operator=(const Debug&)=delete;
    void close(){check(na_debug_close(rt_));opened_=false;}
    void goal(na_handle agent,std::uint64_t id){check(na_debug_goal(rt_,agent,id));}
    na_trace_stats stats()const{na_trace_stats o{};o.struct_size=sizeof(o);check(na_trace_get_stats(rt_,&o));return o;}
    na_debug_agent_state agent(na_handle a)const{na_debug_agent_state o{};o.struct_size=sizeof(o);check(na_debug_agent(rt_,a,&o));return o;}
    na_handle list(na_handle h,unsigned index)const{na_handle o=0;check(na_debug_list(rt_,h,index,&o));return o;}
    na_trace_page read(std::uint64_t after=0,na_handle agent=0)const{na_trace_query q{sizeof(q),0,after,agent};na_trace_page o{};o.struct_size=sizeof(o);check(na_trace_read(rt_,&q,&o));return o;}
    void model_sample(na_handle agent,na_handle model,na_handle task){check(na_trace_model_sample(rt_,agent,model,task));}
};
}
