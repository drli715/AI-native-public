#pragma once
#include "native_agent/recovery.h"
#include "native_agent.hpp"
#include <cstdint>
namespace native_agent_c {
class Recovery {
    na_handle runtime_,host_;bool open_=false;
public:
    Recovery(na_handle runtime,na_handle host,const na_recovery_config& c):runtime_(runtime),host_(host){check(na_recovery_open(runtime,host,&c));open_=true;}
    ~Recovery(){if(open_)na_recovery_close(runtime_,host_);}
    Recovery(const Recovery&)=delete;Recovery& operator=(const Recovery&)=delete;
    na_recovery_info info()const{na_recovery_info o{};o.struct_size=sizeof(o);check(na_recovery_get_info(runtime_,host_,&o));return o;}
    na_recovery_info commit(na_handle weights=0){auto o=info();check(na_recovery_commit(runtime_,host_,weights,o.generation,&o));return o;}
    na_handle restore(){na_recovery_info o{};o.struct_size=sizeof(o);na_handle w=0;check(na_recovery_restore(runtime_,host_,&w,&o));return w;}
    na_recovery_agent agent(unsigned i)const{na_recovery_agent o{};o.struct_size=sizeof(o);check(na_recovery_get_agent(runtime_,host_,i,&o));return o;}
    na_handle action(unsigned i)const{na_handle a=0;check(na_recovery_get_action(runtime_,host_,i,&a));return a;}
    void charge(const na_recovery_charge& q){na_recovery_info o{};o.struct_size=sizeof(o);check(na_recovery_charge_budget(runtime_,host_,&q,&o));}
    na_dispatch prepare(na_handle a,unsigned op,std::uint64_t deadline){na_dispatch d{};d.struct_size=sizeof(d);check(na_recovery_prepare(runtime_,host_,a,op,deadline,&d));return d;}
    na_action_info complete(na_handle lease,const na_command_reply* reply){na_action_info o{};o.struct_size=sizeof(o);check(na_recovery_complete(runtime_,host_,lease,reply,&o));return o;}
    void checkpoint(){check(na_recovery_checkpoint(runtime_,host_));}
    void close(){check(na_recovery_close(runtime_,host_));open_=false;}
};
}
