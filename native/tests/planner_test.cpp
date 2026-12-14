#include "planner_internal.hpp"
#include "model_json.hpp"
#include "planner.hpp"
#include "policy.hpp"
#include "lifecycle_fixture.hpp"
#include <atomic>
#include <iostream>
#include <thread>
namespace models=native_agent::models;
namespace planning=native_agent::planning;
using namespace native_agent_c;
namespace {
unsigned checks=0;
void require(bool b,const char* label){++checks;if(!b)throw std::runtime_error(label);}
na_planner_config config(){na_planner_config c{};c.struct_size=sizeof(c);c.allow_remote=1;c.backend.struct_size=sizeof(c.backend);c.backend.provider=1;c.backend.queue_capacity=4;c.backend.max_requests=32;c.backend.timeout_ms=1000;c.backend.max_output_tokens=256;c.backend.max_cost_micro_cny=1000000;return c;}
std::string envelope(const std::string& content){return "{\"id\":\"test-response\",\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":"+models::json::quote(content)+"}}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":20}}";}
const std::string good="{\"goal_id\":1,\"steps\":[11,12],\"memory\":[{\"key_id\":3,\"value\":0.5}]}";
class Fake:public models::Transport {
public:
    unsigned delay;na_status status;unsigned http;std::string body;
    Fake(unsigned d=0,na_status s=NA_OK,unsigned h=200,std::string b=envelope(good)):delay(d),status(s),http(h),body(std::move(b)){}
    models::Reply send(unsigned,const std::string&,const std::string&,models::Signal& s)override{
        for(unsigned i=0;i<delay&&!s.cancel&&models::now()<s.deadline;++i)std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return {status,http,true,body};
    }
};
struct Fixture {
    Runtime runtime{8};Lifecycle life{runtime};Policy policy{runtime};na_handle host,session,agent,other;na_observation obs{};
    Fixture(){auto c=lifecycle_config();c.manifest.max_observation_age_ns=60000000000ULL;host=life.attach(c);session=life.session(host,{sizeof(na_session_config),2,1,0,1});agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});other=life.bind(session,{sizeof(na_agent_binding),1,102,2});obs=lifecycle_observation(runtime.handle(),agent,1);life.observe(agent,obs);load();}
    void load(){na_policy_graph g{};g.struct_size=sizeof(g);g.version=1;g.node_count=1;g.nodes[0].kind=NA_POLICY_CONDITION;g.nodes[0].expected_kind=NA_INT;std::strcpy(g.nodes[0].key,"missing");policy.load(agent,g);}
    na_planner_request request(){na_planner_request q{};q.struct_size=sizeof(q);q.goal_count=1;q.goals[0]={1,0,42};q.option_count=2;q.options[0].id=11;q.options[1].id=12;q.memory_count=1;q.memories[0]={3,0,7,0,1};q.feature_count=1;q.observation[0]=41;q.plan_revision=policy.get(agent).revision;q.observation_sequence=obs.sequence;q.deadline_monotonic_ns=models::now()+30000000000ULL;return q;}
};
na_planner_proposal wait(na_handle h,na_handle task){Planner p;for(unsigned i=0;i<3000;++i){auto r=p.get(h,task);if(r.transport.state>=3)return r;std::this_thread::sleep_for(std::chrono::milliseconds(1));}throw std::runtime_error("planner did not terminate");}
void parser(){
    Fixture f;auto q=f.request();na_planner_proposal p{};na_model_result r{};
    require(planning::validate(q)==NA_OK,"valid request");require(planning::parse(envelope(good),q,p,r)==NA_OK&&p.step_count==2&&p.memories[0].expected_version==7,"structured proposal and host memory version");
    for(const auto& s:std::vector<std::string>{"{}","null","{\"goal_id\":1,\"steps\":[],\"memory\":[]}","{\"goal_id\":99,\"steps\":[11],\"memory\":[]}","{\"goal_id\":1,\"steps\":[99],\"memory\":[{\"key_id\":3,\"value\":0.5}]}","{\"goal_id\":1,\"steps\":[11],\"memory\":[{\"key_id\":3,\"value\":2}]}","{\"goal_id\":1,\"steps\":[11],\"memory\":[{\"key_id\":99,\"value\":0.5}]}","{\"goal_id\":1,\"steps\":[11,11,11,11,11],\"memory\":[]}","{\"goal_id\":1,\"goal_id\":1,\"steps\":[11],\"memory\":[]}","{\"goal_id\":1,\"steps\":[11],\"memory\":[],\"permissions\":15}"})require(planning::parse(envelope(s),q,p,r)!=NA_OK,"bad output refused");
    require(planning::parse("{",q,p,r)==NA_CORRUPT_DATA,"truncation");
    auto broken=envelope(good);broken.replace(broken.find("\"prompt_tokens\":10"),18,"\"prompt_tokens\":-1");require(planning::parse(broken,q,p,r)==NA_CORRUPT_DATA,"invalid usage rejected");
    broken=envelope(good);broken.replace(broken.find("\"finish_reason\":\"stop\""),22,"\"finish_reason\":\"length\"");require(planning::parse(broken,q,p,r)==NA_CORRUPT_DATA,"truncated completion refused");
    auto multi=q;multi.memory_count=2;multi.memories[1]={4,0,8,0,1};require(planning::parse(envelope("{\"goal_id\":1,\"steps\":[11],\"memory\":[{\"key_id\":3,\"value\":0.5},{\"key_id\":3,\"value\":0.6}]}"),multi,p,r)==NA_CONFLICT,"duplicate memory updates refused");
    auto payload=planning::payload(1,256,q);require(payload.find("expected_version")==payload.npos&&payload.find("plan_revision")==payload.npos&&payload.find("world_generation")==payload.npos,"identity and versions excluded from model input");
    auto bad=q;bad.option_count=9;require(planning::validate(bad)==NA_INVALID_ARGUMENT,"bounded options");bad=q;bad.options[1].id=11;require(planning::validate(bad)==NA_CONFLICT,"duplicate ids");bad=q;bad.observation[0]=std::numeric_limits<double>::infinity();require(planning::validate(bad)==NA_INVALID_ARGUMENT,"nonfinite numeric data");bad=q;bad.deadline_monotonic_ns=1;require(planning::validate(bad)==NA_DEADLINE_EXCEEDED,"expired input");
}
void integration(){
    Fixture f;Planner api;auto c=config();auto h=planning::open_test(c,std::make_unique<Fake>(50));auto q=f.request();auto task=api.submit(h,f.runtime.handle(),f.agent,q);
    require(na_planner_close(h)==NA_BUSY&&na_planner_release(h,task)==NA_BUSY,"worker lifetime");
    for(unsigned i=0;i<1000;++i){auto in=f.policy.tick(f.agent,f.obs);require(in.state==NA_POLICY_FAILED,"local policy runs during slow LLM");}
    auto result=wait(h,task);require(result.step_count==2&&result.transport.state==3,"proposal returned");
    std::atomic<unsigned> polls{0};std::vector<std::thread> readers;for(unsigned i=0;i<4;++i)readers.emplace_back([&]{for(unsigned j=0;j<100;++j){auto v=api.get(h,task);if(v.step_count==2&&v.memories[0].value==0.5)++polls;}});for(auto& thread:readers)thread.join();require(polls==400,"concurrent proposal reads");
    auto reviewed=api.review(h,task,f.runtime.handle(),f.agent);require(reviewed.memories[0].expected_version==7&&reviewed.plan_revision==q.plan_revision,"review succeeds with source versions");
    require(f.policy.get(f.agent).revision==q.plan_revision&&f.life.agent_info(f.agent).permissions==1,"LLM has no policy or permission side effects");
    na_status wrong_thread=0;std::thread worker([&]{na_planner_proposal v{};v.struct_size=sizeof(v);wrong_thread=na_planner_review(h,task,f.runtime.handle(),f.agent,&v);});worker.join();require(wrong_thread==NA_WRONG_THREAD,"review respects host affinity");
    na_planner_proposal out{};out.struct_size=sizeof(out);require(na_planner_review(h,task,f.runtime.handle(),f.other,&out)==NA_PERMISSION_DENIED&&out.step_count==0,"cross agent denied and cleared");
    f.load();require(na_planner_review(h,task,f.runtime.handle(),f.agent,&out)==NA_CONFLICT&&out.step_count==0,"late revision refused");api.release(h,task);
    q=f.request();task=api.submit(h,f.runtime.handle(),f.agent,q);wait(h,task);f.obs.sequence=2;na_monotonic_ns(&f.obs.sampled_monotonic_ns);f.life.observe(f.agent,f.obs);require(na_planner_review(h,task,f.runtime.handle(),f.agent,&out)==NA_STALE_OBSERVATION,"old observation refused");api.release(h,task);
    q=f.request();task=api.submit(h,f.runtime.handle(),f.agent,q);wait(h,task);f.life.event(f.host,lifecycle_event(NA_HOST_PAUSE,1,3));require(na_planner_review(h,task,f.runtime.handle(),f.agent,&out)==NA_PAUSED,"paused review refused");f.life.event(f.host,lifecycle_event(NA_HOST_RESUME,2,3));api.release(h,task);
    q=f.request();task=api.submit(h,f.runtime.handle(),f.agent,q);wait(h,task);f.life.event(f.host,lifecycle_event(NA_HOST_WORLD_CHANGED,3,4));require(na_planner_review(h,task,f.runtime.handle(),f.agent,&out)!=NA_OK&&out.step_count==0,"world switch invalidates proposal");api.release(h,task);api.close(h);
}
void faults(){
    Fixture f;Planner api;auto q=f.request();auto c=config();
    for(auto status:{NA_BACKPRESSURE,NA_PERMISSION_DENIED,NA_IO_ERROR,NA_CORRUPT_DATA}){
        auto h=planning::open_test(c,std::make_unique<Fake>(0,status,status==NA_BACKPRESSURE?429:(status==NA_PERMISSION_DENIED?401:0)));auto t=api.submit(h,f.runtime.handle(),f.agent,q);auto r=wait(h,t);require(r.transport.result_status==static_cast<unsigned>(status)&&!r.step_count,"429/401/disconnect/bad transport explicit");auto info=api.info(h);require(info.transmitted==1&&info.admitted==1,"never retries");api.release(h,t);api.close(h);
    }
    auto h=planning::open_test(c,std::make_unique<Fake>(0,NA_OK,200,"bad output"));auto t=api.submit(h,f.runtime.handle(),f.agent,q);auto r=wait(h,t);require(r.transport.result_status==NA_CORRUPT_DATA&&r.transport.outcome_unknown&&!r.step_count,"bad output no proposal");api.release(h,t);require(api.info(h).reserved_micro_cny>0,"uncertain charge preserved");api.close(h);
    c.backend.timeout_ms=10;h=planning::open_test(c,std::make_unique<Fake>(500));t=api.submit(h,f.runtime.handle(),f.agent,q);r=wait(h,t);require(r.transport.result_status==NA_DEADLINE_EXCEEDED&&r.transport.total_ns<200000000,"bounded timeout");api.release(h,t);api.close(h);
    c=config();c.backend.queue_capacity=1;h=planning::open_test(c,std::make_unique<Fake>(100));t=api.submit(h,f.runtime.handle(),f.agent,q);na_handle extra=99;require(na_planner_submit(h,f.runtime.handle(),f.agent,&q,&extra)==NA_BACKPRESSURE&&!extra,"bounded queue");api.cancel(h,t);r=wait(h,t);require(r.transport.state==5&&r.step_count==0,"cancel wins over success");api.release(h,t);api.close(h);
    c=config();c.backend.max_cost_micro_cny=1;h=planning::open_test(c,std::make_unique<Fake>());require(na_planner_submit(h,f.runtime.handle(),f.agent,&q,&extra)==NA_CAPACITY_EXCEEDED&&!extra,"budget fails before send");require(api.info(h).transmitted==0,"zero network on budget rejection");api.close(h);
    c=config();c.allow_remote=0;require(na_planner_open(&c,&extra)==NA_PERMISSION_DENIED&&!extra,"no consent no credentials or network");
    require(na_planner_get(0,0,nullptr)==NA_INVALID_ARGUMENT&&na_planner_close(0)==NA_INVALID_HANDLE,"invalid ABI");
}
}
int main(){try{parser();integration();faults();std::cout<<"{\"status\":\"passed\",\"planner_checks\":"<<checks<<",\"local_ticks\":1000,\"fault_transport\":\"deterministic native injection, not real provider evidence\"}\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
