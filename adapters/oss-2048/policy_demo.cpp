#include "policy.hpp"
#include "action.hpp"
#include "lifecycle.hpp"
#include "game.hpp"
#include <algorithm>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
using namespace native_agent_c;
namespace {
void must(bool ok,const char* message) { if(!ok) throw std::runtime_error(message); }
na_policy_graph read(const std::filesystem::path& path) {
    na_policy_graph g{}; std::ifstream file(path,std::ios::binary); file.read(reinterpret_cast<char*>(&g),sizeof(g));
    must(file.gcount()==sizeof(g)&&file.peek()==std::char_traits<char>::eof(),"invalid graph bytes"); return g;
}
template<class T> std::string hex(const T& input) {
    const auto* data=reinterpret_cast<const unsigned char*>(&input); const char* digits="0123456789abcdef"; std::string s(sizeof(input)*2,'0');
    for(std::size_t i=0;i<sizeof(input);++i) { s[i*2]=digits[data[i]>>4]; s[i*2+1]=digits[data[i]&15]; } return s;
}
}
int main(int argc,char** argv) {
    try {
        must(argc==6,"usage: policy_demo graph.bin replacement.bin output_dir seeds steps");
        const auto graph=read(argv[1]),replacement=read(argv[2]); const auto out=std::filesystem::path(argv[3]);
        const auto seeds=std::stoul(argv[4]),steps=std::stoul(argv[5]); must(seeds&&seeds<=1024&&steps&&steps<=100,"load bounds");
        must(!std::filesystem::exists(out),"evidence must be new"); std::filesystem::create_directories(out); std::ofstream trace(out/"raw.jsonl");
        unsigned confirmed=0,paired=0,replacements=0; oss2048::prime();
        for(unsigned seed=1;seed<=seeds;++seed) {
            oss2048::game_srand(seed); oss2048::Game game; auto reference=game; auto random=oss2048::random_state,reference_random=random;
            Runtime runtime(2); Lifecycle life(runtime); Policy policy(runtime); Actions actions(runtime);
            auto config=oss2048::config(); const auto host=life.attach(config); const auto session=life.session(host,{sizeof(na_session_config),2,1,0,0}); const auto agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});
            const auto identity=life.agent_info(agent).identity; policy.load(agent,graph);
            for(unsigned step=0;step<steps;++step) {
                const auto snapshot=game.snapshot(); const auto observation=oss2048::semantic_observation(identity,snapshot); life.observe(agent,observation);
                if(step==steps/2) { policy.load(agent,replacement); ++replacements; }
                auto state=policy.tick(agent,observation); unsigned ticks=1;
                while(!state.token&&state.state==NA_POLICY_RUNNING) { must(++ticks<=100,"tree failed to progress"); state=policy.tick(agent,observation); }
                must(state.request_kind==NA_POLICY_ACTION&&state.token,"tree did not produce action");
                must(state.parameter_count==1&&std::strcmp(state.key,"tiles.move")==0,"unexpected intent");
                const auto direction=static_cast<unsigned>(state.parameters[0].value.integer); must(direction<4&&(snapshot.legal&(1u<<direction)),"illegal tree decision");
                na_action action{}; action.struct_size=sizeof(action); action.protocol={1,0,0,0}; action.identity=identity; action.action_id=step+1; action.observation_sequence=observation.sequence;
                action.deadline_monotonic_ns=state.deadline_monotonic_ns; action.valid_until_tick=UINT64_MAX; std::strcpy(action.capability,state.key); action.parameter_count=state.parameter_count; std::copy_n(state.parameters,state.parameter_count,action.parameters);
                const auto id=actions.submit(agent,action); const auto dispatch=actions.prepare(id,NA_ADAPTER_EXECUTE,action.deadline_monotonic_ns);
                na_command_reply reply{}; oss2048::random_state=random; check(game.exchange(dispatch.packet,reply)); random=oss2048::random_state;
                na_action_info result{}; check(actions.complete(dispatch.lease,&reply,result)); must(result.state==NA_SUCCEEDED,"game did not confirm effect"); ++confirmed; actions.release(id);
                oss2048::random_state=reference_random; must(reference.step(direction),"reference rejected move"); reference_random=oss2048::random_state;
                must(game.fingerprint()==reference.fingerprint()&&game.score==reference.score&&game.moves==reference.moves,"paired board mismatch"); ++paired;
                policy.resolve(agent,state.token,NA_POLICY_SUCCEEDED); const auto terminal=policy.tick(agent,observation); must(terminal.state==NA_POLICY_SUCCEEDED,"tree task not completed");
                trace<<"{\"seed\":"<<seed<<",\"step\":"<<step<<",\"direction\":"<<direction<<",\"board_before\":\""<<snapshot.board<<"\",\"board_after\":"<<game.fingerprint()<<",\"score\":"<<game.score<<",\"observation\":\""<<hex(observation)<<"\",\"policy\":\""<<hex(state)<<"\",\"action\":\""<<hex(action)<<"\",\"packet\":\""<<hex(dispatch.packet)<<"\",\"reply\":\""<<hex(reply)<<"\",\"result\":\""<<hex(result)<<"\"}\n";
                policy.restart(agent);
            }
            policy.clear(agent); life.close_session(session); life.detach(host);
        }
        must(trace.good(),"trace write failed"); trace.close();
        std::ofstream report(out/"report.json"); report<<"{\"task\":\"N11\",\"status\":\"passed\",\"seeds\":"<<seeds<<",\"steps_per_seed\":"<<steps<<",\"confirmed_actions\":"<<confirmed<<",\"paired_boards\":"<<paired<<",\"mismatches\":0,\"strategy_replacements\":"<<replacements<<",\"runtime\":\"native C++ embedded MIT2048 upstream rules; no Python/LLM/network\"}\n";
        std::cout<<"{\"status\":\"passed\",\"confirmed_actions\":"<<confirmed<<",\"mismatches\":0}\n"; return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<"\n"; return 1; }
}
