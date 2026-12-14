#include "model.hpp"
#include "perception.hpp"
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
using namespace native_agent_c;
namespace {
void must(bool ok,const char* text) {if(!ok)throw std::runtime_error(text);}
std::uint64_t now() {std::uint64_t n=0;check(na_monotonic_ns(&n));return n;}
template<class T> std::string hex(const T& v) {const char* digits="0123456789abcdef";const auto* b=reinterpret_cast<const unsigned char*>(&v);std::string s(sizeof(v)*2,'0');for(std::size_t i=0;i<sizeof(v);++i){s[i*2]=digits[b[i]>>4];s[i*2+1]=digits[b[i]&15];}return s;}
void be(std::vector<std::uint8_t>& b,unsigned n) {b.push_back(n>>24);b.push_back(n>>16);b.push_back(n>>8);b.push_back(n);}
void chunk(std::vector<std::uint8_t>& b,const char* name,const std::vector<std::uint8_t>& data) {
    be(b,static_cast<unsigned>(data.size()));auto begin=b.size();for(unsigned i=0;i<4;++i)b.push_back(name[i]);b.insert(b.end(),data.begin(),data.end());unsigned crc=0xffffffff;
    for(auto i=begin;i<b.size();++i){crc^=b[i];for(unsigned bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320u&static_cast<unsigned>(-static_cast<int>(crc&1)));}be(b,~crc);
}
std::vector<std::uint8_t> png(unsigned count,unsigned bright,std::vector<std::uint8_t>& pixels) {
    const unsigned width=count*24,height=24;pixels.resize(width*height);std::vector<std::uint8_t> rows;
    for(unsigned y=0;y<height;++y){rows.push_back(0);for(unsigned x=0;x<width;++x){auto value=static_cast<std::uint8_t>(x/24==bright?255:16);pixels[y*width+x]=value;rows.push_back(value);}}
    const unsigned len=static_cast<unsigned>(rows.size());std::vector<std::uint8_t> z={0x78,0x01,0x01,static_cast<std::uint8_t>(len),static_cast<std::uint8_t>(len>>8),static_cast<std::uint8_t>(~len),static_cast<std::uint8_t>((~len)>>8)};z.insert(z.end(),rows.begin(),rows.end());unsigned a=1,b=0;for(auto value:rows){a=(a+value)%65521;b=(b+a)%65521;}be(z,(b<<16)|a);
    std::vector<std::uint8_t> out={137,80,78,71,13,10,26,10},ihdr;be(ihdr,width);be(ihdr,height);for(auto value:{8,0,0,0,0})ihdr.push_back(value);chunk(out,"IHDR",ihdr);chunk(out,"IDAT",z);chunk(out,"IEND",{});return out;
}
na_policy_graph graph(bool derived,unsigned direction=0) {
    na_policy_graph g{};g.struct_size=sizeof(g);g.version=1;g.node_count=derived?13:1;
    auto leaf=[derived](na_policy_node& n,unsigned d){n.kind=NA_POLICY_ACTION;std::strcpy(n.key,"tiles.move");n.timeout_ns=derived?1000000000ULL:60000000000ULL;n.parameter_count=1;std::strcpy(n.parameters[0].name,"direction");n.parameters[0].value.kind=NA_INT;n.parameters[0].value.integer=d;};
    if(!derived){leaf(g.nodes[0],direction);return g;}g.nodes[0].kind=NA_POLICY_SELECTOR;g.nodes[0].child_count=4;
    for(unsigned d=0;d<4;++d){unsigned i=1+d*3;g.nodes[0].children[d]=i;g.nodes[i].kind=NA_POLICY_SEQUENCE;g.nodes[i].child_count=2;g.nodes[i].children[0]=i+1;g.nodes[i].children[1]=i+2;auto& c=g.nodes[i+1];c.kind=NA_POLICY_CONDITION;std::strcpy(c.key,"model_choice");c.expected_kind=NA_INT;c.expected=d;leaf(g.nodes[i+2],d);}return g;
}
void execute(Actions& actions,oss2048::Game& game,na_handle agent,const na_identity& identity,const na_observation& o,const na_policy_state& s,unsigned id) {
    na_action a{};a.struct_size=sizeof(a);a.protocol={1,0,0,0};a.identity=identity;a.action_id=id;a.observation_sequence=o.sequence;a.deadline_monotonic_ns=s.deadline_monotonic_ns;a.valid_until_tick=UINT64_MAX;std::strcpy(a.capability,s.key);a.parameter_count=s.parameter_count;std::copy_n(s.parameters,s.parameter_count,a.parameters);
    auto action=actions.submit(agent,a);auto dispatch=actions.prepare(action,NA_ADAPTER_EXECUTE,a.deadline_monotonic_ns);na_command_reply reply{};check(game.exchange(dispatch.packet,reply));na_action_info result{};check(actions.complete(dispatch.lease,&reply,result));must(result.state==NA_SUCCEEDED,"host effect unconfirmed");actions.release(action);
}
}
int main(int argc,char** argv) {
    na_handle model=0;
    try {
        must(argc==4,"usage: native_agent_model_demo provider(1|2) absolute_workspace.env NEW_OUTPUT_DIR");unsigned provider=static_cast<unsigned>(std::stoul(argv[1]));must(provider==1||provider==2,"provider");
        const auto out=std::filesystem::u8path(argv[3]);must(!std::filesystem::exists(out),"evidence must be new");std::filesystem::create_directories(out);std::ofstream trace(out/"raw.jsonl"),ticks_file(out/"local-ticks-ns.json");ticks_file<<'[';
        Models models;auto mc=Models::defaults(provider);auto path=std::filesystem::u8path(argv[2]).u8string();must(path.size()<sizeof(mc.credential_file),"credential path size");std::strcpy(mc.credential_file,path.c_str());model=models.open(mc);
        Runtime rt(4);Lifecycle life(rt);Perception perception(rt);Policy policy(rt);Actions actions(rt);auto hc=oss2048::config();hc.manifest.max_observation_age_ns=60000000000ULL;auto host=life.attach(hc);auto session=life.session(host,{sizeof(na_session_config),2,1,0,0});auto agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});auto local=life.bind(session,{sizeof(na_agent_binding),1,102,2});auto identity=life.agent_info(agent).identity,local_identity=life.agent_info(local).identity;
        auto pc=Perception::defaults();pc.max_age_ns=60000000000ULL;perception.open(host,pc);oss2048::prime();oss2048::game_srand(71);oss2048::Game game;oss2048::Game local_game;unsigned confirmed=0,local_confirmed=0;std::vector<std::uint64_t> tick_samples,request_samples;
        auto local_obs=oss2048::semantic_observation(local_identity,local_game.snapshot());life.observe(local,local_obs);policy.load(local,graph(false,local_game.choose()));
        for(unsigned step=0;step<6;++step) {
            auto snapshot=game.snapshot();auto obs=oss2048::semantic_observation(identity,snapshot);na_perception_frame frame{};frame.struct_size=sizeof(frame);frame.kind=NA_SEMANTIC_FRAME;frame.permissions=NA_PLAYER;frame.sequence=step*2+1;frame.observation=obs;frame.sampled_monotonic_ns=obs.sampled_monotonic_ns;std::strcpy(frame.source,"MIT2048-semantic");auto baseline=perception.publish(agent,frame);
            na_model_request q{};q.struct_size=sizeof(q);q.feature_count=1;q.observation_sequence=obs.sequence;q.deadline_monotonic_ns=now()+30000000000ULL;
            for(unsigned d=0;d<4;++d)if(snapshot.legal&(1u<<d)){q.candidate_ids[q.candidate_count]=d;++q.candidate_count;}
            must(q.candidate_count>=2,"not enough legal choices for visual test");unsigned target=(step+1)%q.candidate_count;auto expected=q.candidate_ids[target];for(unsigned i=0;i<q.candidate_count;++i)q.features[i][0]=i==target?100:0;
            std::vector<std::uint8_t> image,pixels;na_handle input=baseline;
            if(step>=4) {
                image=png(q.candidate_count,target,pixels);q.image_bytes=static_cast<unsigned>(image.size());for(auto& row:q.features)row[0]=0;
                std::strcpy(q.instruction,"The image shows adjacent vertical tiles, ordered left to right exactly like the candidates array. Select the candidate corresponding to the white brightest tile; other tiles are dark. Ignore numeric features.");
                auto img=frame;img.kind=NA_IMAGE_FRAME;img.sequence=step*2+2;img.base_sequence=obs.sequence;img.width=q.candidate_count*24;img.height=24;img.row_stride=img.width;img.pixel_format=NA_GRAY8;img.image_bytes=static_cast<unsigned>(pixels.size());std::strcpy(img.source,"synthetic-choice-camera");input=perception.publish(agent,img,pixels.data(),img.image_bytes);
                std::ofstream png_file(out/("synthetic-"+std::to_string(step)+".png"),std::ios::binary);png_file.write(reinterpret_cast<const char*>(image.data()),static_cast<std::streamsize>(image.size()));
            } else std::strcpy(q.instruction,"Select the candidate with the largest first numeric feature.");
            auto view=perception.acquire(agent,input);if(step>=4)perception.release(input);perception.release(baseline);const auto before=game.fingerprint();auto task=models.submit(model,q,image.data(),static_cast<unsigned>(image.size()));na_model_result result{};unsigned spins=0;
            do {
                auto local_state=policy.tick(local,local_obs);tick_samples.push_back(local_state.tick_ns);if(tick_samples.size()>1)ticks_file<<',';ticks_file<<local_state.tick_ns;
                if(spins%200==199) {execute(actions,local_game,local,local_identity,local_obs,local_state,1000+local_confirmed);++local_confirmed;policy.resolve(local,local_state.token,NA_POLICY_SUCCEEDED);policy.tick(local,local_obs);local_obs=oss2048::semantic_observation(local_identity,local_game.snapshot());life.observe(local,local_obs);policy.load(local,graph(false,local_game.choose()));}
                result=models.get(model,task);++spins;if(spins>=2000&&result.state<NA_MODEL_SUCCEEDED)std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while(result.state<NA_MODEL_SUCCEEDED||spins<2000);
            request_samples.push_back(result.request_ns);
            trace<<"{\"provider\":"<<provider<<",\"step\":"<<step<<",\"visual\":"<<(step>=4?"true":"false")<<",\"expected\":"<<expected<<",\"choice\":"<<result.candidate_id<<",\"result_status\":"<<result.result_status<<",\"http_status\":"<<result.http_status<<",\"request_ns\":"<<result.request_ns<<",\"input_tokens\":"<<result.input_tokens<<",\"output_tokens\":"<<result.output_tokens<<",\"cached_tokens\":"<<result.cached_tokens<<",\"cost_micro_cny\":"<<result.cost_micro_cny<<",\"response_id\":\""<<result.response_id<<"\",\"model_result_hex\":\""<<hex(result)<<"\",\"request_hex\":\""<<hex(q)<<"\"";
            trace<<"}\n";trace.flush();must(result.state==NA_MODEL_SUCCEEDED&&result.result_status==NA_OK&&result.candidate_id==expected,"real model did not satisfy frozen selection");models.release(model,task);
            must(game.fingerprint()==before&&life.agent_info(agent).observation_sequence==obs.sequence,"model changed host truth");na_perception_output derived{};derived.struct_size=sizeof(derived);derived.state_count=1;std::strcpy(derived.state[0].name,"model_choice");derived.state[0].value.kind=NA_INT;derived.state[0].value.integer=result.candidate_id;na_perception_completion completion{};check(perception.complete(view.lease,&derived,completion));policy.load(agent,graph(true));auto state=policy.tick(agent,completion.observation);must(state.token&&state.parameters[0].value.integer==result.candidate_id,"derived perception did not drive tree");execute(actions,game,agent,identity,obs,state,step+1);++confirmed;policy.resolve(agent,state.token,NA_POLICY_SUCCEEDED);policy.tick(agent,completion.observation);policy.clear(agent);
            trace<<"{\"provider\":"<<provider<<",\"step\":"<<step<<",\"host_confirmed\":true,\"board_before\":"<<before<<",\"board_after\":"<<game.fingerprint()<<",\"derived_hex\":\""<<hex(completion)<<"\",\"policy_hex\":\""<<hex(state)<<"\"}\n";trace.flush();
        }
        policy.interrupt(local);auto state=policy.get(local);if(state.token)policy.resolve(local,state.token,NA_POLICY_INTERRUPTED);policy.clear(local);perception.close(host);life.close_session(session);life.detach(host);auto info=models.info(model);models.close(model);model=0;ticks_file<<"]\n";must(tick_samples.size()>=10000&&local_confirmed>0,"local continuity");std::sort(tick_samples.begin(),tick_samples.end());
        std::ofstream report(out/"report.json");report<<"{\"task\":\"N12\",\"status\":\"passed\",\"provider\":"<<provider<<",\"semantic_successes\":4,\"visual_successes\":2,\"confirmed_actions\":"<<confirmed<<",\"local_confirmed_actions\":"<<local_confirmed<<",\"local_ticks\":"<<tick_samples.size()<<",\"local_tick_p99_ns\":"<<tick_samples[(tick_samples.size()-1)*99/100]<<",\"local_tick_max_ns\":"<<tick_samples.back()<<",\"first_request_ns\":"<<request_samples[0]<<",\"steady_request_ns\":[";for(unsigned i=1;i<request_samples.size();++i){if(i>1)report<<',';report<<request_samples[i];}report<<"],\"calls\":"<<info.transmitted<<",\"cost_micro_cny\":"<<info.cost_micro_cny<<",\"reserved_micro_cny\":"<<info.reserved_micro_cny<<",\"runtime\":\"native C++ + WinHTTP; real remote API + embedded MIT2048 rules; no Python runtime\"}\n";
        std::cout<<"{\"provider\":"<<provider<<",\"status\":\"passed\",\"confirmed\":"<<confirmed<<"}\n";return 0;
    } catch(const std::exception& e) {if(model){/* Process teardown is the last-resort boundary for an unconsumed failed task. */}std::cerr<<e.what()<<'\n';return 1;}
}
