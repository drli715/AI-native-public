#include "model_internal.hpp"
#include "model_json.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace native_agent::models;
namespace {
unsigned checks=0;
void require(bool ok,const char* text) {++checks;if(!ok)throw std::runtime_error(text);}
na_model_config config() {na_model_config c{};c.struct_size=sizeof(c);c.provider=1;c.queue_capacity=4;c.max_requests=32;c.timeout_ms=500;c.max_output_tokens=128;c.max_cost_micro_cny=1000000;return c;}
na_model_request request() {na_model_request q{};q.struct_size=sizeof(q);q.candidate_count=2;q.feature_count=1;q.observation_sequence=7;q.deadline_monotonic_ns=now()+1000000000;q.candidate_ids[0]=11;q.candidate_ids[1]=22;q.features[0][0]=1;q.features[1][0]=2;std::strcpy(q.instruction,"Select the candidate with largest first feature.");return q;}
std::string response(const std::string& inner="{\"candidate_id\":22}",const std::string& finish="stop") {return "{\"id\":\"test-response\",\"choices\":[{\"message\":{\"content\":"+json::quote(inner)+"},\"finish_reason\":\""+finish+"\"}],\"usage\":{\"prompt_tokens\":123,\"completion_tokens\":9,\"prompt_tokens_details\":{\"cached_tokens\":23}}}";}
class Fake final:public Transport {
    unsigned delay_;Reply reply_;
public:
    std::atomic<unsigned> calls{0};
    explicit Fake(unsigned delay=0,Reply reply={NA_OK,200,true,response()}):delay_(delay),reply_(std::move(reply)){}
    Reply send(unsigned,const std::string&,const std::string&,Signal& signal) override {++calls;auto end=now()+delay_*1000000ULL;while(now()<end){if(signal.cancel)return {NA_OPERATION_CANCELLED,0,true,{}};if(now()>=signal.deadline)return {NA_DEADLINE_EXCEEDED,0,true,{}};std::this_thread::sleep_for(std::chrono::milliseconds(1));}return reply_;}
};
class Gate final:public Transport {
public:
    std::atomic<bool> started{false},allow_stop{false};
    Reply send(unsigned,const std::string&,const std::string&,Signal&) override {
        started=true;while(!allow_stop)std::this_thread::sleep_for(std::chrono::milliseconds(1));return {NA_OK,200,true,response()};
    }
};
class Throws final:public Transport {
    Reply send(unsigned,const std::string&,const std::string&,Signal&) override {throw std::runtime_error("private backend exception must not escape ABI");}
};
na_model_result wait(Context& c,na_handle task) {na_model_result r{};for(unsigned n=0;n<2000;++n){require(c.get(task,r)==NA_OK,"poll");if(r.state>=3)return r;std::this_thread::sleep_for(std::chrono::milliseconds(1));}throw std::runtime_error("test deadline");}
void parser() {
    auto q=request();na_model_result r{};require(parse_reply(response(),q,r)==NA_OK&&r.candidate_id==22&&r.input_tokens==123&&r.cached_tokens==23,"valid response");
    for(const auto& inner:{"{}","[]","{\"candidate_id\":23}","{\"candidate_id\":22,\"command\":\"exec\"}","{\"candidate_id\":22,\"candidate_id\":11}","{\"candidate_id\":22.0}","{\"candidate_id\":2.2e1}","{\"candidate_id\":\"22\"}","{\"candidate_id\":true}","{\"candidate_id\":-1}","{\"candidate_id\":22} trailing"})require(parse_reply(response(inner),q,r)!=NA_OK,"bad selection rejected");
    for(const auto& body:{"", "{}", "{", "null", "{\"choices\":[]}"})require(parse_reply(body,q,r)==NA_CORRUPT_DATA,"bad API JSON");
    require(parse_reply(response("{\"candidate_id\":22}","length"),q,r)==NA_CORRUPT_DATA,"truncated output");
    require(parse_reply(std::string(16385,'a'),q,r)==NA_CORRUPT_DATA,"bounded response");
    auto b=response();auto pos=b.find("23}}");b.replace(pos,2,"124");require(parse_reply(b,q,r)==NA_CORRUPT_DATA,"bad cached count");
    for(unsigned i=0;i<2;++i){auto p=payload(i+1,128,q,{});require(p.find(model_name(i+1))!=p.npos&&p.find("observation_sequence")==p.npos&&p.find("deadline")==p.npos,"payload strips local correlation");json::Parser(p).parse();}
    q.candidate_ids[1]=11;require(validate(q,nullptr,0)==NA_CONFLICT,"duplicate candidate");q=request();q.features[0][0]=1e300;require(validate(q,nullptr,0)==NA_INVALID_ARGUMENT,"finite bounded values");
    for(const auto* text:{"api-key: hidden","Authorization: Bearer test","Read D:/secrets","https://arbitrary.invalid","../file"}){q=request();std::strcpy(q.instruction,text);require(validate(q,nullptr,0)==NA_PERMISSION_DENIED,"secret/path boundary");}
    q=request();q.deadline_monotonic_ns=1;require(validate(q,nullptr,0)==NA_DEADLINE_EXCEEDED,"already expired");
    q=request();q.image_bytes=1;unsigned char image=0;require(validate(q,&image,1)==NA_CORRUPT_DATA,"malformed image");
    auto c=config();c.provider=3;require(validate(c)==NA_INVALID_ARGUMENT,"fixed providers");c=config();c.timeout_ms=35001;require(validate(c)==NA_INVALID_ARGUMENT,"bounded timeout");c=config();std::strcpy(c.credential_file,"relative/.env");require(validate(c)==NA_INVALID_ARGUMENT,"absolute credential path");
}
void queues() {
    auto fake=std::make_unique<Fake>(100);auto* backend=fake.get();Context c(config(),"test-credential",std::move(fake));auto q=request();na_handle tasks[4]{};
    for(auto& t:tasks)require(c.submit(q,nullptr,0,t)==NA_OK,"admit four");
    na_handle extra=0;require(c.submit(q,nullptr,0,extra)==NA_BACKPRESSURE,"queue full");
    require(c.close()==NA_BUSY&&c.release(tasks[0])==NA_BUSY,"work pins release and close");
    require(c.cancel(tasks[0])==NA_OK&&c.cancel(tasks[1])==NA_OK,"running and queued cancel");
    require(wait(c,tasks[0]).state==NA_MODEL_CANCELLED&&wait(c,tasks[1]).state==NA_MODEL_CANCELLED,"cancel confirmation");
    for(auto t:tasks){auto r=wait(c,t);require(r.observation_sequence==7,"correlation retained");require(c.release(t)==NA_OK&&c.get(t,r)==NA_INVALID_HANDLE,"terminal single release");}
    na_model_info info{};c.info(info);require(info.live_tasks==0&&info.completed==4&&backend->calls<=3,"bounded single attempts");require(c.close()==NA_OK,"clean close");require(c.submit(q,nullptr,0,extra)==NA_INVALID_HANDLE,"closed cannot revive");
}
void faults() {
    for(const auto& fault:std::vector<Reply>{{NA_PERMISSION_DENIED,401,true,{}},{NA_UNKNOWN_CAPABILITY,404,true,{}},{NA_BACKPRESSURE,429,true,{}},{NA_IO_ERROR,503,true,{}},{NA_IO_ERROR,0,true,{}},{NA_OK,200,true,"not JSON"},{NA_OK,200,true,response("{\"candidate_id\":99}")}}) {
        auto fake=std::make_unique<Fake>(0,fault);auto* backend=fake.get();Context c(config(),"test-credential",std::move(fake));na_handle t=0;auto q=request();require(c.submit(q,nullptr,0,t)==NA_OK,"fault submitted");auto r=wait(c,t);require(r.state==NA_MODEL_FAILED&&r.result_status!=NA_OK&&r.candidate_id==0,"fault rejected without action");require(backend->calls==1,"no automatic retries");c.release(t);require(c.close()==NA_OK,"fault unload");
    }
    auto limited=config();limited.max_requests=1;Context c(limited,"test-credential",std::make_unique<Fake>());auto q=request();na_handle t=0;require(c.submit(q,nullptr,0,t)==NA_OK,"request budget one");wait(c,t);c.release(t);require(c.submit(q,nullptr,0,t)==NA_CAPACITY_EXCEEDED,"request budget persists after release");c.close();
    limited=config();limited.max_cost_micro_cny=1;Context budget(limited,"test-credential",std::make_unique<Fake>());require(budget.submit(q,nullptr,0,t)==NA_CAPACITY_EXCEEDED,"cost reservation before network");budget.close();
    auto timeout=config();timeout.timeout_ms=10;Context slow(timeout,"test-credential",std::make_unique<Fake>(500));require(slow.submit(q,nullptr,0,t)==NA_OK,"timeout admitted");auto r=wait(slow,t);require(r.result_status==NA_DEADLINE_EXCEEDED&&r.outcome_unknown==1&&r.total_ns<100000000,"deadline bounded");slow.release(t);na_model_info info{};slow.info(info);require(info.reserved_micro_cny>0,"unknown outcome reservation retained");slow.close();
    Context secret(config(),"test-credential",std::make_unique<Fake>());q=request();std::strcpy(q.instruction,"test-credential");require(secret.submit(q,nullptr,0,t)==NA_PERMISSION_DENIED,"actual secret never in input");secret.close();
}
void concurrency() {
    Context c(config(),"test-credential",std::make_unique<Fake>(2));auto q=request();na_handle t=0;c.submit(q,nullptr,0,t);std::atomic<unsigned> reads{0};
    std::vector<std::thread> threads;for(unsigned i=0;i<4;++i)threads.emplace_back([&]{for(unsigned j=0;j<1000;++j){na_model_result r{};if(c.get(t,r)==NA_OK)++reads;}});for(auto& th:threads)th.join();require(reads==4000,"concurrent polling");wait(c,t);c.release(t);require(c.close()==NA_OK,"concurrent drain");
    auto gate=std::make_unique<Gate>();auto* backend=gate.get();Context blocked(config(),"test-credential",std::move(gate));q=request();blocked.submit(q,nullptr,0,t);
    for(unsigned i=0;i<1000&&!backend->started;++i)std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(backend->started,"gate started");require(blocked.cancel(t)==NA_OK,"cancel requested");require(blocked.release(t)==NA_BUSY&&blocked.close()==NA_BUSY,"noncooperative backend must really stop before release");
    Context other(config(),"test-credential",std::make_unique<Fake>());na_handle other_task=0;other.submit(q,nullptr,0,other_task);require(wait(other,other_task).state==NA_MODEL_SUCCEEDED,"other model unaffected by blocked backend");other.release(other_task);other.close();backend->allow_stop=true;require(wait(blocked,t).state==NA_MODEL_CANCELLED,"late success cannot replace cancellation");blocked.release(t);blocked.close();
    Context exception(config(),"test-credential",std::make_unique<Throws>());q=request();exception.submit(q,nullptr,0,t);auto r=wait(exception,t);require(r.result_status==NA_INTERNAL_ERROR&&r.outcome_unknown,"backend exception bounded");exception.release(t);exception.close();
}
}
int main() {try{parser();queues();faults();concurrency();std::cout<<"{\"model_checks\":"<<checks<<",\"fault_transport\":\"deterministic native fixture; not real provider evidence\"}\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
