#include "native_agent/planner.h"
#ifdef NA_WITH_PLANNER
#include "planner_internal.hpp"
#include "model_internal.hpp"
#include "model_json.hpp"
#include "native_agent/policy.h"
#include "handles.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <locale>
#include <sstream>
namespace native_agent::planning {
namespace {
bool finite(double v) {return std::isfinite(v)&&std::abs(v)<=1e9;}
bool id(unsigned v) {return v>0&&v<=1000000;}
}
na_status validate(const na_planner_request& q) {
    if(q.struct_size<sizeof(q)||!q.goal_count||q.goal_count>4||!q.option_count||q.option_count>8||q.memory_count>4||q.feature_count>8||q.reserved||!q.observation_sequence||!q.plan_revision||!q.deadline_monotonic_ns)return NA_INVALID_ARGUMENT;
    if(q.deadline_monotonic_ns<=models::now())return NA_DEADLINE_EXCEEDED;
    for(unsigned i=0;i<q.feature_count;++i)if(!finite(q.observation[i]))return NA_INVALID_ARGUMENT;
    for(unsigned i=0;i<q.goal_count;++i){if(!id(q.goals[i].id)||q.goals[i].reserved||!finite(q.goals[i].target))return NA_INVALID_ARGUMENT;for(unsigned j=0;j<i;++j)if(q.goals[i].id==q.goals[j].id)return NA_CONFLICT;}
    for(unsigned i=0;i<q.option_count;++i){if(!id(q.options[i].id)||q.options[i].reserved)return NA_INVALID_ARGUMENT;for(unsigned j=0;j<i;++j)if(q.options[i].id==q.options[j].id)return NA_CONFLICT;for(unsigned j=0;j<q.feature_count;++j)if(!finite(q.options[i].features[j]))return NA_INVALID_ARGUMENT;}
    for(unsigned i=0;i<q.memory_count;++i){const auto& m=q.memories[i];if(!id(m.key_id)||m.reserved||!finite(m.minimum)||!finite(m.maximum)||m.minimum>m.maximum)return NA_INVALID_ARGUMENT;for(unsigned j=0;j<i;++j)if(m.key_id==q.memories[j].key_id)return NA_CONFLICT;}
    return NA_OK;
}
std::string payload(unsigned provider,unsigned output,const na_planner_request& q) {
    std::ostringstream d;d.imbue(std::locale::classic());d<<std::setprecision(17)<<"{\"observation\":[";
    for(unsigned i=0;i<q.feature_count;++i){if(i)d<<',';d<<q.observation[i];}d<<"],\"goals\":[";
    for(unsigned i=0;i<q.goal_count;++i){if(i)d<<',';d<<"{\"id\":"<<q.goals[i].id<<",\"target\":"<<q.goals[i].target<<'}';}d<<"],\"options\":[";
    for(unsigned i=0;i<q.option_count;++i){if(i)d<<',';d<<"{\"id\":"<<q.options[i].id<<",\"features\":[";for(unsigned j=0;j<q.feature_count;++j){if(j)d<<',';d<<q.options[i].features[j];}d<<"]}";}d<<"],\"memory_rules\":[";
    for(unsigned i=0;i<q.memory_count;++i){if(i)d<<',';const auto& m=q.memories[i];d<<"{\"key_id\":"<<m.key_id<<",\"minimum\":"<<m.minimum<<",\"maximum\":"<<m.maximum<<'}';}d<<"]}";
    return std::string("{\"model\":\"")+models::model_name(provider)+"\",\"messages\":[{\"role\":\"system\",\"content\":\"Propose a short bounded plan using only supplied numeric data. Choose one supplied goal_id and 1 to 4 ordered option ids in steps. Prefer options with larger first feature toward the target. Return exactly JSON {goal_id:integer,steps:[integer],memory:[{key_id:integer,value:number}]}, with quoted keys. Include exactly one entry for every supplied memory rule, within its range; empty memory if none. No extra fields, tools, code, text, authorization changes or world edits. These are proposals only.\"},{\"role\":\"user\",\"content\":"+models::json::quote(d.str())+"}],\"temperature\":0,\"response_format\":{\"type\":\"json_object\"},"+(provider==1?"\"max_completion_tokens\":" : "\"max_tokens\":")+std::to_string(output)+(provider==1?",\"thinking\":{\"type\":\"disabled\"}}":",\"enable_thinking\":false}");
}
na_status parse(const std::string& body,const na_planner_request& q,na_planner_proposal& proposal,na_model_result& result) {
    try {
        namespace j=models::json;const auto root=j::Parser(body).parse();const auto& choices=root.at("choices");
        if(choices.kind!=j::Value::array||choices.items.size()!=1)return NA_CORRUPT_DATA;
        const auto& c=choices.items[0];if(c.at("finish_reason").kind!=j::Value::string||c.at("finish_reason").text!="stop")return NA_CORRUPT_DATA;
        const auto& content=c.at("message").at("content");if(content.kind!=j::Value::string)return NA_CORRUPT_DATA;
        const auto v=j::Parser(content.text).parse();if(v.kind!=j::Value::object||v.fields.size()!=3)return NA_CORRUPT_DATA;
        na_planner_proposal p{};p.goal_id=v.at("goal_id").integer();bool found=false;for(unsigned i=0;i<q.goal_count;++i)found|=q.goals[i].id==p.goal_id;if(!found)return NA_PERMISSION_DENIED;
        const auto& steps=v.at("steps");const auto& mem=v.at("memory");if(steps.kind!=j::Value::array||steps.items.empty()||steps.items.size()>4||mem.kind!=j::Value::array||mem.items.size()!=q.memory_count)return NA_CORRUPT_DATA;
        p.step_count=static_cast<unsigned>(steps.items.size());p.memory_count=static_cast<unsigned>(mem.items.size());
        for(unsigned i=0;i<p.step_count;++i){p.steps[i]=steps.items[i].integer();found=false;for(unsigned k=0;k<q.option_count;++k)found|=q.options[k].id==p.steps[i];if(!found)return NA_PERMISSION_DENIED;}
        for(unsigned i=0;i<p.memory_count;++i){const auto& m=mem.items[i];if(m.kind!=j::Value::object||m.fields.size()!=2)return NA_CORRUPT_DATA;auto& out=p.memories[i];out.key_id=m.at("key_id").integer();const auto& value=m.at("value");if(value.kind!=j::Value::number)return NA_CORRUPT_DATA;out.value=value.numeric;found=false;for(unsigned k=0;k<q.memory_count;++k)if(q.memories[k].key_id==out.key_id){const auto& rule=q.memories[k];if(out.value<rule.minimum||out.value>rule.maximum)return NA_PERMISSION_DENIED;out.expected_version=rule.expected_version;found=true;}if(!found)return NA_PERMISSION_DENIED;for(unsigned k=0;k<i;++k)if(p.memories[k].key_id==out.key_id)return NA_CONFLICT;}
        const auto& usage=root.at("usage");result.input_tokens=usage.at("prompt_tokens").integer();result.output_tokens=usage.at("completion_tokens").integer();
        auto details=usage.fields.find("prompt_tokens_details");if(details!=usage.fields.end()){auto hit=details->second.fields.find("cached_tokens");if(hit!=details->second.fields.end())result.cached_tokens=hit->second.integer();}if(result.cached_tokens>result.input_tokens)return NA_CORRUPT_DATA;
        const auto& response=root.at("id");if(response.kind!=j::Value::string||response.text.empty()||response.text.size()>=sizeof(result.response_id)||!std::all_of(response.text.begin(),response.text.end(),[](unsigned char ch){return std::isalnum(ch)||ch=='-'||ch=='_'||ch=='.';}))return NA_CORRUPT_DATA;
        std::strcpy(result.response_id,response.text.c_str());proposal=p;return NA_OK;
    }catch(...){return NA_CORRUPT_DATA;}
}
}
namespace {
using namespace native_agent;
struct Record {na_handle id=0,runtime=0,agent=0;na_agent_info identity{};na_planner_request request{};std::shared_ptr<na_planner_proposal> parsed;};
struct Planner {std::mutex mutex;na_planner_config config{};std::unique_ptr<models::Context> backend;std::array<Record,4> tasks{};};
std::mutex registry_mutex;struct Entry {na_handle id=0;std::shared_ptr<Planner> planner;};std::array<Entry,8> registry;
std::shared_ptr<Planner> find(na_handle h){std::lock_guard<std::mutex> l(registry_mutex);for(auto& e:registry)if(e.id==h&&h)return e.planner;return {};}
template<class F>na_status safe(F f)noexcept{try{return f();}catch(const std::bad_alloc&){return NA_CAPACITY_EXCEEDED;}catch(...){return NA_INTERNAL_ERROR;}}
na_status current(na_handle rt,na_handle agent,const na_planner_request& q,na_agent_info& a){
    a.struct_size=sizeof(a);auto rc=na_agent_get_info(rt,agent,&a);if(rc)return rc;if(!a.owner_thread)return NA_WRONG_THREAD;if(a.paused)return NA_PAUSED;if(a.observation_sequence!=q.observation_sequence)return NA_STALE_OBSERVATION;
    na_policy_state s{};s.struct_size=sizeof(s);rc=na_policy_get(rt,agent,&s);if(rc)return rc;return s.revision==q.plan_revision?static_cast<na_status>(NA_OK):static_cast<na_status>(NA_CONFLICT);
}
na_status get(Planner& p,Record& t,na_planner_proposal& out){
    na_model_result r{};r.struct_size=sizeof(r);auto rc=p.backend->get(t.id,r);if(rc)return rc;
    if(r.state==NA_MODEL_SUCCEEDED){out=*t.parsed;out.struct_size=sizeof(out);out.provider=p.config.backend.provider;out.world_generation=t.identity.identity.world_generation;out.observation_sequence=t.request.observation_sequence;out.plan_revision=t.request.plan_revision;}
    out.transport=r;return NA_OK;
}
}
#ifdef NA_PLANNER_TEST
na_handle native_agent::planning::open_test(const na_planner_config& c,std::unique_ptr<models::Transport> transport){
    auto p=std::make_shared<Planner>();p->config=c;p->backend=std::make_unique<models::Context>(c.backend,"test-credential",std::move(transport));
    std::lock_guard<std::mutex> l(registry_mutex);for(auto& e:registry)if(!e.id){e.id=detail::new_handle(detail::HandleKind::planner);e.planner=std::move(p);return e.id;}throw std::runtime_error("test registry full");
}
#endif
extern "C" {
na_status NA_CALL na_planner_open(const na_planner_config* c,na_handle* out)noexcept{
    if(!out)return NA_INVALID_ARGUMENT;
    *out=0;if(!c)return NA_INVALID_ARGUMENT;
    return safe([&]()->na_status{if(c->struct_size<sizeof(*c)||c->reserved0||c->reserved1||c->allow_remote>1)return NA_INVALID_ARGUMENT;if(!c->allow_remote)return NA_PERMISSION_DENIED;auto rc=models::validate(c->backend);if(rc)return rc;auto key=models::credential(c->backend);if(key.empty())return NA_NOT_FOUND;
        std::lock_guard<std::mutex> l(registry_mutex);for(auto& e:registry)if(!e.id){auto p=std::make_shared<Planner>();p->config=*c;p->backend=std::make_unique<models::Context>(c->backend,std::move(key),models::https_transport());e.id=detail::new_handle(detail::HandleKind::planner);e.planner=std::move(p);*out=e.id;return NA_OK;}return NA_CAPACITY_EXCEEDED;});
}
na_status NA_CALL na_planner_submit(na_handle h,na_handle rt,na_handle agent,const na_planner_request* q,na_handle* out)noexcept{
    if(!out)return NA_INVALID_ARGUMENT;
    *out=0;if(!q)return NA_INVALID_ARGUMENT;
    return safe([&]()->na_status{auto p=find(h);if(!p)return NA_INVALID_HANDLE;auto rc=planning::validate(*q);if(rc)return rc;na_agent_info a{};rc=current(rt,agent,*q,a);if(rc)return rc;
        std::lock_guard<std::mutex> l(p->mutex);for(auto& t:p->tasks)if(!t.id){auto parsed=std::make_shared<na_planner_proposal>();const auto copy=*q;na_model_request stub{};stub.observation_sequence=q->observation_sequence;stub.deadline_monotonic_ns=q->deadline_monotonic_ns;
            na_handle task=0;rc=p->backend->submit_custom(stub,planning::payload(p->config.backend.provider,p->config.backend.max_output_tokens,*q),[copy,parsed](const std::string& body,na_model_result& r){return planning::parse(body,copy,*parsed,r);},task);if(rc)return rc;t={task,rt,agent,a,*q,std::move(parsed)};*out=task;return NA_OK;}return NA_BACKPRESSURE;});
}
na_status NA_CALL na_planner_get(na_handle h,na_handle task,na_planner_proposal* out)noexcept{
    if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return safe([&]()->na_status{auto p=find(h);if(!p)return NA_INVALID_HANDLE;std::lock_guard<std::mutex> l(p->mutex);for(auto& t:p->tasks)if(t.id==task&&task)return get(*p,t,*out);return NA_INVALID_HANDLE;});
}
na_status NA_CALL na_planner_review(na_handle h,na_handle task,na_handle rt,na_handle agent,na_planner_proposal* out)noexcept{
    if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);
    return safe([&]()->na_status{auto p=find(h);if(!p)return NA_INVALID_HANDLE;std::lock_guard<std::mutex> l(p->mutex);for(auto& t:p->tasks)if(t.id==task&&task){
        if(t.runtime!=rt||t.agent!=agent)return NA_PERMISSION_DENIED;
        na_agent_info a{};auto rc=current(rt,agent,t.request,a);if(rc)return rc;if(a.identity.world_generation!=t.identity.identity.world_generation||a.entity_generation!=t.identity.entity_generation)return NA_STALE_WORLD;
        if(models::now()>=t.request.deadline_monotonic_ns)return NA_DEADLINE_EXCEEDED;
        na_planner_proposal v{};v.struct_size=sizeof(v);rc=get(*p,t,v);if(rc)return rc;if(v.transport.state<NA_MODEL_SUCCEEDED)return NA_BUSY;if(v.transport.result_status)return v.transport.result_status;*out=v;return NA_OK;}return NA_INVALID_HANDLE;});
}
na_status NA_CALL na_planner_cancel(na_handle h,na_handle task)noexcept{return safe([&]()->na_status{auto p=find(h);return p?p->backend->cancel(task):static_cast<na_status>(NA_INVALID_HANDLE);});}
na_status NA_CALL na_planner_release(na_handle h,na_handle task)noexcept{return safe([&]()->na_status{auto p=find(h);if(!p)return NA_INVALID_HANDLE;std::lock_guard<std::mutex> l(p->mutex);for(auto& t:p->tasks)if(t.id==task&&task){auto rc=p->backend->release(task);if(!rc)t={};return rc;}return NA_INVALID_HANDLE;});}
na_status NA_CALL na_planner_get_info(na_handle h,na_model_info* out)noexcept{if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);return safe([&]()->na_status{auto p=find(h);return p?p->backend->info(*out):static_cast<na_status>(NA_INVALID_HANDLE);});}
na_status NA_CALL na_planner_close(na_handle h)noexcept{return safe([&]()->na_status{std::shared_ptr<Planner> retired;{std::lock_guard<std::mutex> l(registry_mutex);for(auto& e:registry)if(e.id==h&&h){std::lock_guard<std::mutex> inner(e.planner->mutex);auto rc=e.planner->backend->close();if(rc)return rc;retired=std::move(e.planner);e.id=0;break;}}if(!retired)return NA_INVALID_HANDLE;retired.reset();return NA_OK;});}
}
#else
extern "C" {
na_status NA_CALL na_planner_open(const na_planner_config*,na_handle* out)noexcept{if(!out)return NA_INVALID_ARGUMENT;
    *out=0;return NA_UNSUPPORTED;}
na_status NA_CALL na_planner_submit(na_handle,na_handle,na_handle,const na_planner_request*,na_handle* out)noexcept{if(!out)return NA_INVALID_ARGUMENT;
    *out=0;return NA_UNSUPPORTED;}
na_status NA_CALL na_planner_get(na_handle,na_handle,na_planner_proposal* out)noexcept{if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);return NA_UNSUPPORTED;}
na_status NA_CALL na_planner_review(na_handle h,na_handle task,na_handle,na_handle,na_planner_proposal* out)noexcept{return na_planner_get(h,task,out);}
na_status NA_CALL na_planner_cancel(na_handle,na_handle)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_planner_release(na_handle,na_handle)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_planner_get_info(na_handle,na_model_info* out)noexcept{if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;
    *out={};out->struct_size=sizeof(*out);return NA_UNSUPPORTED;}
na_status NA_CALL na_planner_close(na_handle)noexcept{return NA_UNSUPPORTED;}
}
#endif
