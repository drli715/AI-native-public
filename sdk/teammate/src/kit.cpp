#define TM_BUILD
#include "teammate/kit.h"
#include "teammate/strategy.hpp"
#include "native_agent/cooperation.h"
#include "native_agent/action.h"
#include "native_agent/debug.h"
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <cmath>
namespace {
template<class T>T sized(){T v{};v.struct_size=sizeof(v);return v;}
struct Error { uint32_t status; };
void check(uint32_t s){if(s)throw Error{s};}
uint64_t now(){uint64_t n=0;check(na_monotonic_ns(&n));return n;}
void text(char* out,const char* in){std::strcpy(out,in);}
bool valid_number(double d){return std::isfinite(d)&&std::abs(d)<=10000;}
na_host_config host_config(const tm_config& c){
    auto h=sized<na_host_config>();h.entity_count=2;h.entities[0]={1,1};h.entities[1]={2,1};
    auto& m=h.manifest;m.struct_size=sizeof(m);m.schema_major=1;m.directions=4;m.features=c.features;m.granted_permissions=c.permissions;m.transport_kind=1;m.observation_thread=1;m.host_id=2301;m.instance_id=c.instance;m.world_generation=c.world;m.max_observation_age_ns=1000000000;m.coordinate_scale=1;
    text(m.adapter_id,"teammate.unity.v1");text(m.game_build,"CoopRescue-0.23.0");text(m.host_protocol,"teammate-cabi-1");text(m.observe_command,"team.observe");text(m.coordinate_frame,"unity.xz.m");
    const char* names[]={"actor.move","actor.assist","actor.support"};
    for(unsigned j=0;j<3;++j){auto& map=m.mappings[j];map.directions=4;text(map.execute_command,names[j]);text(map.query_command,"actor.query");text(map.cancel_command,"actor.cancel");auto& cap=map.capability;cap.struct_size=sizeof(cap);text(cap.name,names[j]);cap.required_permissions=3;cap.execution_thread=1;cap.idempotency=1;cap.supports_query=1;
        if(j==0){cap.parameter_count=1;text(cap.parameters[0].name,"destination");cap.parameters[0].kind=NA_VECTOR3;cap.parameters[0].required=1;cap.parameters[0].real_min=-10000;cap.parameters[0].real_max=10000;text(map.argument_names[0],"destination");}
        text(m.requirements[j].capability,names[j]);m.requirements[j].directions=4;
    }
    m.mapping_count=m.requirement_count=3;m.observation_count=2;
    for(unsigned j=0;j<2;++j){auto& o=m.observations[j];text(o.source,j?"team.leader":"player.position");text(o.target,j?"leader":"position");o.kind=NA_VECTOR3;o.permissions=j?NA_TEAM:NA_PLAYER;o.required=1;}
    return h;
}
struct Context {
    tm_config config{};std::thread::id owner=std::this_thread::get_id();
    na_handle rt=0,host=0,session=0,leader=0,companion=0,action=0;
    na_dispatch pending{};bool dispatch=false,online=true,paused=false,cancel=false;
    uint64_t event=0,tick=0,sequence=0,action_id=0,intent_cursor=0,leader_generation=1,claim_request=0;
    uint64_t cancellations=0,messages=0,claims=0,unknown=0;
    tm_intent accepted{},intent{};tm_decision active{};na_coop_claim_view claim{};
    teammate::LocalStrategy strategy;
    ~Context(){if(rt)na_runtime_destroy(rt);}
    void host_event(uint32_t kind){auto e=sized<na_host_event_data>();e.type=kind;e.sequence=++event;e.world_generation=config.world;
        if(kind==NA_HOST_FRAME){e.host_tick=tick;e.simulation_ns=tick*16666667;}
        if(kind==NA_HOST_ENTITY_ADDED||kind==NA_HOST_ENTITY_DESTROYED){e.entity_id=1;e.entity_generation=leader_generation;}
        check(na_host_event(rt,host,&e));}
    void release_claim(){if(claim.owner){na_coop_change c{sizeof(c),NA_COOP_RESOURCE,NA_COOP_RELEASE,0,1,claim.version};auto v=sized<na_coop_claim_view>();check(na_coop_update(rt,companion,&c,&v));claim={};}}
    void prepare(uint32_t op){pending=sized<na_dispatch>();check(na_action_prepare(rt,action,op,now()+1000000000,&pending));check(na_dispatch_check(rt,pending.lease));dispatch=true;}
    void terminal(uint32_t state){
        if(!dispatch)prepare(NA_ADAPTER_QUERY);
        auto r=sized<na_command_reply>();r.identity=pending.packet.identity;r.request_id=pending.packet.request_id;r.action_id=pending.packet.action_id;r.confirmed=state!=NA_OUTCOME_UNKNOWN;r.state=state;r.sequence=++sequence;r.host_tick=tick;
        auto info=sized<na_action_info>();check(na_action_complete(rt,pending.lease,&r,&info));dispatch=false;
        if(state==NA_OUTCOME_UNKNOWN){++unknown;return;}
        if(state>=NA_SUCCEEDED && state!=NA_CANCEL_REQUESTED){check(na_action_release(rt,action));action=0;cancel=false;release_claim();}
    }
    void observe(const tm_observation& o){
        auto info=sized<na_agent_info>();check(na_agent_get_info(rt,companion,&info));auto obs=sized<na_observation>();obs.protocol={1,0,0,0};obs.identity=info.identity;obs.sequence=++sequence;obs.host_tick=tick;obs.simulation_ns=tick*16666667;obs.sampled_monotonic_ns=now();obs.permissions=3;obs.state_count=2;
        text(obs.state[0].name,"position");obs.state[0].value.kind=NA_VECTOR3;obs.state[0].value.vector={o.self_x,0,o.self_z};text(obs.state[1].name,"leader");obs.state[1].value.kind=NA_VECTOR3;obs.state[1].value.vector={o.leader_x,0,o.leader_z};check(na_agent_observe(rt,companion,&obs));
    }
};
std::mutex mutex_;std::map<uint64_t,std::unique_ptr<Context>> contexts;uint64_t next_handle=0;
Context& get(uint64_t h){auto i=contexts.find(h);if(i==contexts.end())throw Error{NA_INVALID_HANDLE};if(i->second->owner!=std::this_thread::get_id())throw Error{NA_WRONG_THREAD};return *i->second;}
template<class F>uint32_t boundary(F f){try{std::lock_guard<std::mutex> lock(mutex_);f();return 0;}catch(Error e){return e.status;}catch(...){return NA_INTERNAL_ERROR;}}
void validate(const tm_config* c){if(!c||c->size!=sizeof(*c)||c->version!=1||c->reserved||!c->instance||!c->world||!c->action_limit||c->action_limit>100000||c->cooperative>1)throw Error{NA_INVALID_ARGUMENT};if(c->permissions!=3)throw Error{NA_PERMISSION_DENIED};if((c->features&111)!=111)throw Error{NA_UNSUPPORTED};auto h=host_config(*c);auto report=sized<na_adapter_report>();check(na_adapter_preflight(&h.manifest,4,&report));if(!report.ready)throw Error{NA_UNSUPPORTED};}
}
extern "C" {
uint32_t tm_version(){return 0x00170000;}
uint32_t tm_preflight(const tm_config* c,char* gaps,uint32_t cap){return boundary([&]{if(!gaps||cap<160)throw Error{NA_BUFFER_TOO_SMALL};text(gaps,"Require PLAYER|TEAM;observe/results/query/cancel/idempotency/lifecycle;3 mapped actions;no QA/admin;local policy;LLM disabled");validate(c);});}
uint32_t tm_open(const tm_config* c,uint64_t* h){return boundary([&]{
    if(!h)throw Error{NA_INVALID_ARGUMENT};
    *h=0;validate(c);if(contexts.size()>=4)throw Error{NA_CAPACITY_EXCEEDED};
    auto p=std::make_unique<Context>();p->config=*c;na_runtime_config rc{sizeof(rc),1,15,2};check(na_runtime_create(&rc,&p->rt));
    auto hc=host_config(*c);check(na_host_attach(p->rt,&hc,&p->host));na_session_config sc{sizeof(sc),4,3,0,1};check(na_session_create(p->rt,p->host,&sc,&p->session));
    na_agent_binding b{sizeof(b),3,1,1};check(na_agent_bind(p->rt,p->session,&b,&p->leader));b.entity_id=2;check(na_agent_bind(p->rt,p->session,&b,&p->companion));
    na_coop_config cc{sizeof(cc),32,8,2,60000000000ULL};check(na_coop_open(p->rt,p->host,&cc));na_debug_config dc{sizeof(dc),65536,127,0};check(na_debug_open(p->rt,&dc));
    p->intent.size=sizeof(tm_intent);p->intent.world=c->world;*h=++next_handle;contexts.emplace(*h,std::move(p));
});}
uint32_t tm_command(uint64_t h,const tm_intent* q){return boundary([&]{auto& p=get(h);
    if(!q||q->size!=sizeof(*q)||q->mode>4||!q->id||!valid_number(q->x)||!valid_number(q->z))throw Error{NA_INVALID_ARGUMENT};
    if(q->world!=p.config.world)throw Error{NA_STALE_WORLD};
    if(p.paused)throw Error{NA_PAUSED};
    if(!p.online)throw Error{NA_DISCONNECTED};
    if(q->expires_tick<=p.tick||q->expires_tick-p.tick>3600)throw Error{NA_DEADLINE_EXCEEDED};
    if(q->id==p.accepted.id){if(q->mode!=p.accepted.mode||q->world!=p.accepted.world||q->expires_tick!=p.accepted.expires_tick||q->x!=p.accepted.x||q->z!=p.accepted.z)throw Error{NA_CONFLICT};return;}
    if(q->id<p.accepted.id)throw Error{NA_CONFLICT};
    auto r=sized<na_coop_message_request>();r.channel=1;r.data_size=sizeof(*q);r.message_id=q->id;r.target=p.companion;r.ttl_ns=60000000000ULL;std::memcpy(r.data,q,sizeof(*q));auto out=sized<na_coop_message>();check(na_coop_send(p.rt,p.leader,&r,&out));p.accepted=*q;++p.messages;
});}
uint32_t tm_step(uint64_t h,const tm_observation* o,tm_decision* d){return boundary([&]{auto& p=get(h);
    if(!o||!d||o->size!=sizeof(*o)||d->size!=sizeof(*d)||o->reserved||o->peer_online>1||o->resource_available>1)throw Error{NA_INVALID_ARGUMENT};
    *d={};d->size=sizeof(*d);
    if(o->world!=p.config.world)throw Error{NA_STALE_WORLD};
    const double vals[]={o->self_x,o->self_z,o->leader_x,o->leader_z,o->resource_x,o->resource_z,o->exit_x,o->exit_z};for(auto x:vals)if(!valid_number(x))throw Error{NA_INVALID_ARGUMENT};
    if(o->tick<=p.tick)throw Error{NA_STALE_OBSERVATION};
    if(bool(o->peer_online)!=p.online)throw Error{NA_CONFLICT};
    if(p.paused)throw Error{NA_PAUSED};
    if(p.unknown)throw Error{NA_CONFLICT};
    if(p.dispatch)throw Error{NA_BUSY};
    const auto begin=now();p.tick=o->tick;p.host_event(NA_HOST_FRAME);p.observe(*o);
    if(p.online){for(unsigned j=0;j<32;++j){na_coop_receive_query q{sizeof(q),1,p.intent_cursor};auto msg=sized<na_coop_message>();auto s=na_coop_receive(p.rt,p.companion,&q,&msg);if(s==NA_NOT_FOUND)break;check(s);p.intent_cursor=msg.sequence;if(msg.data_size!=sizeof(tm_intent))throw Error{NA_CORRUPT_DATA};std::memcpy(&p.intent,msg.data,sizeof(p.intent));check(na_debug_goal(p.rt,p.companion,p.intent.id));}}
    auto effective=p.intent;if(effective.expires_tick<=p.tick)effective.mode=TM_HOLD;
    if(!p.config.cooperative){effective.mode=TM_ASSIST;effective.id=0;}
    auto choice=p.strategy.choose(*o,effective,p.config.cooperative!=0);
    if(p.action){bool replace=p.active.intent_id!=effective.id||choice.kind!=p.active.kind||(p.config.cooperative&&(!p.online||effective.mode==TM_HOLD||effective.mode==TM_MANUAL));if(choice.kind==TM_MOVE&&std::hypot(choice.x-p.active.x,choice.z-p.active.z)>.75)replace=true;
        if(replace){check(na_action_cancel(p.rt,p.action));p.prepare(NA_ADAPTER_CANCEL);p.cancel=true;*d=p.active;d->kind=TM_CANCEL;d->intent_id=effective.id;++p.cancellations;}else{d->mode=effective.mode;d->intent_id=effective.id;}
    }else if(choice.kind){if(p.action_id>=p.config.action_limit)throw Error{NA_CAPACITY_EXCEEDED};if(choice.kind==TM_INTERACT){na_coop_claim_query q{sizeof(q),NA_COOP_RESOURCE,1};auto old=sized<na_coop_claim_view>();auto status=na_coop_inspect(p.rt,p.companion,&q,&old);if(status!=NA_OK&&status!=NA_NOT_FOUND)check(status);na_coop_claim_request r{sizeof(r),NA_COOP_RESOURCE,1,++p.claim_request,old.version,60000000000ULL};p.claim=sized<na_coop_claim_view>();check(na_coop_claim(p.rt,p.companion,&r,&p.claim));++p.claims;}
        auto info=sized<na_agent_info>();check(na_agent_get_info(p.rt,p.companion,&info));auto a=sized<na_action>();a.protocol={1,0,0,0};a.identity=info.identity;a.action_id=++p.action_id;a.observation_sequence=info.observation_sequence;a.deadline_monotonic_ns=now()+30000000000ULL;a.valid_until_tick=UINT64_MAX;text(a.capability,choice.kind==TM_MOVE?"actor.move":choice.kind==TM_INTERACT?"actor.assist":"actor.support");if(choice.kind==TM_MOVE){a.parameter_count=1;text(a.parameters[0].name,"destination");a.parameters[0].value.kind=NA_VECTOR3;a.parameters[0].value.vector={choice.x,0,choice.z};}check(na_action_submit(p.rt,p.companion,&a,&p.action));p.prepare(NA_ADAPTER_EXECUTE);p.active={sizeof(tm_decision),choice.kind,effective.mode,0,p.config.world,p.action_id,effective.id,p.claim.version,0,choice.x,choice.z};*d=p.active;
    }else{d->mode=effective.mode;d->intent_id=effective.id;}d->world=p.config.world;d->decision_ns=now()-begin;
});}
uint32_t tm_feedback(uint64_t h,uint64_t id,uint32_t state){return boundary([&]{auto& p=get(h);if(!p.action||id!=p.active.action_id)throw Error{NA_CONFLICT};if(state!=NA_RUNNING&&state!=NA_SUCCEEDED&&state!=NA_FAILED&&state!=NA_CANCELLED&&state!=NA_OUTCOME_UNKNOWN)throw Error{NA_INVALID_ARGUMENT};if(p.cancel&&state!=NA_CANCELLED&&state!=NA_OUTCOME_UNKNOWN)throw Error{NA_CONFLICT};if(!p.cancel&&state==NA_CANCELLED)throw Error{NA_CONFLICT};p.terminal(state);});}
uint32_t tm_presence(uint64_t h,uint32_t online){return boundary([&]{auto& p=get(h);if(online>1)throw Error{NA_INVALID_ARGUMENT};if(p.paused)throw Error{NA_PAUSED};if(p.online==bool(online))return;
    if(!online){p.host_event(NA_HOST_ENTITY_DESTROYED);p.leader=0;p.intent.mode=TM_HOLD;}
    else{++p.leader_generation;p.host_event(NA_HOST_ENTITY_ADDED);na_agent_binding b{sizeof(b),3,1,p.leader_generation};check(na_agent_bind(p.rt,p.session,&b,&p.leader));}
    p.online=online!=0;
});}
uint32_t tm_pause(uint64_t h,uint32_t value){return boundary([&]{auto& p=get(h);if(value>1)throw Error{NA_INVALID_ARGUMENT};if(value&&p.action)throw Error{NA_BUSY};if(p.paused==bool(value))return;p.host_event(value?NA_HOST_PAUSE:NA_HOST_RESUME);p.paused=value!=0;});}
uint32_t tm_get_stats(uint64_t h,tm_stats* out){return boundary([&]{auto& p=get(h);if(!out||out->size!=sizeof(*out))throw Error{NA_INVALID_ARGUMENT};auto s=sized<na_trace_stats>();check(na_trace_get_stats(p.rt,&s));*out={sizeof(tm_stats),p.intent.mode,uint32_t(p.online),uint32_t(p.paused),p.rt,p.host,p.leader,p.companion,p.config.world,p.action_id,p.cancellations,p.messages,p.claims,p.unknown,p.intent.id,p.tick,p.action?p.active.action_id:0,s.recorded};});}
uint32_t tm_export(uint64_t h,const char* path){return boundary([&]{auto& p=get(h);if(!path||!path[0])throw Error{NA_INVALID_ARGUMENT};std::ofstream out(path,std::ios::binary);if(!out)throw Error{NA_IO_ERROR};uint64_t cursor=0;for(unsigned n=0;n<2049;++n){na_trace_query q{sizeof(q),0,cursor,0};auto page=sized<na_trace_page>();check(na_trace_read(p.rt,&q,&page));for(unsigned j=0;j<page.count;++j){auto& e=page.events[j];out<<"{\"sequence\":"<<e.sequence<<",\"operation\":"<<e.operation<<",\"stage\":"<<e.stage<<",\"status\":"<<e.status<<",\"state\":"<<e.state<<",\"agent\":"<<e.agent<<",\"world\":"<<e.identity.world_generation<<",\"action\":"<<e.action_id<<",\"tick\":"<<e.host_tick<<",\"duration_ns\":"<<e.duration_ns<<"}\n";}if(!page.count)break;cursor=page.next_sequence;}if(!out)throw Error{NA_IO_ERROR};});}
uint32_t tm_close(uint64_t h){return boundary([&]{auto& p=get(h);if(p.dispatch)throw Error{NA_BUSY};check(na_runtime_destroy(p.rt));p.rt=0;contexts.erase(h);});}
}
