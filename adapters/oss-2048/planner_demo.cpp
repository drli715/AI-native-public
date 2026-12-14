#include "planner.hpp"
#include "policy.hpp"
#include "action.hpp"
#include "lifecycle.hpp"
#include "game.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
#include <vector>
using namespace native_agent_c;
namespace {
void must(bool ok,const char* text){if(!ok)throw std::runtime_error(text);}
std::uint64_t now(){std::uint64_t n=0;check(na_monotonic_ns(&n));return n;}
template<class T>std::string hex(const T& v){const char* digits="0123456789abcdef";const auto* b=reinterpret_cast<const unsigned char*>(&v);std::string s(sizeof(v)*2,'0');for(std::size_t i=0;i<sizeof(v);++i){s[2*i]=digits[b[i]>>4];s[2*i+1]=digits[b[i]&15];}return s;}
na_policy_graph graph(unsigned d){na_policy_graph g{};g.struct_size=sizeof(g);g.version=1;g.node_count=1;auto& n=g.nodes[0];n.kind=NA_POLICY_ACTION;std::strcpy(n.key,"tiles.move");n.timeout_ns=60000000000ULL;n.parameter_count=1;std::strcpy(n.parameters[0].name,"direction");n.parameters[0].value.kind=NA_INT;n.parameters[0].value.integer=d;return g;}
void execute(Actions& api,oss2048::Game& game,na_handle agent,const na_identity& identity,const na_observation& o,const na_policy_state& s,unsigned id){
    na_action a{};a.struct_size=sizeof(a);a.protocol={1,0,0,0};a.identity=identity;a.action_id=id;a.observation_sequence=o.sequence;a.deadline_monotonic_ns=s.deadline_monotonic_ns;a.valid_until_tick=UINT64_MAX;std::strcpy(a.capability,s.key);a.parameter_count=s.parameter_count;std::copy_n(s.parameters,s.parameter_count,a.parameters);
    auto action=api.submit(agent,a);auto d=api.prepare(action,NA_ADAPTER_EXECUTE,a.deadline_monotonic_ns);na_command_reply reply{};check(game.exchange(d.packet,reply));na_action_info r{};check(api.complete(d.lease,&reply,r));must(r.state==NA_SUCCEEDED,"host action unconfirmed");api.release(action);
}
}
int main(int argc,char** argv){
    na_handle pending_context=0,pending_task=0;
    try{
        must(argc==4,"usage: native_agent_planner_demo provider absolute.env NEW_OUTPUT_DIR");unsigned provider=static_cast<unsigned>(std::stoul(argv[1]));must(provider==1||provider==2,"provider");
        const auto out=std::filesystem::u8path(argv[3]);must(!std::filesystem::exists(out),"new evidence required");std::filesystem::create_directories(out);std::ofstream trace(out/"trace.jsonl"),ticks_file(out/"ticks.json");ticks_file<<'[';
        Runtime runtime{8};Lifecycle life{runtime};Policy policy{runtime};Actions actions{runtime};Planner planner;oss2048::prime();oss2048::Game game,local_game;
        auto config=oss2048::config();config.manifest.max_observation_age_ns=60000000000ULL;auto host=life.attach(config);auto session=life.session(host,{sizeof(na_session_config),2,1,0,1});auto agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});auto local=life.bind(session,{sizeof(na_agent_binding),1,102,2});auto identity=life.agent_info(agent).identity,local_id=life.agent_info(local).identity;
        na_planner_config c{};c.struct_size=sizeof(c);c.allow_remote=1;c.backend.struct_size=sizeof(c.backend);c.backend.provider=provider;c.backend.queue_capacity=4;c.backend.max_requests=8;c.backend.timeout_ms=30000;c.backend.max_output_tokens=256;c.backend.max_cost_micro_cny=250000;must(std::strlen(argv[2])<sizeof(c.backend.credential_file),"credential path length");std::strcpy(c.backend.credential_file,argv[2]);auto h=planner.open(c);
        pending_context=h;
        auto local_obs=oss2048::semantic_observation(local_id,local_game.snapshot());life.observe(local,local_obs);policy.load(local,graph(local_game.choose()));std::vector<std::uint64_t> ticks,requests;unsigned confirmed=0,local_confirmed=0,memories=0;
        for(unsigned round=0;round<2;++round){
            auto snapshot=game.snapshot();auto obs=oss2048::semantic_observation(identity,snapshot);life.observe(agent,obs);policy.load(agent,graph(game.choose()));
            na_planner_request q{};q.struct_size=sizeof(q);q.goal_count=1;q.goals[0]={1,0,static_cast<double>(snapshot.score+100)};q.feature_count=1;q.observation[0]=snapshot.score;q.memory_count=1;q.memories[0]={1,0,round,0,1};q.observation_sequence=obs.sequence;q.plan_revision=policy.get(agent).revision;q.deadline_monotonic_ns=now()+30000000000ULL;
            for(unsigned d=0;d<4;++d)if(snapshot.legal&(1u<<d)){auto& option=q.options[q.option_count++];option.id=d+1;option.features[0]=d==game.choose()?100:1;}
            pending_context=h;
            const auto before=game.fingerprint();auto task=planner.submit(h,runtime.handle(),agent,q);pending_task=task;na_planner_proposal result{};unsigned spins=0;
            do{
                auto state=policy.tick(local,local_obs);ticks.push_back(state.tick_ns);if(ticks.size()>1)ticks_file<<',';ticks_file<<state.tick_ns;
                if(spins<1000&&spins%200==199){execute(actions,local_game,local,local_id,local_obs,state,1000+local_confirmed);++local_confirmed;policy.resolve(local,state.token,NA_POLICY_SUCCEEDED);policy.tick(local,local_obs);local_obs=oss2048::semantic_observation(local_id,local_game.snapshot());life.observe(local,local_obs);policy.load(local,graph(local_game.choose()));}
                result=planner.get(h,task);++spins;if(spins>=1000&&result.transport.state<3)std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }while(result.transport.state<3||spins<1000);
            trace<<"{\"round\":"<<round<<",\"request_hex\":\""<<hex(q)<<"\",\"proposal_hex\":\""<<hex(result)<<"\",\"http\":"<<result.transport.http_status<<",\"result_status\":"<<result.transport.result_status<<",\"response_id\":\""<<result.transport.response_id<<"\"}\n";trace.flush();
            must(result.transport.state==3&&result.transport.result_status==0&&result.memory_count==1,"real structured planning failed");result=planner.review(h,task,runtime.handle(),agent);must(result.plan_revision==q.plan_revision&&result.memories[0].expected_version==round,"source/version review");must(game.fingerprint()==before&&life.agent_info(agent).permissions==1,"proposal changed truth or authorization");requests.push_back(result.transport.request_ns);++memories;
            unsigned direction=result.steps[0]-1;must(direction<4&&(snapshot.legal&(1u<<direction)),"illegal plan step");policy.load(agent,graph(direction));auto state=policy.tick(agent,obs);execute(actions,game,agent,identity,obs,state,round+1);++confirmed;policy.resolve(agent,state.token,NA_POLICY_SUCCEEDED);policy.tick(agent,obs);policy.clear(agent);planner.release(h,task);pending_task=0;
            trace<<"{\"round\":"<<round<<",\"steps\":"<<result.step_count<<",\"memory_proposals\":"<<result.memory_count<<",\"host_confirmed\":true,\"board_before\":"<<before<<",\"board_after\":"<<game.fingerprint()<<"}\n";
        }
        // Explicit offline policy continuation after the LLM context closes.
        auto info=planner.info(h);planner.close(h);pending_context=0;for(unsigned i=0;i<1000;++i){auto s=policy.tick(local,local_obs);ticks.push_back(s.tick_ns);ticks_file<<','<<s.tick_ns;}
        auto s=policy.get(local);execute(actions,local_game,local,local_id,local_obs,s,1000+local_confirmed);++local_confirmed;policy.resolve(local,s.token,NA_POLICY_SUCCEEDED);policy.tick(local,local_obs);policy.clear(local);life.close_session(session);life.detach(host);ticks_file<<"]\n";
        must(ticks.size()>=3000&&local_confirmed>=11&&info.transmitted==2&&info.reserved_micro_cny==0,"local continuity or accounting");std::sort(ticks.begin(),ticks.end());
        std::ofstream report(out/"report.json");report<<"{\"task\":\"N13\",\"status\":\"passed\",\"provider\":"<<provider<<",\"real_requests\":"<<info.transmitted<<",\"confirmed_actions\":"<<confirmed<<",\"memory_proposals\":"<<memories<<",\"local_confirmed_actions\":"<<local_confirmed<<",\"local_ticks\":"<<ticks.size()<<",\"local_tick_p99_ns\":"<<ticks[(ticks.size()-1)*99/100]<<",\"local_tick_max_ns\":"<<ticks.back()<<",\"first_request_ns\":"<<requests[0]<<",\"steady_request_ns\":"<<requests[1]<<",\"cost_micro_cny\":"<<info.cost_micro_cny<<",\"reserved_micro_cny\":"<<info.reserved_micro_cny<<",\"offline_ticks\":1000,\"runtime\":\"native C++ + WinHTTP; MIT2048 rules; no Python\"}\n";
        std::cout<<"{\"status\":\"passed\",\"provider\":"<<provider<<"}\n";return 0;
    }catch(const std::exception& e){
        // Close workers before CRT/DLL teardown, including failed network calls.
        if(pending_context){if(pending_task){na_planner_cancel(pending_context,pending_task);na_planner_proposal r{};r.struct_size=sizeof(r);while(na_planner_get(pending_context,pending_task,&r)==NA_OK&&r.transport.state<3)std::this_thread::sleep_for(std::chrono::milliseconds(1));na_planner_release(pending_context,pending_task);}na_planner_close(pending_context);}
        std::cerr<<e.what()<<'\n';return 1;
    }
}
