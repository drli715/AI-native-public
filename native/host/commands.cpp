#include "commands.hpp"
#include "native_agent/c_api.h"
#include "native_agent/contracts.hpp"
#include "native_agent/adapter.h"
#include "native_agent/lifecycle.h"
#include "native_agent/memory.h"
#include "native_agent/scheduler.h"
#include "native_agent/action.h"
#include "native_agent/perception.h"
#include "native_agent/policy.h"
#include "native_agent/model.h"
#include "native_agent/planner.h"
#include "native_agent/learning.h"
#include "native_agent/cooperation.h"
#include "native_agent/recovery.h"
#include "native_agent/debug.h"
#include <thread>
#include <chrono>
#include <algorithm>
#include <charconv>
#include <deque>
#include <fstream>
#include <cstring>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <vector>
namespace {
constexpr std::size_t max_frame=65536, max_batch=32, max_events=128;
constexpr std::size_t max_image_frame=2*NA_PERCEPTION_IMAGE_MAX+16384;
struct Spec { const char* name; const char* args; };
constexpr Spec specs[] = {
    {"na_abi_version",""},{"na_get_version",""},{"na_error_name","status"},{"na_monotonic_ns",""},
    {"na_runtime_create","max_agents abi_major abi_minor"},{"na_runtime_destroy","runtime"},
    {"na_runtime_get_info","runtime"},{"na_agent_reserve","runtime"},{"na_agent_release","runtime agent"},
    {"na_agent_is_active","runtime agent"},{"na_validate_protocol","version_hex"},
    {"na_validate_capability","capability_hex"},{"na_validate_action","action_hex capability_hex_or_dash context_hex"},
    {"na_validate_observation","observation_hex context_hex max_age_ns"},
    {"na_adapter_preflight","manifest_hex directions"},
    {"na_adapter_add_mapping","manifest_hex mapping_hex"},
    {"na_adapter_prepare","manifest_hex request_hex context_hex"},
    {"na_adapter_complete","manifest_hex packet_hex reply_hex context_hex"},
    {"na_host_attach","runtime config_hex"},{"na_host_detach","runtime host"},
    {"na_host_get_info","runtime host"},{"na_host_event","runtime host event_hex"},
    {"na_session_create","runtime host config_hex"},{"na_session_destroy","runtime session"},
    {"na_agent_bind","runtime session binding_hex"},{"na_agent_unbind","runtime agent"},
    {"na_agent_get_info","runtime agent"},{"na_agent_observe","runtime agent observation_hex"},
    {"na_dispatch_begin","runtime agent request_hex"},{"na_dispatch_check","runtime lease"},
    {"na_dispatch_end","runtime lease reply_hex_or_dash"},
    {"na_memory_open","runtime host config_hex"},{"na_memory_close","runtime host"},
    {"na_memory_bind","runtime agent identity_hex"},{"na_memory_put","runtime agent update_hex"},
    {"na_memory_get","runtime agent query_hex"},{"na_memory_stats","runtime host"},
    {"na_memory_flush","runtime host"},{"na_memory_checkpoint","runtime host"},
    {"na_scheduler_open","runtime host config_hex"},{"na_scheduler_close","runtime host"},{"na_scheduler_stats","runtime host"},
    {"na_schedule_submit","runtime agent request_hex"},{"na_schedule_claim","runtime lane"},{"na_schedule_check","runtime lease"},
    {"na_schedule_complete","runtime lease result_hex"},{"na_schedule_cancel","runtime task"},{"na_schedule_get","runtime task"},
    {"na_schedule_take","runtime host"},{"na_schedule_release","runtime task"},{"na_schedule_batch","runtime batch_hex"},
    {"na_action_submit","runtime agent action_hex"},{"na_action_get","runtime action"},
    {"na_action_prepare","runtime action operation deadline_ns"},{"na_action_complete","runtime lease reply_hex_or_dash"},
    {"na_action_cancel","runtime action"},{"na_action_export","runtime action"},
    {"na_action_recover","runtime action snapshot_hex"},{"na_action_release","runtime action"},{"na_action_batch","runtime batch_hex"},
    {"na_perception_open","runtime host config_hex"},{"na_perception_close","runtime host"},
    {"na_perception_publish","runtime agent frame_hex pixels_hex_or_dash"},{"na_perception_acquire","runtime agent frame"},
    {"na_perception_read","runtime lease offset size"},{"na_perception_complete","runtime lease output_hex_or_dash"},
    {"na_perception_release","runtime frame"},{"na_perception_get_stats","runtime host"},
    {"na_policy_load","runtime agent graph_hex"},{"na_policy_tick","runtime agent input_hex"},
    {"na_policy_get","runtime agent"},{"na_policy_resolve","runtime agent token result"},
    {"na_policy_interrupt","runtime agent"},{"na_policy_restart","runtime agent"},{"na_policy_clear","runtime agent"},
    {"na_model_open","config_hex"},{"na_model_submit","model request_hex png_hex_or_dash"},
    {"na_model_get","model task"},{"na_model_cancel","model task"},{"na_model_release","model task"},
    {"na_model_get_info","model"},{"na_model_close","model"},
    {"na_planner_open","config_hex"},{"na_planner_submit","planner runtime agent request_hex"},
    {"na_planner_get","planner task"},{"na_planner_review","planner task runtime agent"},
    {"na_planner_cancel","planner task"},{"na_planner_release","planner task"},
    {"na_planner_get_info","planner"},{"na_planner_close","planner"},
    {"na_memory_review_proposal","runtime agent proposal_hex rule_hex decision"},
    {"na_memory_revoke_proposal","runtime agent key_id proposal_id expected_version"},
    {"na_memory_get_review","runtime agent key_id"},
    {"na_trainer_train","request_hex"},{"na_weights_seal","package_hex"},
    {"na_weights_open","config_hex"},{"na_weights_register","weights package_hex"},
    {"na_weights_activate","weights version expected_generation"},{"na_weights_rollback","weights expected_generation"},
    {"na_weights_acquire","weights"},{"na_weights_predict","weights lease input_hex"},
    {"na_weights_release","weights lease"},{"na_weights_get_info","weights"},
    {"na_weights_get_package","weights version"},{"na_weights_close","weights"},
    {"na_coop_open","runtime host config_hex"},{"na_coop_close","runtime host"},
    {"na_coop_send","runtime agent request_hex"},{"na_coop_receive","runtime agent query_hex"},
    {"na_coop_claim","runtime agent request_hex"},{"na_coop_inspect","runtime agent query_hex"},
    {"na_coop_update","runtime agent change_hex"},{"na_coop_resolve","runtime agent resolution_hex"},
    {"na_coop_get_stats","runtime agent"},
    {"na_recovery_open","runtime host config_hex"},{"na_recovery_commit","runtime host weights expected_generation"},
    {"na_recovery_restore","runtime host"},{"na_recovery_charge_budget","runtime host charge_hex"},
    {"na_recovery_prepare","runtime host action operation deadline_ns"},{"na_recovery_complete","runtime host lease reply_hex_or_dash"},
    {"na_recovery_checkpoint","runtime host"},{"na_recovery_get_info","runtime host"},
    {"na_recovery_get_agent","runtime host index"},{"na_recovery_get_action","runtime host index"},
    {"na_recovery_close","runtime host"},
    {"na_debug_open","runtime config_hex"},{"na_debug_close","runtime"},
    {"na_trace_read","runtime query_hex"},{"na_trace_get_stats","runtime"},
    {"na_debug_agent","runtime agent"},{"na_debug_list","runtime host index"},
    {"na_debug_goal","runtime agent goal_id"},{"na_trace_model_sample","runtime agent model task"}
};
bool number(const std::string& value, std::uint64_t& output) {
    if(value.empty()) return false;
    auto result=std::from_chars(value.data(),value.data()+value.size(),output);
    return result.ec==std::errc{} && result.ptr==value.data()+value.size();
}
int digit(char c) { if(c>='0' && c<='9') return c-'0'; if(c>='a' && c<='f') return c-'a'+10; if(c>='A' && c<='F') return c-'A'+10; return -1; }
bool unhex(const std::string& input, unsigned char* output, std::size_t size) {
    if(input.size()!=size*2) return false;
    for(std::size_t i=0;i<size;++i) { auto a=digit(input[i*2]),b=digit(input[i*2+1]); if(a<0 || b<0) return false; output[i]=static_cast<unsigned char>(a*16+b); }
    return true;
}
template<class T> bool unpack(const std::string& input, T& output) { return unhex(input,reinterpret_cast<unsigned char*>(&output),sizeof(output)); }
template<class T> std::string hex(const T& input) {
    static constexpr char digits[]="0123456789abcdef";
    const auto bytes=reinterpret_cast<const unsigned char*>(&input); std::string result(sizeof(input)*2,'0');
    for(std::size_t i=0;i<sizeof(input);++i) { result[i*2]=digits[bytes[i]>>4]; result[i*2+1]=digits[bytes[i]&15]; }
    return result;
}
template<class T> std::string packed(const T& input) { return "{\"hex\":\""+hex(input)+"\"}"; }
std::string report_json(const na_adapter_report& report) {
    std::string result="{\"hex\":\""+hex(report)+"\",\"ready\":"+(report.ready?"true":"false")+",\"omitted_count\":"+std::to_string(report.omitted_count)+",\"gaps\":[";
    for(std::uint32_t i=0;i<report.gap_count;++i) {
        const auto& g=report.gaps[i]; if(i) result+=",";
        result+="{\"code\":"+std::to_string(g.code)+",\"directions\":"+std::to_string(g.directions)+",\"capability\":\""+g.capability+"\",\"remediation\":\""+g.remediation+"\"}";
    }
    return result+"]}";
}
struct Request { std::uint64_t id=0; std::string operation; std::vector<std::string> args; bool valid=false; };
Request parse(const std::string& line) {
    Request request; std::istringstream input(line); std::string id,word;
    if(!(input>>id) || !number(id,request.id) || request.id==0 || !(input>>request.operation)) return request;
    while(input>>word) { if(request.args.size()==8) return request; request.args.push_back(word); }
    request.valid=true; return request;
}
std::string response(std::uint64_t id, na_status status, const std::string& result="null") {
    return "{\"id\":"+std::to_string(id)+",\"status\":"+std::to_string(status)+",\"error\":\""+native_agent::error_name(static_cast<native_agent::ErrorCode>(status))+"\",\"result\":"+result+"}";
}
struct Event { std::uint64_t sequence; const char* operation; na_handle runtime,agent; };
std::string event_json(const Event& event) {
    return "{\"event\":true,\"sequence\":"+std::to_string(event.sequence)+",\"operation\":\""+event.operation+"\",\"runtime\":"+std::to_string(event.runtime)+",\"agent\":"+std::to_string(event.agent)+"}";
}
class Shell {
    struct OwnedLease { na_handle runtime,lease; std::uint32_t permissions; };
    struct OwnedWork { na_handle runtime,lease,task; };
public:
    explicit Shell(std::uint32_t permissions):permissions_(permissions) { owned_.reserve(64); leases_.reserve(64*NA_MAX_DISPATCHES); work_.reserve(64*16); }
    ~Shell() {
        for(const auto& l:weight_leases_)na_weights_release(l.first,l.second);
        for(auto h:weights_)na_weights_close(h);
        for(const auto& task:planner_tasks_) na_planner_cancel(task.first,task.second);
        for(const auto& task:planner_tasks_) {
            na_planner_proposal r{};r.struct_size=sizeof(r);
            while(na_planner_get(task.first,task.second,&r)==NA_OK&&r.transport.state<NA_MODEL_SUCCEEDED)std::this_thread::sleep_for(std::chrono::milliseconds(2));
            na_planner_release(task.first,task.second);
        }
        for(auto planner:planners_)na_planner_close(planner);
        for(const auto& task:model_tasks_) na_model_cancel(task.first,task.second);
        for(const auto& task:model_tasks_) {
            na_model_result r{};r.struct_size=sizeof(r);
            while(na_model_get(task.first,task.second,&r)==NA_OK&&r.state<NA_MODEL_SUCCEEDED)std::this_thread::sleep_for(std::chrono::milliseconds(2));
            na_model_release(task.first,task.second);
        }
        for(auto model:models_)na_model_close(model);
        for(const auto& lease:perception_leases_) { na_perception_completion c{}; c.struct_size=sizeof(c); na_perception_complete(lease.runtime,lease.lease,nullptr,&c); }
        for(const auto& work:work_) { na_schedule_cancel(work.runtime,work.task); na_task_result r{}; r.struct_size=sizeof(r); r.result_status=NA_INTERNAL_ERROR; na_schedule_complete(work.runtime,work.lease,&r); }
        for(const auto& lease:leases_) { na_adapter_response out{}; out.struct_size=sizeof(out); na_dispatch_end(lease.runtime,lease.lease,nullptr,&out); }
        for(auto handle:owned_) na_runtime_destroy(handle);
    }
    std::string execute(const std::string& input, bool meta=true) {
        auto r=parse(input);
        if(!r.valid || input.size()>(r.operation=="na_perception_publish"?max_image_frame:max_frame)) return response(r.id,NA_INVALID_ARGUMENT);
        const auto& op=r.operation; const auto& a=r.args;
        if(op=="operations" && a.empty()) {
            std::string result="[";
            for(const auto& spec:specs) { if(result.size()>1) result+=","; result+="{\"name\":\""+std::string(spec.name)+"\",\"args\":\""+spec.args+"\"}"; }
            return response(r.id,NA_OK,result+"]");
        }
        if(op=="batch") {
            if(!meta || a.size()!=1 || a[0].size()%2) return response(r.id,NA_INVALID_ARGUMENT);
            std::string decoded(a[0].size()/2,'\0');
            if(!unhex(a[0],reinterpret_cast<unsigned char*>(decoded.data()),decoded.size()) || decoded.find('\0')!=std::string::npos) return response(r.id,NA_INVALID_ARGUMENT);
            std::istringstream lines(decoded); std::string line; std::vector<std::string> requests; std::set<std::uint64_t> ids;
            while(std::getline(lines,line)) {
                auto child=parse(line);
                if(!child.valid || child.operation=="batch" || child.operation=="subscribe" || child.operation=="unsubscribe" || child.operation=="events" || !ids.insert(child.id).second || requests.size()==max_batch)
                    return response(r.id,NA_INVALID_ARGUMENT);
                requests.push_back(line);
            }
            if(requests.empty()) return response(r.id,NA_INVALID_ARGUMENT);
            std::string result="[";
            for(const auto& request:requests) { if(result.size()>1) result+=","; result+=execute(request,false); }
            return response(r.id,NA_OK,result+"]");
        }
        std::uint64_t value=0;
        if(op=="subscribe" || op=="events") {
            if(!meta || a.size()!=1 || !number(a[0],value) || value>sequence_) return response(r.id,NA_INVALID_ARGUMENT);
            if(op=="subscribe") { subscribed_=true; cursor_=value; return response(r.id,NA_OK,"true"); }
            std::string result="{\"gap\":"+std::string(gap(value)?"true":"false")+",\"latest\":"+std::to_string(sequence_)+",\"events\":[";
            bool first=true;
            for(const auto& event:events_) if(event.sequence>value) { if(!first) result+=","; first=false; result+=event_json(event); }
            return response(r.id,NA_OK,result+"]}");
        }
        if(op=="unsubscribe") { if(!meta || !a.empty()) return response(r.id,NA_INVALID_ARGUMENT); subscribed_=false; return response(r.id,NA_OK,"true"); }
        na_status status=NA_UNSUPPORTED; std::string result="null";
        if(op=="na_abi_version" && a.empty()) {
            std::uint32_t major=0,minor=0; status=na_abi_version(&major,&minor);
            result="{\"major\":"+std::to_string(major)+",\"minor\":"+std::to_string(minor)+"}";
        } else if(op=="na_get_version" && a.empty()) {
            char text[64]{}; std::uint32_t required=0; status=na_get_version(text,sizeof(text),&required); result="\""+std::string(text)+"\"";
        } else if(op=="na_error_name" && a.size()==1 && number(a[0],value) && value<=UINT32_MAX) {
            char text[64]{}; std::uint32_t required=0; status=na_error_name(static_cast<std::uint32_t>(value),text,sizeof(text),&required);
            if(status==NA_OK) result="\""+std::string(text)+"\"";
        } else if(op=="na_monotonic_ns" && a.empty()) { status=na_monotonic_ns(&value); result=std::to_string(value);
        } else if(op=="na_runtime_create") {
            std::uint64_t capacity=0,major=0,minor=0;
            if(a.size()!=3 || !number(a[0],capacity) || !number(a[1],major) || !number(a[2],minor) || capacity>UINT32_MAX || major>UINT32_MAX || minor>UINT32_MAX) return response(r.id,NA_INVALID_ARGUMENT);
            na_runtime_config config{sizeof(config),static_cast<std::uint32_t>(major),static_cast<std::uint32_t>(minor),static_cast<std::uint32_t>(capacity)};
            na_handle handle=0; status=na_runtime_create(&config,&handle);
            if(status==NA_OK) { owned_.push_back(handle); add("na_runtime_create",handle,0); result=std::to_string(handle); }
        } else if(op=="na_runtime_destroy" || op=="na_runtime_get_info" || op=="na_agent_reserve" || op=="na_agent_release" || op=="na_agent_is_active") {
            const auto expected=(op=="na_agent_release" || op=="na_agent_is_active")?2u:1u;
            na_handle agent=0;
            if(a.size()!=expected || !number(a[0],value) || (expected==2 && !number(a[1],agent))) return response(r.id,NA_INVALID_ARGUMENT);
            if(std::find(owned_.begin(),owned_.end(),value)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            if(op=="na_runtime_destroy") { status=na_runtime_destroy(value); if(status==NA_OK) { owned_.erase(std::find(owned_.begin(),owned_.end(),value)); add("na_runtime_destroy",value,0); } }
            if(op=="na_runtime_get_info") { na_runtime_info info{sizeof(info),0,0}; status=na_runtime_get_info(value,&info); if(status==NA_OK) result="{\"capacity\":"+std::to_string(info.capacity)+",\"reserved_storage_bytes\":"+std::to_string(info.reserved_storage_bytes)+"}"; }
            if(op=="na_agent_reserve") { status=na_agent_reserve(value,&agent); if(status==NA_OK) { result=std::to_string(agent); add("na_agent_reserve",value,agent); } }
            if(op=="na_agent_release") { status=na_agent_release(value,agent); if(status==NA_OK) add("na_agent_release",value,agent); }
            if(op=="na_agent_is_active") { std::uint32_t active=0; status=na_agent_is_active(value,agent,&active); if(status==NA_OK) result=active?"true":"false"; }
        } else if(op=="na_validate_protocol") {
            na_protocol_version version{}; if(a.size()!=1 || !unpack(a[0],version)) return response(r.id,NA_INVALID_ARGUMENT); status=na_validate_protocol(&version);
        } else if(op=="na_validate_capability") {
            na_capability cap{}; if(a.size()!=1 || !unpack(a[0],cap)) return response(r.id,NA_INVALID_ARGUMENT); status=na_validate_capability(&cap);
        } else if(op=="na_validate_action") {
            na_action action{}; na_capability cap{}; na_validation_context ctx{};
            if(a.size()!=3 || !unpack(a[0],action) || !unpack(a[2],ctx) || (a[1]!="-" && !unpack(a[1],cap))) return response(r.id,NA_INVALID_ARGUMENT);
            if(ctx.granted_permissions & ~permissions_) return response(r.id,NA_PERMISSION_DENIED);
            status=na_validate_action(&action,a[1]=="-"?nullptr:&cap,&ctx);
        } else if(op=="na_validate_observation") {
            na_observation obs{}; na_validation_context ctx{};
            if(a.size()!=3 || !unpack(a[0],obs) || !unpack(a[1],ctx) || !number(a[2],value)) return response(r.id,NA_INVALID_ARGUMENT);
            if(ctx.granted_permissions & ~permissions_) return response(r.id,NA_PERMISSION_DENIED);
            status=na_validate_observation(&obs,&ctx,value);
        } else if(op=="na_adapter_preflight") {
            na_adapter_manifest manifest{}; na_adapter_report report{}; report.struct_size=sizeof(report);
            if(a.size()!=2 || !unpack(a[0],manifest) || !number(a[1],value) || value>15) return response(r.id,NA_INVALID_ARGUMENT);
            status=na_adapter_preflight(&manifest,static_cast<std::uint32_t>(value),&report); result=report_json(report);
        } else if(op=="na_adapter_add_mapping") {
            na_adapter_manifest manifest{}; na_command_mapping mapping{};
            if(a.size()!=2 || !unpack(a[0],manifest) || !unpack(a[1],mapping)) return response(r.id,NA_INVALID_ARGUMENT);
            status=na_adapter_add_mapping(&manifest,&mapping); result=packed(manifest);
        } else if(op=="na_adapter_prepare") {
            na_adapter_manifest manifest{}; na_adapter_request request{}; na_validation_context ctx{}; na_command_packet packet{}; packet.struct_size=sizeof(packet);
            if(a.size()!=3 || !unpack(a[0],manifest) || !unpack(a[1],request) || !unpack(a[2],ctx)) return response(r.id,NA_INVALID_ARGUMENT);
            if(ctx.granted_permissions&~permissions_) return response(r.id,NA_PERMISSION_DENIED);
            status=na_adapter_prepare(&manifest,&request,&ctx,&packet); result=packed(packet);
        } else if(op=="na_adapter_complete") {
            na_adapter_manifest manifest{}; na_command_packet packet{}; na_command_reply reply{}; na_validation_context ctx{}; na_adapter_response outcome{}; outcome.struct_size=sizeof(outcome);
            if(a.size()!=4 || !unpack(a[0],manifest) || !unpack(a[1],packet) || !unpack(a[2],reply) || !unpack(a[3],ctx)) return response(r.id,NA_INVALID_ARGUMENT);
            if(ctx.granted_permissions&~permissions_) return response(r.id,NA_PERMISSION_DENIED);
            status=na_adapter_complete(&manifest,&packet,&reply,&ctx,&outcome);
            result="{\"hex\":\""+hex(outcome)+"\",\"state\":"+std::to_string(outcome.state)+",\"outcome_known\":"+(outcome.outcome_known?"true":"false")+"}";
        } else if(op.rfind("na_policy_",0)==0) {
            // Graph execution consumes trusted host snapshots and feedback.
            if(!(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            const auto count=op=="na_policy_resolve"?4u:((op=="na_policy_load"||op=="na_policy_tick")?3u:2u);
            na_handle agent=0;
            if(a.size()!=count||!number(a[0],value)||!number(a[1],agent)) return response(r.id,NA_INVALID_ARGUMENT);
            if(std::find(owned_.begin(),owned_.end(),value)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            if(op=="na_policy_load") { na_policy_graph g{}; if(!unpack(a[2],g)) return response(r.id,NA_INVALID_ARGUMENT); status=na_policy_load(value,agent,&g); }
            else if(op=="na_policy_tick") { na_policy_tick_input in{}; na_policy_state s{}; s.struct_size=sizeof(s); if(!unpack(a[2],in)) return response(r.id,NA_INVALID_ARGUMENT); status=na_policy_tick(value,agent,&in,&s); result=packed(s); }
            else if(op=="na_policy_get") { na_policy_state s{}; s.struct_size=sizeof(s); status=na_policy_get(value,agent,&s); result=packed(s); }
            else if(op=="na_policy_resolve") { std::uint64_t token=0,reply=0; if(!number(a[2],token)||!number(a[3],reply)||reply>UINT32_MAX) return response(r.id,NA_INVALID_ARGUMENT); status=na_policy_resolve(value,agent,token,static_cast<std::uint32_t>(reply)); }
            else if(op=="na_policy_interrupt") status=na_policy_interrupt(value,agent);
            else if(op=="na_policy_restart") status=na_policy_restart(value,agent);
            else if(op=="na_policy_clear") status=na_policy_clear(value,agent);
        } else if(op.rfind("na_perception_",0)==0) {
            // These raw host/consumer data operations belong to the trusted
            // environment bridge, just like na_agent_observe and host events.
            if(!(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            const auto count=(op=="na_perception_publish"||op=="na_perception_read")?4u:((op=="na_perception_open"||op=="na_perception_acquire"||op=="na_perception_complete")?3u:2u);
            na_handle target=0;
            if(a.size()!=count||!number(a[0],value)||!number(a[1],target)) return response(r.id,NA_INVALID_ARGUMENT);
            if(std::find(owned_.begin(),owned_.end(),value)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            if(op=="na_perception_open") { na_perception_config c{}; if(!unpack(a[2],c)) return response(r.id,NA_INVALID_ARGUMENT); status=na_perception_open(value,target,&c); }
            else if(op=="na_perception_close") status=na_perception_close(value,target);
            else if(op=="na_perception_publish") {
                na_perception_frame f{}; if(!unpack(a[2],f)||f.image_bytes>NA_PERCEPTION_IMAGE_MAX) return response(r.id,NA_INVALID_ARGUMENT);
                std::vector<std::uint8_t> pixels(f.image_bytes);
                if(f.image_bytes?!unhex(a[3],pixels.data(),pixels.size()):a[3]!="-") return response(r.id,NA_INVALID_ARGUMENT);
                na_handle frame=0; status=na_perception_publish(value,target,&f,pixels.data(),f.image_bytes,&frame); result=std::to_string(frame);
            } else if(op=="na_perception_acquire") {
                std::uint64_t frame=0; if(!number(a[2],frame)) return response(r.id,NA_INVALID_ARGUMENT);
                na_perception_view view{}; view.struct_size=sizeof(view); status=na_perception_acquire(value,target,frame,&view); result=packed(view);
                if(!status) perception_leases_.push_back({value,view.lease,permissions_});
            } else if(op=="na_perception_read") {
                std::uint64_t offset=0,size=0;
                if(!number(a[2],offset)||!number(a[3],size)||offset>UINT32_MAX||size>NA_PERCEPTION_IMAGE_MAX) return response(r.id,NA_INVALID_ARGUMENT);
                std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size)); std::uint32_t copied=0;
                status=na_perception_read(value,target,static_cast<std::uint32_t>(offset),bytes.data(),static_cast<std::uint32_t>(size),&copied);
                static constexpr char digits[]="0123456789abcdef"; std::string text(copied*2,'0');
                for(std::size_t i=0;i<copied;++i) { text[i*2]=digits[bytes[i]>>4]; text[i*2+1]=digits[bytes[i]&15]; }
                result="{\"hex\":\""+text+"\",\"copied\":"+std::to_string(copied)+"}";
            } else if(op=="na_perception_complete") {
                na_perception_output output{}; if(a[2]!="-"&&!unpack(a[2],output)) return response(r.id,NA_INVALID_ARGUMENT);
                na_perception_completion c{}; c.struct_size=sizeof(c); status=na_perception_complete(value,target,a[2]=="-"?nullptr:&output,&c); result=packed(c);
                if(c.frame) perception_leases_.erase(std::remove_if(perception_leases_.begin(),perception_leases_.end(),[&](const auto& l){ return l.runtime==value&&l.lease==target; }),perception_leases_.end());
            } else if(op=="na_perception_release") status=na_perception_release(value,target);
            else if(op=="na_perception_get_stats") { na_perception_stats s{}; s.struct_size=sizeof(s); status=na_perception_get_stats(value,target,&s); result=packed(s); }
        } else if(op=="na_memory_review_proposal"||op=="na_memory_revoke_proposal"||op=="na_memory_get_review") {
            if(!(permissions_&NA_ENV_ADMIN))return response(r.id,NA_PERMISSION_DENIED);
            std::uint64_t agent=0,key=0,id=0,expected=0;
            if(a.size()<3||!number(a[0],value)||!number(a[1],agent))return response(r.id,NA_INVALID_ARGUMENT);
            if(std::find(owned_.begin(),owned_.end(),value)==owned_.end())return response(r.id,NA_INVALID_HANDLE);
            na_memory_review out{};out.struct_size=sizeof(out);
            if(op=="na_memory_review_proposal"&&a.size()==5){na_memory_proposal q{};na_memory_rule rule{};if(!unpack(a[2],q)||!unpack(a[3],rule)||!number(a[4],key)||key>UINT32_MAX)return response(r.id,NA_INVALID_ARGUMENT);status=na_memory_review_proposal(value,agent,&q,&rule,static_cast<unsigned>(key),&out);}
            else if(op=="na_memory_revoke_proposal"&&a.size()==5){if(!number(a[2],key)||key>UINT32_MAX||!number(a[3],id)||!number(a[4],expected))return response(r.id,NA_INVALID_ARGUMENT);status=na_memory_revoke_proposal(value,agent,static_cast<unsigned>(key),id,expected,&out);}
            else if(op=="na_memory_get_review"&&a.size()==3){if(!number(a[2],key)||key>UINT32_MAX)return response(r.id,NA_INVALID_ARGUMENT);status=na_memory_get_review(value,agent,static_cast<unsigned>(key),&out);}
            result=packed(out);
        } else if(op=="na_trainer_train"||op=="na_weights_seal") {
            if(!(permissions_&NA_ENV_ADMIN))return response(r.id,NA_PERMISSION_DENIED);
            if(a.size()!=1)return response(r.id,NA_INVALID_ARGUMENT);
            na_weight_package p{};
            if(op=="na_trainer_train"){na_training_request q{};if(!unpack(a[0],q))return response(r.id,NA_INVALID_ARGUMENT);status=na_trainer_train(&q,&p);}
            else{if(!unpack(a[0],p))return response(r.id,NA_INVALID_ARGUMENT);status=na_weights_seal(&p);}
            result=packed(p);
        } else if(op.rfind("na_weights_",0)==0) {
            if(!(permissions_&NA_ENV_ADMIN))return response(r.id,NA_PERMISSION_DENIED);
            if(op=="na_weights_open"){na_weights_config q{};if(a.size()!=1||!unpack(a[0],q))return response(r.id,NA_INVALID_ARGUMENT);na_handle h=0;status=na_weights_open(&q,&h);result=std::to_string(h);if(!status)weights_.push_back(h);}
            else {
                if(a.empty()||!number(a[0],value))return response(r.id,NA_INVALID_ARGUMENT);
                if(std::find(weights_.begin(),weights_.end(),value)==weights_.end())return response(r.id,NA_INVALID_HANDLE);
                std::uint64_t target=0,generation=0;
                if(op=="na_weights_get_info"&&a.size()==1){na_weights_info info{};info.struct_size=sizeof(info);status=na_weights_get_info(value,&info);result=packed(info);}
                else if(op=="na_weights_close"&&a.size()==1){status=na_weights_close(value);if(!status)weights_.erase(std::remove(weights_.begin(),weights_.end(),value),weights_.end());}
                else if(op=="na_weights_acquire"&&a.size()==1){na_handle lease=0;status=na_weights_acquire(value,&lease);result=std::to_string(lease);if(!status)weight_leases_.push_back({value,lease});}
                else if(op=="na_weights_register"&&a.size()==2){na_weight_package p{};if(!unpack(a[1],p))return response(r.id,NA_INVALID_ARGUMENT);na_weight_report report{};report.struct_size=sizeof(report);status=na_weights_register(value,&p,&report);result=packed(report);}
                else if(op=="na_weights_activate"&&a.size()==3){if(!number(a[1],target)||!number(a[2],generation))return response(r.id,NA_INVALID_ARGUMENT);na_weights_info info{};info.struct_size=sizeof(info);status=na_weights_activate(value,target,generation,&info);result=packed(info);}
                else if(op=="na_weights_rollback"&&a.size()==2){if(!number(a[1],generation))return response(r.id,NA_INVALID_ARGUMENT);na_weights_info info{};info.struct_size=sizeof(info);status=na_weights_rollback(value,generation,&info);result=packed(info);}
                else if(op=="na_weights_get_package"&&a.size()==2){if(!number(a[1],target))return response(r.id,NA_INVALID_ARGUMENT);na_weight_package p{};p.struct_size=sizeof(p);status=na_weights_get_package(value,target,&p);result=packed(p);}
                else if(op=="na_weights_release"&&a.size()==2){if(!number(a[1],target))return response(r.id,NA_INVALID_ARGUMENT);status=na_weights_release(value,target);if(!status)weight_leases_.erase(std::remove(weight_leases_.begin(),weight_leases_.end(),std::make_pair(value,target)),weight_leases_.end());}
                else if(op=="na_weights_predict"&&a.size()==3){na_weight_input q{};if(!number(a[1],target)||!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);na_weight_output out{};out.struct_size=sizeof(out);status=na_weights_predict(value,target,&q,&out);result=packed(out);}
            }
        } else if(op.rfind("na_planner_",0)==0) {
            if(!(permissions_&NA_ENV_ADMIN))return response(r.id,NA_PERMISSION_DENIED);
            if(op=="na_planner_open") {
                na_planner_config c{};if(a.size()!=1||!unpack(a[0],c))return response(r.id,NA_INVALID_ARGUMENT);
                na_handle h=0;status=na_planner_open(&c,&h);result=std::to_string(h);if(!status)planners_.push_back(h);
            } else {
                if(a.empty()||!number(a[0],value))return response(r.id,NA_INVALID_ARGUMENT);
                if(std::find(planners_.begin(),planners_.end(),value)==planners_.end())return response(r.id,NA_INVALID_HANDLE);
                if(op=="na_planner_get_info"&&a.size()==1){na_model_info info{};info.struct_size=sizeof(info);status=na_planner_get_info(value,&info);result=packed(info);}
                else if(op=="na_planner_close"&&a.size()==1){status=na_planner_close(value);if(!status)planners_.erase(std::remove(planners_.begin(),planners_.end(),value),planners_.end());}
                else if(op=="na_planner_submit"&&a.size()==4){
                    std::uint64_t rt=0,agent=0;na_planner_request q{};if(!number(a[1],rt)||!number(a[2],agent)||!unpack(a[3],q))return response(r.id,NA_INVALID_ARGUMENT);
                    if(std::find(owned_.begin(),owned_.end(),rt)==owned_.end())return response(r.id,NA_INVALID_HANDLE);
                    na_handle t=0;status=na_planner_submit(value,rt,agent,&q,&t);result=std::to_string(t);if(!status)planner_tasks_.push_back({value,t});
                } else if(a.size()>=2){
                    std::uint64_t t=0;if(!number(a[1],t))return response(r.id,NA_INVALID_ARGUMENT);
                    if(op=="na_planner_get"&&a.size()==2){na_planner_proposal r{};r.struct_size=sizeof(r);status=na_planner_get(value,t,&r);result=packed(r);}
                    else if(op=="na_planner_review"&&a.size()==4){std::uint64_t rt=0,agent=0;if(!number(a[2],rt)||!number(a[3],agent))return response(r.id,NA_INVALID_ARGUMENT);if(std::find(owned_.begin(),owned_.end(),rt)==owned_.end())return response(r.id,NA_INVALID_HANDLE);na_planner_proposal r{};r.struct_size=sizeof(r);status=na_planner_review(value,t,rt,agent,&r);result=packed(r);}
                    else if(op=="na_planner_cancel"&&a.size()==2)status=na_planner_cancel(value,t);
                    else if(op=="na_planner_release"&&a.size()==2){status=na_planner_release(value,t);if(!status)planner_tasks_.erase(std::remove(planner_tasks_.begin(),planner_tasks_.end(),std::make_pair(value,t)),planner_tasks_.end());}
                }
            }
        } else if(op.rfind("na_model_",0)==0) {
            if(!(permissions_&NA_ENV_ADMIN))return response(r.id,NA_PERMISSION_DENIED);
            if(op=="na_model_open") {
                na_model_config c{};if(a.size()!=1||!unpack(a[0],c))return response(r.id,NA_INVALID_ARGUMENT);
                na_handle model=0;status=na_model_open(&c,&model);result=std::to_string(model);if(!status)models_.push_back(model);
            } else {
                if(a.empty()||!number(a[0],value))return response(r.id,NA_INVALID_ARGUMENT);
                if(std::find(models_.begin(),models_.end(),value)==models_.end())return response(r.id,NA_INVALID_HANDLE);
                if(op=="na_model_submit") {
                    na_model_request q{};if(a.size()!=3||!unpack(a[1],q)||q.image_bytes>NA_MODEL_IMAGE_BYTES)return response(r.id,NA_INVALID_ARGUMENT);
                    std::vector<std::uint8_t> image(q.image_bytes);
                    if(q.image_bytes?!unhex(a[2],image.data(),image.size()):a[2]!="-")return response(r.id,NA_INVALID_ARGUMENT);
                    na_handle task=0;status=na_model_submit(value,&q,image.data(),q.image_bytes,&task);result=std::to_string(task);if(!status)model_tasks_.push_back({value,task});
                } else if(op=="na_model_get_info"&&a.size()==1) {
                    na_model_info info{};info.struct_size=sizeof(info);status=na_model_get_info(value,&info);result=packed(info);
                } else if(op=="na_model_close"&&a.size()==1) {
                    status=na_model_close(value);if(!status)models_.erase(std::remove(models_.begin(),models_.end(),value),models_.end());
                } else if(a.size()==2) {
                    std::uint64_t task=0;if(!number(a[1],task))return response(r.id,NA_INVALID_ARGUMENT);
                    if(op=="na_model_get") {na_model_result out{};out.struct_size=sizeof(out);status=na_model_get(value,task,&out);result=packed(out);}
                    else if(op=="na_model_cancel")status=na_model_cancel(value,task);
                    else if(op=="na_model_release") {status=na_model_release(value,task);if(!status)model_tasks_.erase(std::remove(model_tasks_.begin(),model_tasks_.end(),std::make_pair(value,task)),model_tasks_.end());}
                }
            }
        } else if(op=="na_action_batch") {
            if(!(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            if(a.size()!=2||!number(a[0],value)) return response(r.id,NA_INVALID_ARGUMENT);
            if(std::find(owned_.begin(),owned_.end(),value)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            na_action_batch_request request{}; if(!unpack(a[1],request)) return response(r.id,NA_INVALID_ARGUMENT);
            na_action_batch_result out{}; out.struct_size=sizeof(out); status=na_action_batch(value,&request,&out); result=packed(out);
            na_handle last_lease=0;
            for(std::uint32_t i=0;i<out.completed;++i) {
                if(out.items[i].operation==NA_ACTION_PREPARE&&!out.items[i].status) { last_lease=out.items[i].output.dispatch.lease; leases_.push_back({value,last_lease,permissions_}); }
                if(out.items[i].operation==NA_ACTION_COMPLETE&&out.items[i].info.action) {
                    const auto consumed=request.steps[i].target?request.steps[i].target:last_lease;
                    leases_.erase(std::remove_if(leases_.begin(),leases_.end(),[&](const OwnedLease& l){ return l.runtime==value&&l.lease==consumed; }),leases_.end());
                }
            }
        } else if(op.rfind("na_action_",0)==0) {
            const bool engine=op=="na_action_prepare"||op=="na_action_complete"||op=="na_action_recover";
            if(engine&&!(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            const auto count=op=="na_action_prepare"?4u:((op=="na_action_submit"||op=="na_action_complete"||op=="na_action_recover")?3u:2u);
            na_handle target=0;
            if(a.size()!=count||!number(a[0],value)||!number(a[1],target)) return response(r.id,NA_INVALID_ARGUMENT);
            const auto runtime=value;
            if(std::find(owned_.begin(),owned_.end(),runtime)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            std::uint32_t required=0;
            if(op=="na_action_submit") { na_agent_info info{}; info.struct_size=sizeof(info); status=na_agent_get_info(runtime,target,&info); required=info.permissions; }
            else if(op=="na_action_complete") {
                const auto lease=std::find_if(leases_.begin(),leases_.end(),[&](const OwnedLease& l){ return l.runtime==runtime&&l.lease==target; });
                if(lease==leases_.end()) return response(r.id,NA_INVALID_HANDLE);
                required=lease->permissions; status=NA_OK;
            } else { na_action_info info{}; info.struct_size=sizeof(info); status=na_action_get(runtime,target,&info); required=info.permissions; }
            if(status) return response(r.id,status);
            if(required&~permissions_) return response(r.id,NA_PERMISSION_DENIED);
            if(op=="na_action_submit") { na_action request{}; if(!unpack(a[2],request)) return response(r.id,NA_INVALID_ARGUMENT); na_handle action=0; status=na_action_submit(runtime,target,&request,&action); result=std::to_string(action); }
            else if(op=="na_action_get") { na_action_info info{}; info.struct_size=sizeof(info); status=na_action_get(runtime,target,&info); result=packed(info); }
            else if(op=="na_action_prepare") {
                std::uint64_t operation=0,deadline=0; if(!number(a[2],operation)||operation>UINT32_MAX||!number(a[3],deadline)) return response(r.id,NA_INVALID_ARGUMENT);
                na_dispatch d{}; d.struct_size=sizeof(d); status=na_action_prepare(runtime,target,static_cast<std::uint32_t>(operation),deadline,&d); result=packed(d);
                if(!status) leases_.push_back({runtime,d.lease,required});
            } else if(op=="na_action_complete") {
                na_command_reply reply{}; if(a[2]!="-"&&!unpack(a[2],reply)) return response(r.id,NA_INVALID_ARGUMENT);
                na_action_info info{}; info.struct_size=sizeof(info); status=na_action_complete(runtime,target,a[2]=="-"?nullptr:&reply,&info); result=packed(info);
                if(info.action) leases_.erase(std::remove_if(leases_.begin(),leases_.end(),[&](const OwnedLease& l){ return l.runtime==runtime&&l.lease==target; }),leases_.end());
            } else if(op=="na_action_cancel") status=na_action_cancel(runtime,target);
            else if(op=="na_action_export") { na_action_snapshot s{}; s.struct_size=sizeof(s); status=na_action_export(runtime,target,&s); result=packed(s); }
            else if(op=="na_action_recover") { na_action_snapshot s{}; if(!unpack(a[2],s)) return response(r.id,NA_INVALID_ARGUMENT); status=na_action_recover(runtime,target,&s); }
            else if(op=="na_action_release") status=na_action_release(runtime,target);
            else status=NA_INVALID_ARGUMENT;
        } else if(op=="na_schedule_batch") {
            if(!(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            if(a.size()!=2||!number(a[0],value)) return response(r.id,NA_INVALID_ARGUMENT);
            if(std::find(owned_.begin(),owned_.end(),value)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            na_schedule_batch_request request{}; if(!unpack(a[1],request)) return response(r.id,NA_INVALID_ARGUMENT);
            na_schedule_batch_result out{}; out.struct_size=sizeof(out); status=na_schedule_batch(value,&request,&out); result=packed(out);
        } else if(op.rfind("na_scheduler_",0)==0||op.rfind("na_schedule_",0)==0) {
            const bool data=op=="na_schedule_submit"||op=="na_schedule_get"||op=="na_schedule_cancel"||op=="na_schedule_release";
            if(!data&&!(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            const auto count=(op=="na_scheduler_open"||op=="na_schedule_submit"||op=="na_schedule_complete")?3u:2u;
            na_handle target=0;
            if(a.size()!=count||!number(a[0],value)||!number(a[1],target)) return response(r.id,NA_INVALID_ARGUMENT);
            const auto runtime=value;
            if(std::find(owned_.begin(),owned_.end(),runtime)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            if(data) {
                std::uint32_t required=0;
                if(op=="na_schedule_submit") { na_agent_info info{}; info.struct_size=sizeof(info); status=na_agent_get_info(runtime,target,&info); required=info.permissions; }
                else { na_task_info info{}; info.struct_size=sizeof(info); status=na_schedule_get(runtime,target,&info); required=info.permissions; }
                if(status) return response(r.id,status);
                if(required&~permissions_) return response(r.id,NA_PERMISSION_DENIED);
            }
            if(op=="na_scheduler_open") { na_scheduler_config c{}; if(!unpack(a[2],c)) return response(r.id,NA_INVALID_ARGUMENT); status=na_scheduler_open(runtime,target,&c); }
            else if(op=="na_scheduler_close") status=na_scheduler_close(runtime,target);
            else if(op=="na_scheduler_stats") { na_scheduler_stats_data s{}; s.struct_size=sizeof(s); status=na_scheduler_stats(runtime,target,&s); result=packed(s); }
            else if(op=="na_schedule_submit") { na_schedule_request q{}; if(!unpack(a[2],q)) return response(r.id,NA_INVALID_ARGUMENT); na_handle task=0; status=na_schedule_submit(runtime,target,&q,&task); if(!status) { result=std::to_string(task); add("na_schedule_submit",runtime,target); } }
            else if(op=="na_schedule_claim") {
                if(target>UINT32_MAX||(target&~std::uint64_t(NA_SCHEDULE_WAIT|1u))) return response(r.id,NA_INVALID_ARGUMENT);
                na_task_work w{}; w.struct_size=sizeof(w); status=na_schedule_claim(runtime,static_cast<std::uint32_t>(target),&w); result=packed(w);
                if(!status) work_.push_back({runtime,w.lease,w.info.task});
            } else if(op=="na_schedule_check"||op=="na_schedule_complete") {
                auto work=std::find_if(work_.begin(),work_.end(),[&](const auto& w) { return w.runtime==runtime&&w.lease==target; });
                if(work==work_.end()) return response(r.id,NA_INVALID_HANDLE);
                if(op=="na_schedule_check") status=na_schedule_check(runtime,target);
                else {
                    na_task_result out{}; if(!unpack(a[2],out)) return response(r.id,NA_INVALID_ARGUMENT);
                    status=na_schedule_complete(runtime,target,&out); if(!status) { work_.erase(work); add("na_schedule_complete",runtime,0); }
                }
            } else if(op=="na_schedule_get") { na_task_info info{}; info.struct_size=sizeof(info); status=na_schedule_get(runtime,target,&info); result=packed(info); }
            else if(op=="na_schedule_cancel") status=na_schedule_cancel(runtime,target);
            else if(op=="na_schedule_release") status=na_schedule_release(runtime,target);
            else if(op=="na_schedule_take") { na_task_completion c{}; c.struct_size=sizeof(c); status=na_schedule_take(runtime,target,&c); result=packed(c); }
        } else if(op.rfind("na_debug_",0)==0||op.rfind("na_trace_",0)==0) {
            if(!(permissions_&NA_ENV_ADMIN))return response(r.id,NA_PERMISSION_DENIED);
            na_handle rt=0,target=0;std::uint64_t index=0;
            if(a.empty()||!number(a[0],rt))return response(r.id,NA_INVALID_ARGUMENT);
            if(std::find(owned_.begin(),owned_.end(),rt)==owned_.end())return response(r.id,NA_INVALID_HANDLE);
            if(op=="na_debug_open"&&a.size()==2){na_debug_config q{};if(!unpack(a[1],q))return response(r.id,NA_INVALID_ARGUMENT);status=na_debug_open(rt,&q);}
            else if(op=="na_debug_close"&&a.size()==1)status=na_debug_close(rt);
            else if(op=="na_trace_get_stats"&&a.size()==1){na_trace_stats o{};o.struct_size=sizeof(o);status=na_trace_get_stats(rt,&o);result=packed(o);}
            else if(op=="na_trace_read"&&a.size()==2){na_trace_query q{};if(!unpack(a[1],q))return response(r.id,NA_INVALID_ARGUMENT);na_trace_page o{};o.struct_size=sizeof(o);status=na_trace_read(rt,&q,&o);result=packed(o);}
            else if(op=="na_debug_agent"&&a.size()==2&&number(a[1],target)){na_debug_agent_state o{};o.struct_size=sizeof(o);status=na_debug_agent(rt,target,&o);result=packed(o);}
            else if(op=="na_debug_list"&&a.size()==3&&number(a[1],target)&&number(a[2],index)&&index<=UINT32_MAX){na_handle o=0;status=na_debug_list(rt,target,static_cast<uint32_t>(index),&o);result=std::to_string(o);}
            else if(op=="na_debug_goal"&&a.size()==3&&number(a[1],target)&&number(a[2],index))status=na_debug_goal(rt,target,index);
            else if(op=="na_trace_model_sample"&&a.size()==4&&number(a[1],target)&&number(a[2],index)){na_handle task=0;if(!number(a[3],task))return response(r.id,NA_INVALID_ARGUMENT);status=na_trace_model_sample(rt,target,index,task);}
            else return response(r.id,NA_INVALID_ARGUMENT);
        } else if(op.rfind("na_recovery_",0)==0) {
            if(!(permissions_&NA_ENV_ADMIN))return response(r.id,NA_PERMISSION_DENIED);
            na_handle rt=0,host=0;
            if(a.size()<2||!number(a[0],rt)||!number(a[1],host))return response(r.id,NA_INVALID_ARGUMENT);
            if(std::find(owned_.begin(),owned_.end(),rt)==owned_.end())return response(r.id,NA_INVALID_HANDLE);
            na_recovery_info out{};out.struct_size=sizeof(out);
            if(op=="na_recovery_open"&&a.size()==3){na_recovery_config q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);status=na_recovery_open(rt,host,&q);}
            else if(op=="na_recovery_commit"&&a.size()==4){na_handle w=0;std::uint64_t expected=0;if(!number(a[2],w)||!number(a[3],expected))return response(r.id,NA_INVALID_ARGUMENT);status=na_recovery_commit(rt,host,w,expected,&out);result=packed(out);}
            else if(op=="na_recovery_restore"&&a.size()==2){na_handle w=0;status=na_recovery_restore(rt,host,&w,&out);result="{\"weights\":"+std::to_string(w)+",\"hex\":\""+hex(out)+"\"}";}
            else if(op=="na_recovery_charge_budget"&&a.size()==3){na_recovery_charge q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);status=na_recovery_charge_budget(rt,host,&q,&out);result=packed(out);}
            else if(op=="na_recovery_prepare"&&a.size()==5){na_handle action=0;std::uint64_t operation=0,deadline=0;if(!number(a[2],action)||!number(a[3],operation)||operation>UINT32_MAX||!number(a[4],deadline))return response(r.id,NA_INVALID_ARGUMENT);na_dispatch d{};d.struct_size=sizeof(d);status=na_recovery_prepare(rt,host,action,static_cast<std::uint32_t>(operation),deadline,&d);result=packed(d);}
            else if(op=="na_recovery_complete"&&a.size()==4){na_handle lease=0;na_command_reply reply{};if(!number(a[2],lease)||(a[3]!="-"&&!unpack(a[3],reply)))return response(r.id,NA_INVALID_ARGUMENT);na_action_info info{};info.struct_size=sizeof(info);status=na_recovery_complete(rt,host,lease,a[3]=="-"?nullptr:&reply,&info);result=packed(info);}
            else if(op=="na_recovery_checkpoint"&&a.size()==2)status=na_recovery_checkpoint(rt,host);
            else if(op=="na_recovery_get_info"&&a.size()==2){status=na_recovery_get_info(rt,host,&out);result=packed(out);}
            else if((op=="na_recovery_get_agent"||op=="na_recovery_get_action")&&a.size()==3){std::uint64_t index=0;if(!number(a[2],index)||index>UINT32_MAX)return response(r.id,NA_INVALID_ARGUMENT);if(op=="na_recovery_get_agent"){na_recovery_agent agent{};agent.struct_size=sizeof(agent);status=na_recovery_get_agent(rt,host,static_cast<std::uint32_t>(index),&agent);result=packed(agent);}else{na_handle action=0;status=na_recovery_get_action(rt,host,static_cast<std::uint32_t>(index),&action);result=std::to_string(action);}}
            else if(op=="na_recovery_close"&&a.size()==2)status=na_recovery_close(rt,host);
            else return response(r.id,NA_INVALID_ARGUMENT);
        } else if(op.rfind("na_coop_",0)==0) {
            const bool management=op=="na_coop_open"||op=="na_coop_close";
            if(management&&!(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            const auto count=(op=="na_coop_close"||op=="na_coop_get_stats")?2u:3u;
            na_handle target=0;
            if(a.size()!=count||!number(a[0],value)||!number(a[1],target)) return response(r.id,NA_INVALID_ARGUMENT);
            const auto runtime=value;
            if(std::find(owned_.begin(),owned_.end(),runtime)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            if(!management) {
                na_agent_info i{};i.struct_size=sizeof(i);status=na_agent_get_info(runtime,target,&i);
                if(status)return response(r.id,status);
                if(i.permissions&~permissions_)return response(r.id,NA_PERMISSION_DENIED);
            }
            if(op=="na_coop_open"){na_coop_config q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);status=na_coop_open(runtime,target,&q);}
            else if(op=="na_coop_close")status=na_coop_close(runtime,target);
            else if(op=="na_coop_get_stats"){na_coop_stats out{};out.struct_size=sizeof(out);status=na_coop_get_stats(runtime,target,&out);result=packed(out);}
            else if(op=="na_coop_send"){na_coop_message_request q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);na_coop_message out{};out.struct_size=sizeof(out);status=na_coop_send(runtime,target,&q,&out);result=packed(out);}
            else if(op=="na_coop_receive"){na_coop_receive_query q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);na_coop_message out{};out.struct_size=sizeof(out);status=na_coop_receive(runtime,target,&q,&out);result=packed(out);}
            else if(op=="na_coop_claim"){na_coop_claim_request q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);na_coop_claim_view out{};out.struct_size=sizeof(out);status=na_coop_claim(runtime,target,&q,&out);result=packed(out);}
            else if(op=="na_coop_inspect"){na_coop_claim_query q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);na_coop_claim_view out{};out.struct_size=sizeof(out);status=na_coop_inspect(runtime,target,&q,&out);result=packed(out);}
            else if(op=="na_coop_update"){na_coop_change q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);na_coop_claim_view out{};out.struct_size=sizeof(out);status=na_coop_update(runtime,target,&q,&out);result=packed(out);}
            else if(op=="na_coop_resolve"){na_coop_resolution q{};if(!unpack(a[2],q))return response(r.id,NA_INVALID_ARGUMENT);na_coop_claim_view out{};out.struct_size=sizeof(out);status=na_coop_resolve(runtime,target,&q,&out);result=packed(out);}
        } else if(op.rfind("na_memory_",0)==0) {
            const bool data=op=="na_memory_put"||op=="na_memory_get";
            if(!data&&!(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            const auto count=(data||op=="na_memory_open"||op=="na_memory_bind")?3u:2u;
            na_handle target=0;
            if(a.size()!=count||!number(a[0],value)||!number(a[1],target)) return response(r.id,NA_INVALID_ARGUMENT);
            const auto runtime=value;
            if(std::find(owned_.begin(),owned_.end(),runtime)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            if(data) {
                na_agent_info info{}; info.struct_size=sizeof(info); status=na_agent_get_info(runtime,target,&info);
                if(status) return response(r.id,status);
                if(info.permissions&~permissions_) return response(r.id,NA_PERMISSION_DENIED);
            }
            if(op=="na_memory_open") { na_memory_config c{}; if(!unpack(a[2],c)) return response(r.id,NA_INVALID_ARGUMENT); status=na_memory_open(runtime,target,&c); }
            else if(op=="na_memory_close") status=na_memory_close(runtime,target);
            else if(op=="na_memory_bind") { na_memory_identity id{}; if(!unpack(a[2],id)) return response(r.id,NA_INVALID_ARGUMENT); status=na_memory_bind(runtime,target,&id); }
            else if(op=="na_memory_put") { na_memory_update u{}; if(!unpack(a[2],u)) return response(r.id,NA_INVALID_ARGUMENT); na_memory_receipt receipt{}; receipt.struct_size=sizeof(receipt); status=na_memory_put(runtime,target,&u,&receipt); result=packed(receipt); }
            else if(op=="na_memory_get") { na_memory_query q{}; if(!unpack(a[2],q)) return response(r.id,NA_INVALID_ARGUMENT); na_memory_value v{}; v.struct_size=sizeof(v); status=na_memory_get(runtime,target,&q,&v); result=packed(v); }
            else if(op=="na_memory_stats") { na_memory_stats_data s{}; s.struct_size=sizeof(s); status=na_memory_stats(runtime,target,&s); result=packed(s); }
            else if(op=="na_memory_flush") status=na_memory_flush(runtime,target);
            else if(op=="na_memory_checkpoint") status=na_memory_checkpoint(runtime,target);
        } else if(op=="na_host_attach" || op=="na_host_detach" || op=="na_host_get_info" || op=="na_host_event" || op=="na_session_create" || op=="na_session_destroy" || op=="na_agent_bind" || op=="na_agent_unbind" || op=="na_agent_get_info" || op=="na_agent_observe" || op=="na_dispatch_begin" || op=="na_dispatch_check" || op=="na_dispatch_end") {
            const bool dispatch=op=="na_dispatch_begin" || op=="na_dispatch_check" || op=="na_dispatch_end";
            if(!dispatch && !(permissions_&NA_ENV_ADMIN)) return response(r.id,NA_PERMISSION_DENIED);
            const auto count=(op=="na_host_event" || op=="na_session_create" || op=="na_agent_bind" || op=="na_agent_observe" || op=="na_dispatch_begin" || op=="na_dispatch_end")?3u:2u;
            if(a.size()!=count || !number(a[0],value)) return response(r.id,NA_INVALID_ARGUMENT);
            const na_handle runtime=value; na_handle target=0;
            if(std::find(owned_.begin(),owned_.end(),runtime)==owned_.end()) return response(r.id,NA_INVALID_HANDLE);
            if(op!="na_host_attach" && !number(a[1],target)) return response(r.id,NA_INVALID_ARGUMENT);
            if(op=="na_host_attach") {
                na_host_config config{}; if(!unpack(a[1],config)) return response(r.id,NA_INVALID_ARGUMENT);
                na_handle host=0; status=na_host_attach(runtime,&config,&host); if(!status) { result=std::to_string(host); add("na_host_attach",runtime,host); }
            } else if(op=="na_host_get_info") {
                na_host_info info{}; info.struct_size=sizeof(info); status=na_host_get_info(runtime,target,&info); result=packed(info);
            } else if(op=="na_host_detach") { status=na_host_detach(runtime,target); if(!status) add("na_host_detach",runtime,target);
            } else if(op=="na_host_event") {
                na_host_event_data event{}; if(!unpack(a[2],event)) return response(r.id,NA_INVALID_ARGUMENT);
                status=na_host_event(runtime,target,&event); if(!status) add("na_host_event",runtime,target);
            } else if(op=="na_session_create") {
                na_session_config config{}; if(!unpack(a[2],config)) return response(r.id,NA_INVALID_ARGUMENT);
                na_handle session=0; status=na_session_create(runtime,target,&config,&session); if(!status) { result=std::to_string(session); add("na_session_create",runtime,session); }
            } else if(op=="na_session_destroy") { status=na_session_destroy(runtime,target); if(!status) add("na_session_destroy",runtime,target);
            } else if(op=="na_agent_bind") {
                na_agent_binding binding{}; if(!unpack(a[2],binding)) return response(r.id,NA_INVALID_ARGUMENT);
                na_handle agent=0; status=na_agent_bind(runtime,target,&binding,&agent); if(!status) { result=std::to_string(agent); add("na_agent_bind",runtime,agent); }
            } else if(op=="na_agent_unbind") { status=na_agent_unbind(runtime,target); if(!status) add("na_agent_unbind",runtime,target);
            } else if(op=="na_agent_get_info") {
                na_agent_info info{}; info.struct_size=sizeof(info); status=na_agent_get_info(runtime,target,&info); result=packed(info);
            } else if(op=="na_agent_observe") {
                na_observation observation{}; if(!unpack(a[2],observation)) return response(r.id,NA_INVALID_ARGUMENT);
                status=na_agent_observe(runtime,target,&observation); if(!status) add("na_agent_observe",runtime,target);
            } else if(op=="na_dispatch_begin") {
                na_adapter_request request{}; if(!unpack(a[2],request)) return response(r.id,NA_INVALID_ARGUMENT);
                na_agent_info info{}; info.struct_size=sizeof(info); status=na_agent_get_info(runtime,target,&info);
                if(status) return response(r.id,status);
                if(info.permissions&~permissions_) return response(r.id,NA_PERMISSION_DENIED);
                na_dispatch data{}; data.struct_size=sizeof(data); status=na_dispatch_begin(runtime,target,&request,&data); result=packed(data);
                if(!status) { leases_.push_back({runtime,data.lease,info.permissions}); add("na_dispatch_begin",runtime,target); }
            } else {
                auto lease=std::find_if(leases_.begin(),leases_.end(),[&](const OwnedLease& entry) { return entry.runtime==runtime && entry.lease==target; });
                if(lease==leases_.end()) return response(r.id,NA_INVALID_HANDLE);
                if(lease->permissions&~permissions_) return response(r.id,NA_PERMISSION_DENIED);
                if(op=="na_dispatch_check") status=na_dispatch_check(runtime,target);
                else {
                    na_command_reply reply{}; if(a[2]!="-" && !unpack(a[2],reply)) return response(r.id,NA_INVALID_ARGUMENT);
                    na_adapter_response out{}; out.struct_size=sizeof(out); status=na_dispatch_end(runtime,target,a[2]=="-"?nullptr:&reply,&out); leases_.erase(lease);
                    result="{\"hex\":\""+hex(out)+"\",\"state\":"+std::to_string(out.state)+",\"outcome_known\":"+(out.outcome_known?"true":"false")+"}";
                    add("na_dispatch_end",runtime,target);
                }
            }
        } else {
            for(const auto& spec:specs) if(op==spec.name) status=NA_INVALID_ARGUMENT;
        }
        return response(r.id,status,result);
    }
    void notifications(std::ostream& output) {
        if(!subscribed_) return;
        if(gap(cursor_)) output<<"{\"event\":true,\"gap\":true,\"oldest\":"<<events_.front().sequence<<"}\n";
        for(const auto& event:events_) if(event.sequence>cursor_) output<<event_json(event)<<'\n';
        cursor_=sequence_;
    }
private:
    bool gap(std::uint64_t after) const { return !events_.empty() && after<events_.front().sequence-1; }
    void add(const char* operation, na_handle runtime, na_handle agent) {
        events_.push_back({++sequence_,operation,runtime,agent});
        if(events_.size()>max_events) events_.pop_front();
    }
    std::uint32_t permissions_;
    std::vector<na_handle> owned_;
    std::vector<na_handle> models_;
    std::vector<na_handle> planners_;
    std::vector<na_handle> weights_;
    std::vector<std::pair<na_handle,na_handle>> weight_leases_;
    std::vector<std::pair<na_handle,na_handle>> planner_tasks_;
    std::vector<std::pair<na_handle,na_handle>> model_tasks_;
    std::vector<OwnedLease> leases_;
    std::vector<OwnedWork> work_;
    std::vector<OwnedLease> perception_leases_;
    std::deque<Event> events_;
    std::uint64_t sequence_=0,cursor_=0;
    bool subscribed_=false;
};
bool read_frame(std::istream& input, std::string& line, bool& overflow) {
    line.clear(); overflow=false; char c=0; bool any=false;
    while(input.get(c)) { any=true; if(c=='\n') break; if(line.size()<max_image_frame) line+=c; else overflow=true; }
    return any;
}
}
int command_cli(int argc, char** argv) {
    if(argc==4 && std::string(argv[1])=="--adapter-preflight") {
        std::ifstream input(argv[2],std::ios::binary); char header[8]{}; na_adapter_manifest manifest{};
        input.read(header,8); std::uint32_t size=0; std::memcpy(&size,header+4,4);
        if(!input || std::memcmp(header,"NAM1",4)!=0 || size!=sizeof(manifest)) { std::cout<<response(1,NA_INVALID_ARGUMENT)<<'\n'; return 0; }
        input.read(reinterpret_cast<char*>(&manifest),sizeof(manifest));
        if(!input || input.peek()!=std::char_traits<char>::eof()) { std::cout<<response(1,NA_INVALID_ARGUMENT)<<'\n'; return 0; }
        Shell shell(NA_PLAYER); std::cout<<shell.execute("1 na_adapter_preflight "+hex(manifest)+" "+argv[3])<<'\n'; return 0;
    }
    if(argc==2 && std::string(argv[1])=="--list-operations") { Shell shell(NA_PLAYER); std::cout<<shell.execute("1 operations")<<'\n'; return 0; }
    if(argc>=3 && std::string(argv[1])=="--call") {
        Shell shell(NA_PLAYER); std::string input="1"; for(int i=2;i<argc;++i) input+=" "+std::string(argv[i]);
        std::cout<<shell.execute(input)<<'\n'; return 0;
    }
    if(argc!=2 && argc!=4) return 2;
    if(std::string(argv[1])!="--stdio") return 2;
    std::uint32_t permissions=NA_PLAYER;
    if(argc==4) {
        if(std::string(argv[2])!="--role") return 2;
        const std::string role=argv[3];
        if(role=="player") permissions=NA_PLAYER;
        else if(role=="team") permissions=NA_PLAYER|NA_TEAM;
        else if(role=="qa") permissions=NA_PLAYER|NA_QA;
        else if(role=="admin") permissions=15;
        else return 2;
    }
    Shell shell(permissions); std::string line; bool overflow=false;
    while(read_frame(std::cin,line,overflow)) {
        try { std::cout<<(overflow?response(0,NA_INVALID_ARGUMENT):shell.execute(line))<<'\n'; shell.notifications(std::cout); std::cout.flush(); }
        catch(...) { std::cout<<response(0,NA_INTERNAL_ERROR)<<'\n'; std::cout.flush(); }
    }
    return 0;
}
