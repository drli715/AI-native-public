#pragma once
#include "native_agent.hpp"
#include "native_agent/cooperation.h"
namespace native_agent_c {
class Cooperation {
public:
    static void open(na_handle rt,na_handle h,const na_coop_config& q){check(na_coop_open(rt,h,&q));}
    static void close(na_handle rt,na_handle h){check(na_coop_close(rt,h));}
    static na_coop_message send(na_handle rt,na_handle a,const na_coop_message_request& q){na_coop_message o{};o.struct_size=sizeof(o);check(na_coop_send(rt,a,&q,&o));return o;}
    static na_coop_message receive(na_handle rt,na_handle a,const na_coop_receive_query& q){na_coop_message o{};o.struct_size=sizeof(o);check(na_coop_receive(rt,a,&q,&o));return o;}
    static na_coop_claim_view claim(na_handle rt,na_handle a,const na_coop_claim_request& q){na_coop_claim_view o{};o.struct_size=sizeof(o);check(na_coop_claim(rt,a,&q,&o));return o;}
    static na_coop_claim_view inspect(na_handle rt,na_handle a,const na_coop_claim_query& q){na_coop_claim_view o{};o.struct_size=sizeof(o);check(na_coop_inspect(rt,a,&q,&o));return o;}
    static na_coop_claim_view update(na_handle rt,na_handle a,const na_coop_change& q){na_coop_claim_view o{};o.struct_size=sizeof(o);check(na_coop_update(rt,a,&q,&o));return o;}
    static na_coop_claim_view resolve(na_handle rt,na_handle a,const na_coop_resolution& q){na_coop_claim_view o{};o.struct_size=sizeof(o);check(na_coop_resolve(rt,a,&q,&o));return o;}
    static na_coop_stats stats(na_handle rt,na_handle a){na_coop_stats o{};o.struct_size=sizeof(o);check(na_coop_get_stats(rt,a,&o));return o;}
};
}
