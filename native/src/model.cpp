#include "model_internal.hpp"
#include "model_json.hpp"
#include "handles.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
namespace native_agent::models {
std::uint64_t now() { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
const char* model_name(unsigned provider) { return provider==1?"mimo-v2.6-pro":"qwen3.8-flash"; }
namespace {
bool terminated(const char* p,std::size_t n) { return std::memchr(p,0,n)!=nullptr; }
bool key_valid(const std::string& v) { return v.size()>=8&&v.size()<=256&&std::all_of(v.begin(),v.end(),[](unsigned char c){return c>32&&c<127;}); }
std::string trim(std::string s) { auto b=s.find_first_not_of(" \t\r\n");auto e=s.find_last_not_of(" \t\r\n");return b==s.npos?"":s.substr(b,e-b+1); }
void wipe(std::string& s) { for(std::size_t i=0;i<s.size();++i) static_cast<volatile char*>(s.data())[i]=0; s.clear(); }
std::string base64(const std::vector<unsigned char>& b) {
    static const char* a="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";std::string s;
    for(std::size_t i=0;i<b.size();i+=3) { unsigned v=unsigned(b[i])<<16;if(i+1<b.size())v|=unsigned(b[i+1])<<8;if(i+2<b.size())v|=b[i+2];s+=a[v>>18];s+=a[(v>>12)&63];s+=i+1<b.size()?a[(v>>6)&63]:'=';s+=i+2<b.size()?a[v&63]:'='; }return s;
}
std::uint64_t reserve_cost(unsigned provider,std::size_t bytes,bool image,unsigned output) {
    const auto input=bytes+2048+(image?8192:0); // intentionally conservative token accounting, not a provider bill
    return provider==1?input*3+output*6:(input*8+output*27+9)/10;
}
std::uint64_t actual_cost(unsigned provider,const na_model_result& r) {
    return provider==1?((r.input_tokens-r.cached_tokens)*3000ULL+r.cached_tokens*25ULL+r.output_tokens*6000ULL+999)/1000:
        ((r.input_tokens-r.cached_tokens)*8ULL+r.cached_tokens+r.output_tokens*27ULL+9)/10;
}
}
na_status validate(const na_model_config& c) {
    if(c.struct_size<sizeof(c)||c.provider<1||c.provider>2||!c.queue_capacity||c.queue_capacity>NA_MODEL_SLOTS||!c.max_requests||c.max_requests>32||c.timeout_ms<10||c.timeout_ms>35000||c.max_output_tokens<16||c.max_output_tokens>256||c.reserved0||c.reserved1||!c.max_cost_micro_cny||c.max_cost_micro_cny>1000000||!terminated(c.credential_file,sizeof(c.credential_file))) return NA_INVALID_ARGUMENT;
    if(c.credential_file[0]) { auto p=std::filesystem::u8path(c.credential_file);if(!p.is_absolute()||p.filename()!=L".env")return NA_INVALID_ARGUMENT; }
    return NA_OK;
}
std::string credential(const na_model_config& c) {
    const std::array<const char*,2> names=c.provider==1?std::array<const char*,2>{"AINATIVE_MODEL_KEY","MIMO_API_KEY"}:std::array<const char*,2>{"QWEN_API_KEY","DASHSCOPE_API_KEY"};
    for(auto name:names) if(const auto* v=std::getenv(name)) { std::string key=v;if(key_valid(key))return key;return {}; }
    if(!c.credential_file[0])return {};
    std::ifstream file(std::filesystem::u8path(c.credential_file),std::ios::binary);std::array<std::string,2> values;std::string line;
    unsigned lines=0;
    std::array<char,1026> buffer{};
    while(file.getline(buffer.data(),static_cast<std::streamsize>(buffer.size()))&&++lines<=128) {
        line=buffer.data();std::fill(buffer.begin(),buffer.end(),0);
        if(lines==1&&line.compare(0,3,"\xef\xbb\xbf")==0)line.erase(0,3);
        auto split=line.find('=');if(split==line.npos)continue;auto name=trim(line.substr(0,split));
        for(unsigned i=0;i<2;++i)if(name==names[i]) { auto v=trim(line.substr(split+1));if(v.size()>=2&&((v.front()=='"'&&v.back()=='"')||(v.front()=='\''&&v.back()=='\'')))v=v.substr(1,v.size()-2);if(!key_valid(v))return {};values[i]=std::move(v); }
        wipe(line);
    }
    if(file.fail()&&!file.eof())return {};
    auto result=values[0].empty()?values[1]:values[0];for(auto& v:values)wipe(v);wipe(line);return result;
}
na_status validate(const na_model_request& r,const unsigned char* image,unsigned size) {
    if(r.struct_size<sizeof(r)||!r.candidate_count||r.candidate_count>8||r.feature_count>8||r.image_bytes!=size||size>NA_MODEL_IMAGE_BYTES||(size&&!image)||!r.observation_sequence||!r.deadline_monotonic_ns||!terminated(r.instruction,sizeof(r.instruction))||!r.instruction[0])return NA_INVALID_ARGUMENT;
    std::string text=r.instruction;
    if(!std::all_of(text.begin(),text.end(),[](unsigned char c){return c>=32&&c<127;}))return NA_INVALID_ARGUMENT;
    std::transform(text.begin(),text.end(),text.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    for(const char* forbidden:{"api-key","api_key","authorization","bearer ","http:","https:","file:",":\\",":/","../","..\\","/users/","/home/"})if(text.find(forbidden)!=text.npos)return NA_PERMISSION_DENIED;
    for(unsigned i=0;i<r.candidate_count;++i) { if(r.candidate_ids[i]<0||r.candidate_ids[i]>2147483647)return NA_INVALID_ARGUMENT;for(unsigned j=0;j<i;++j)if(r.candidate_ids[i]==r.candidate_ids[j])return NA_CONFLICT;for(unsigned j=0;j<r.feature_count;++j)if(!std::isfinite(r.features[i][j])||std::abs(r.features[i][j])>1e9)return NA_INVALID_ARGUMENT; }
    for(unsigned j=0;j<r.feature_count;++j)if(!std::isfinite(r.observation[j])||std::abs(r.observation[j])>1e9)return NA_INVALID_ARGUMENT;
    if(size) {
        const unsigned char signature[]={137,80,78,71,13,10,26,10};if(size<33||std::memcmp(image,signature,8)||std::memcmp(image+12,"IHDR",4))return NA_CORRUPT_DATA;
        auto be=[&](unsigned offset){return (unsigned(image[offset])<<24)|(unsigned(image[offset+1])<<16)|(unsigned(image[offset+2])<<8)|image[offset+3];};
        if(!be(16)||be(16)>256||!be(20)||be(20)>256)return NA_INVALID_ARGUMENT;
    }
    return r.deadline_monotonic_ns<=now()?static_cast<na_status>(NA_DEADLINE_EXCEEDED):static_cast<na_status>(NA_OK);
}
std::string payload(unsigned provider,unsigned output,const na_model_request& r,const std::vector<unsigned char>& image) {
    std::ostringstream data;data.imbue(std::locale::classic());data<<std::setprecision(17)<<"{\"instruction\":"<<json::quote(r.instruction)<<",\"observation\":[";
    for(unsigned i=0;i<r.feature_count;++i){if(i)data<<',';data<<r.observation[i];}data<<"],\"candidates\":[";
    for(unsigned i=0;i<r.candidate_count;++i){if(i)data<<',';data<<"{\"id\":"<<r.candidate_ids[i]<<",\"features\":[";for(unsigned j=0;j<r.feature_count;++j){if(j)data<<',';data<<r.features[i][j];}data<<"]}";}data<<"]}";
    std::string content=json::quote(data.str());if(!image.empty())content="[{\"type\":\"text\",\"text\":"+content+"},{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,"+base64(image)+"\"}}]";
    return std::string("{\"model\":\"")+model_name(provider)+"\",\"messages\":[{\"role\":\"system\",\"content\":\"Select exactly one supplied candidate using the public adapter instruction and observation. Return only JSON with one integer field candidate_id. No tools, code, file access, memory edits or other fields.\"},{\"role\":\"user\",\"content\":"+content+"}],\"temperature\":0,\"response_format\":{\"type\":\"json_object\"},"+(provider==1?"\"max_completion_tokens\":" : "\"max_tokens\":")+std::to_string(output)+(provider==1?",\"thinking\":{\"type\":\"disabled\"}}":",\"enable_thinking\":false}");
}
na_status parse_reply(const std::string& body,const na_model_request& request,na_model_result& out) {
    try {
        const auto root=json::Parser(body).parse();const auto& choices=root.at("choices");
        if(choices.kind!=json::Value::array||choices.items.size()!=1)return NA_CORRUPT_DATA;
        const auto& choice=choices.items[0];if(choice.at("finish_reason").text!="stop")return NA_CORRUPT_DATA;
        const auto& content=choice.at("message").at("content");if(content.kind!=json::Value::string)return NA_CORRUPT_DATA;
        const auto inner=json::Parser(content.text).parse();if(inner.kind!=json::Value::object||inner.fields.size()!=1)return NA_CORRUPT_DATA;
        const auto& id=inner.at("candidate_id");if(id.kind!=json::Value::number||id.text.find_first_of(".eE-")!=std::string::npos||id.numeric>2147483647)return NA_CORRUPT_DATA;
        const auto candidate=static_cast<std::int64_t>(id.numeric);
        if(std::find(request.candidate_ids,request.candidate_ids+request.candidate_count,candidate)==request.candidate_ids+request.candidate_count)return NA_PERMISSION_DENIED;
        const auto& usage=root.at("usage");const auto input=usage.at("prompt_tokens").integer(),output=usage.at("completion_tokens").integer();unsigned cached=0;
        auto details=usage.fields.find("prompt_tokens_details");if(details!=usage.fields.end()&&details->second.kind==json::Value::object) { auto hit=details->second.fields.find("cached_tokens");if(hit!=details->second.fields.end())cached=hit->second.integer(); }
        if(cached>input)return NA_CORRUPT_DATA;
        auto response=root.fields.find("id");if(response!=root.fields.end()&&response->second.kind==json::Value::string) { const auto& value=response->second.text;if(value.size()<sizeof(out.response_id)&&std::all_of(value.begin(),value.end(),[](unsigned char c){return std::isalnum(c)||c=='-'||c=='_'||c=='.';}))std::memcpy(out.response_id,value.c_str(),value.size()+1); }
        out.candidate_id=candidate;out.input_tokens=input;out.output_tokens=output;out.cached_tokens=cached;return NA_OK;
    } catch(...) { return NA_CORRUPT_DATA; }
}
Context::Context(na_model_config c,std::string key,std::unique_ptr<Transport> transport):config_(c),key_(std::move(key)),transport_(std::move(transport)),worker_([this]{work();}) {}
Context::~Context() { {std::lock_guard<std::mutex> lock(mutex_);closing_=true;for(auto& t:tasks_)if(t.signal)t.signal->cancel=true;}cv_.notify_all();if(worker_.joinable())worker_.join();wipe(key_); }
na_status Context::submit(const na_model_request& r,const unsigned char* image,unsigned size,na_handle& id) {
    auto rc=validate(r,image,size);if(rc)return rc;
    std::vector<unsigned char> pixels;if(size)pixels.assign(image,image+size);auto body=payload(config_.provider,config_.max_output_tokens,r,pixels);
    return submit_custom(r,std::move(body),{},id);
}
na_status Context::submit_custom(const na_model_request& r,std::string body,Parser parser,na_handle& id) {
    if(body.size()>16384)return NA_CAPACITY_EXCEEDED;
    if(body.find(key_)!=body.npos)return NA_PERMISSION_DENIED;
    const auto reserve=reserve_cost(config_.provider,body.size(),r.image_bytes!=0,config_.max_output_tokens);
    std::lock_guard<std::mutex> lock(mutex_);if(closing_)return NA_INVALID_HANDLE;
    if(admitted_>=config_.max_requests||cost_+reserved_+reserve>config_.max_cost_micro_cny)return NA_CAPACITY_EXCEEDED;
    for(unsigned i=0;i<config_.queue_capacity;++i)if(!tasks_[i].id) {
        auto& t=tasks_[i];t.request=r;t.body=std::move(body);t.parser=std::move(parser);t.admitted=now();t.signal=std::make_shared<Signal>();t.signal->deadline=std::min(r.deadline_monotonic_ns,t.admitted+config_.timeout_ms*1000000ULL);t.id=detail::new_handle(detail::HandleKind::model_task);t.result={};t.result.struct_size=sizeof(t.result);t.result.state=NA_MODEL_QUEUED;t.result.observation_sequence=r.observation_sequence;t.result.reserved_micro_cny=reserve;reserved_+=reserve;++admitted_;id=t.id;cv_.notify_one();return NA_OK;
    }
    return NA_BACKPRESSURE;
}
na_status Context::get(na_handle id,na_model_result& result) { std::lock_guard<std::mutex> lock(mutex_);if(closing_)return NA_INVALID_HANDLE;for(auto& t:tasks_)if(t.id==id&&id){result=t.result;return NA_OK;}return NA_INVALID_HANDLE; }
na_status Context::cancel(na_handle id) { std::lock_guard<std::mutex> lock(mutex_);if(closing_)return NA_INVALID_HANDLE;for(auto& t:tasks_)if(t.id==id&&id){if(t.result.state>=NA_MODEL_SUCCEEDED)return NA_CONFLICT;t.signal->cancel=true;cv_.notify_one();return NA_OK;}return NA_INVALID_HANDLE; }
na_status Context::release(na_handle id) { std::lock_guard<std::mutex> lock(mutex_);if(closing_)return NA_INVALID_HANDLE;for(auto& t:tasks_)if(t.id==id&&id){if(t.result.state<NA_MODEL_SUCCEEDED)return NA_BUSY;t=Task{};return NA_OK;}return NA_INVALID_HANDLE; }
na_status Context::info(na_model_info& out) { std::lock_guard<std::mutex> lock(mutex_);if(closing_)return NA_INVALID_HANDLE;out={};out.struct_size=sizeof(out);out.provider=config_.provider;out.admitted=admitted_;out.transmitted=transmitted_;out.completed=completed_;out.max_requests=config_.max_requests;out.reserved_micro_cny=reserved_;out.cost_micro_cny=cost_;out.max_cost_micro_cny=config_.max_cost_micro_cny;std::strcpy(out.model,model_name(config_.provider));for(auto& t:tasks_)if(t.id){++out.live_tasks;if(t.result.state==NA_MODEL_RUNNING)++out.running;}return NA_OK; }
na_status Context::close() { std::lock_guard<std::mutex> lock(mutex_);for(auto& t:tasks_)if(t.id)return NA_BUSY;closing_=true;cv_.notify_one();return NA_OK; }
void Context::work() {
    for(;;) {
        Task* task=nullptr;
        { std::unique_lock<std::mutex> lock(mutex_);cv_.wait(lock,[&]{return closing_||std::any_of(tasks_.begin(),tasks_.end(),[](auto& t){return t.id&&t.result.state==NA_MODEL_QUEUED;});});if(closing_)return;
          for(auto& t:tasks_)if(t.id&&t.result.state==NA_MODEL_QUEUED&&(!task||t.admitted<task->admitted))task=&t;
          task->result.state=NA_MODEL_RUNNING;
        }
        auto result=task->result;const auto start=now();result.queue_ns=start-task->admitted;Reply reply;
        try { if(task->signal->cancel)reply.status=NA_OPERATION_CANCELLED;else if(start>=task->signal->deadline)reply.status=NA_DEADLINE_EXCEEDED;else reply=transport_->send(config_.provider,key_,task->body,*task->signal); }
        catch(...) {reply.status=NA_INTERNAL_ERROR;reply.sent=true;}
        result.http_status=reply.http;result.result_status=reply.status;result.request_ns=now()-start;result.total_ns=now()-task->admitted;
        if(reply.body.find(key_)!=reply.body.npos)result.result_status=NA_CORRUPT_DATA;
        if(!result.result_status)result.result_status=task->parser?task->parser(reply.body,result):parse_reply(reply.body,task->request,result);
        // Cancellation/deadline wins even if a successful response arrived concurrently.
        if(task->signal->cancel)result.result_status=NA_OPERATION_CANCELLED;else if(now()>=task->signal->deadline)result.result_status=NA_DEADLINE_EXCEEDED;
        result.outcome_unknown=reply.sent&&(reply.http==0||(reply.http==200&&result.result_status!=NA_OK));
        if(!result.result_status) {result.cost_micro_cny=actual_cost(config_.provider,result);result.state=NA_MODEL_SUCCEEDED;}
        else {result.candidate_id=0;result.state=result.result_status==NA_OPERATION_CANCELLED?NA_MODEL_CANCELLED:NA_MODEL_FAILED;}
        {std::lock_guard<std::mutex> lock(mutex_);if(reply.sent)++transmitted_;++completed_;if(result.outcome_unknown) { /* retain reservation; never automatically retry */ } else {reserved_-=result.reserved_micro_cny;cost_+=result.cost_micro_cny;}task->body.clear();task->result=result;}
    }
}
}
namespace {
std::mutex models_mutex;struct ModelEntry {na_handle id=0;std::shared_ptr<native_agent::models::Context> context;};std::array<ModelEntry,NA_MODEL_CONTEXTS> models_registry;
std::shared_ptr<native_agent::models::Context> find_model(na_handle id) {std::lock_guard<std::mutex> lock(models_mutex);for(auto& e:models_registry)if(e.id==id&&id)return e.context;return {};}
template<class F> na_status safe_model(F fn) noexcept {try{return fn();}catch(const std::bad_alloc&){return NA_CAPACITY_EXCEEDED;}catch(...){return NA_INTERNAL_ERROR;}}
}
extern "C" {
na_status NA_CALL na_model_open(const na_model_config* config,na_handle* out) noexcept {
    if(!out)return NA_INVALID_ARGUMENT;
    *out=0;if(!config)return NA_INVALID_ARGUMENT;
    return safe_model([&]()->na_status {auto rc=native_agent::models::validate(*config);if(rc)return rc;auto key=native_agent::models::credential(*config);if(key.empty())return NA_NOT_FOUND;
        std::lock_guard<std::mutex> lock(models_mutex);for(auto& e:models_registry)if(!e.id){auto context=std::make_shared<native_agent::models::Context>(*config,std::move(key),native_agent::models::https_transport());e.id=native_agent::detail::new_handle(native_agent::detail::HandleKind::model);e.context=std::move(context);*out=e.id;return NA_OK;}return NA_CAPACITY_EXCEEDED;});
}
na_status NA_CALL na_model_submit(na_handle model,const na_model_request* request,const uint8_t* image,uint32_t size,na_handle* out) noexcept {if(!out)return NA_INVALID_ARGUMENT;*out=0;if(!request)return NA_INVALID_ARGUMENT;return safe_model([&]()->na_status{auto c=find_model(model);return c?c->submit(*request,image,size,*out):static_cast<na_status>(NA_INVALID_HANDLE);});}
na_status NA_CALL na_model_get(na_handle model,na_handle task,na_model_result* out) noexcept {if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;*out={};out->struct_size=sizeof(*out);return safe_model([&]()->na_status{auto c=find_model(model);return c?c->get(task,*out):static_cast<na_status>(NA_INVALID_HANDLE);});}
na_status NA_CALL na_model_cancel(na_handle model,na_handle task) noexcept {return safe_model([&]()->na_status{auto c=find_model(model);return c?c->cancel(task):static_cast<na_status>(NA_INVALID_HANDLE);});}
na_status NA_CALL na_model_release(na_handle model,na_handle task) noexcept {return safe_model([&]()->na_status{auto c=find_model(model);return c?c->release(task):static_cast<na_status>(NA_INVALID_HANDLE);});}
na_status NA_CALL na_model_get_info(na_handle model,na_model_info* out) noexcept {if(!out||out->struct_size<sizeof(*out))return NA_INVALID_ARGUMENT;*out={};out->struct_size=sizeof(*out);return safe_model([&]()->na_status{auto c=find_model(model);return c?c->info(*out):static_cast<na_status>(NA_INVALID_HANDLE);});}
na_status NA_CALL na_model_close(na_handle model) noexcept {return safe_model([&]()->na_status{std::shared_ptr<native_agent::models::Context> retired;{std::lock_guard<std::mutex> lock(models_mutex);for(auto& e:models_registry)if(e.id==model&&model){auto rc=e.context->close();if(rc)return rc;retired=std::move(e.context);e.id=0;break;}}if(!retired)return NA_INVALID_HANDLE;retired.reset();return NA_OK;});}
}
