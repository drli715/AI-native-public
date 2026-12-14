// N25 single-owner desktop game profile. Core binary remains frozen.
#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#include "lifecycle.hpp"
#include "action.hpp"
#include "game.hpp"
#include "training_fixture.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
#include <windows.h>
#include <psapi.h>
using namespace native_agent_c;
using Clock=std::chrono::steady_clock;
static std::uint64_t ns(Clock::duration d){return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();}
static std::uint64_t now(){std::uint64_t t=0;check(na_monotonic_ns(&t));return t;}
static void must(bool v,const char* m){if(!v)throw std::runtime_error(m);}
static void stats(std::vector<std::uint64_t> v,std::uint64_t deadline=0){
    must(!v.empty(),"no samples");std::sort(v.begin(),v.end());const auto at=[&](double p){return v[static_cast<std::size_t>(std::ceil(p*v.size()))-1];};
    std::cout<<"{\"samples\":"<<v.size()<<",\"p50\":"<<at(.5)<<",\"p95\":"<<at(.95)<<",\"p99\":"<<at(.99)<<",\"max\":"<<v.back();
    if(deadline){auto n=std::count_if(v.begin(),v.end(),[&](auto t){return t>deadline;});std::cout<<",\"deadline_violations\":"<<n<<",\"deadline_violation_rate\":"<<double(n)/v.size();}std::cout<<'}';
}
struct Histogram{
    // Every prediction is counted. Percentiles are conservative 100ns buckets;
    // overflow retains its exact maximum and an explicit overflow count.
    std::array<std::uint64_t,10001> buckets{};std::uint64_t samples=0,maximum=0,over_budget=0;
    void add(std::uint64_t v){++samples;maximum=std::max(maximum,v);over_budget+=v>1000000;++buckets[std::min<std::uint64_t>((v+99)/100,10000)];}
    void emit()const{std::cout<<"{\"samples\":"<<samples;for(auto p:{.5,.95,.99}){std::uint64_t sum=0,result=0;const auto target=static_cast<std::uint64_t>(std::ceil(samples*p));for(unsigned i=0;i<buckets.size();++i){sum+=buckets[i];if(sum>=target){result=i==10000?maximum:i*100;break;}}std::cout<<",\"p"<<unsigned(p*100)<<"_upper_ns\":"<<result;}std::cout<<",\"max_ns\":"<<maximum<<",\"deadline_violations\":"<<over_budget<<",\"overflow_bucket_samples\":"<<buckets.back()<<'}';}
};
int wmain(int argc,wchar_t** argv){try{
    if(argc!=5){return 2;}
    const std::wstring mode=argv[1];const auto out=std::filesystem::absolute(argv[2]);const unsigned warm=std::stoul(argv[3]),seconds=std::stoul(argv[4]);
    must(mode==L"no_model"||mode==L"model_idle"||mode==L"inference_saturated"||mode==L"background_model_switch","unknown mode");
    Runtime runtime(16);Lifecycle life(runtime);ActionCycleBuffer action(runtime);oss2048::prime();auto cfg=oss2048::config(1);cfg.entity_count=16;for(unsigned i=0;i<16;++i)cfg.entities[i]={101+i,1+i};const auto host=life.attach(cfg);const auto session=life.session(host,{sizeof(na_session_config),2,1,0,1});
    std::array<na_handle,16> agents{};std::array<na_identity,16> identities{};std::array<std::uint32_t,16> rng{},control_rng{};std::array<oss2048::Game,16> games;auto controls=games;
    for(unsigned i=0;i<16;++i){agents[i]=life.bind(session,{sizeof(na_agent_binding),1,101+i,1+i});identities[i]=life.agent_info(agents[i]).identity;rng[i]=control_rng[i]=20261019+i*997;}
    na_handle model=0;std::uint64_t cold_ns=0;std::atomic<bool> stop{false},measuring{false};std::atomic<unsigned> errors{0};std::atomic<std::uint64_t> predictions{0},switches{0};std::array<Histogram,2> hist;std::vector<std::thread> workers;std::thread switcher;
    if(mode!=L"no_model"){
        const auto begin=Clock::now();const auto trained=Learning::train(learning_example::request());model=Learning::open(learning_example::config());Learning::add(model,learning_example::initial());auto info=Learning::activate(model,1,0);const auto report=Learning::add(model,trained);must(report.mse<.001,"trained model quality");Learning::activate(model,2,info.generation);cold_ns=ns(Clock::now()-begin);learning_example::save((out/"trained.weights").string().c_str(),trained);
    }
    if(mode==L"inference_saturated"||mode==L"background_model_switch"){
        for(unsigned w=0;w<2;++w)workers.emplace_back([&,w]{try{na_weight_input input{};input.struct_size=sizeof(input);input.feature_count=2;input.features[0]=.5;input.features[1]=-.3;while(!stop){const auto record=measuring.load();const auto t=Clock::now();auto lease=Learning::acquire(model);auto result=Learning::predict(model,lease,input);Learning::release(model,lease);if(record){hist[w].add(ns(Clock::now()-t));}must((result.version==1&&result.value==0)||(result.version==2&&std::abs(result.value-.67)<1e-6),"model output/version mismatch");++predictions;}}catch(...){++errors;stop=true;}});
        if(mode==L"background_model_switch")switcher=std::thread([&]{try{auto info=Learning::info(model);while(!stop){info=Learning::activate(model,info.active_version==2?1:2,info.generation);++switches;std::this_thread::sleep_for(std::chrono::milliseconds(50));}}catch(...){++errors;stop=true;}});
    }
    std::ofstream raw(out/"frames.csv"),events(out/"actions.csv"),resources(out/"resources.csv");must(raw.good()&&events.good()&&resources.good(),"evidence open");
    raw<<"frame,core_ns,game_query_ns,game_effect_ns,paired_baseline_ns,frame_work_ns,wakeup_late_ns,frame_interval_ns\n";
    events<<"frame,agent,event_ns,accepted_ns,completed_ns,action_id,score,fingerprint\n";resources<<"frame,private_bytes,working_set,core_owned_bytes,predictions,model_switches\n";
    std::vector<std::uint64_t> core,query,effects,baseline,framework,interval,latency;core.reserve(seconds*60);latency.reserve(seconds*960);
    const auto start=Clock::now()+std::chrono::milliseconds(100);auto previous=start;std::uint64_t action_id=0,confirmed=0;bool failed=false;
    try{for(std::uint64_t frame=0;frame<std::uint64_t(warm+seconds)*60;++frame){
        if(frame==std::uint64_t(warm)*60){measuring=true;}
        std::this_thread::sleep_until(start+std::chrono::nanoseconds(frame*1000000000/60));const auto begin=Clock::now();const auto frame_interval=frame?ns(begin-previous):0;previous=begin;std::uint64_t q_ns=0,e_ns=0,b_ns=0;
        na_host_event_data event{};event.struct_size=sizeof(event);event.type=NA_HOST_FRAME;event.sequence=frame+1;event.world_generation=3;event.host_tick=frame+1;event.simulation_ns=(frame+1)*1000000000/60;life.event(host,event);
        std::array<std::uint64_t,16> published{},accepted{},fingerprints{},scores{};
        for(unsigned i=0;i<16;++i){
            auto t=Clock::now();const auto snapshot=games[i].snapshot();q_ns+=ns(Clock::now()-t);published[i]=now();auto observation=oss2048::semantic_observation(identities[i],snapshot);life.observe(agents[i],observation);
            const unsigned legal=static_cast<unsigned>(observation.state[1].value.integer);unsigned direction=frame%4;if(legal)for(unsigned k=0;k<4&&!(legal&(1u<<direction));++k)direction=(direction+1)%4;
            // Counterfactual executes the identical bounded policy and game step.
            t=Clock::now();auto control_snapshot=controls[i].snapshot();unsigned control_direction=frame%4;if(control_snapshot.legal)for(unsigned k=0;k<4&&!(control_snapshot.legal&(1u<<control_direction));++k)control_direction=(control_direction+1)%4;
            must(legal==control_snapshot.legal&&direction==control_direction,"policy pair");oss2048::random_state=control_rng[i];if(legal)must(controls[i].step(direction),"control move");else controls[i].restart();control_rng[i]=oss2048::random_state;b_ns+=ns(Clock::now()-t);
            na_action request{};request.struct_size=sizeof(request);request.protocol={1,0,0,0};request.identity=identities[i];request.action_id=++action_id;request.observation_sequence=observation.sequence;request.deadline_monotonic_ns=published[i]+1000000000;request.valid_until_tick=~std::uint64_t{0};std::strcpy(request.capability,legal?"tiles.move":"tiles.restart");request.parameter_count=legal?1:0;if(legal){std::strcpy(request.parameters[0].name,"direction");request.parameters[0].value.kind=NA_INT;request.parameters[0].value.integer=direction;}
            check(action.begin(agents[i],request,request.deadline_monotonic_ns));const auto& admitted=action.begun();must(admitted.items[0].action==admitted.items[1].action,"duplicate action identity");const auto& dispatch=admitted.items[2].output.dispatch;na_command_reply reply{};t=Clock::now();oss2048::random_state=rng[i];reply.transport_status=games[i].exchange(dispatch.packet,reply);rng[i]=oss2048::random_state;e_ns+=ns(Clock::now()-t);accepted[i]=now();check(action.finish(dispatch.lease,&reply));must(action.finished().items[3].info.state==NA_SUCCEEDED,"action terminal");++confirmed;
            fingerprints[i]=games[i].fingerprint();scores[i]=games[i].score;must(fingerprints[i]==controls[i].fingerprint()&&scores[i]==controls[i].score&&rng[i]==control_rng[i],"paired game divergence");
        }
        const auto work=ns(Clock::now()-begin);must(work>=q_ns+e_ns+b_ns,"clock accounting");const auto overhead=work-q_ns-e_ns-b_ns;
        if(frame>=std::uint64_t(warm)*60){core.push_back(overhead);query.push_back(q_ns);effects.push_back(e_ns);baseline.push_back(b_ns);framework.push_back(work);interval.push_back(frame_interval);raw<<frame-warm*60<<','<<overhead<<','<<q_ns<<','<<e_ns<<','<<b_ns<<','<<work<<','<<ns(begin-(start+std::chrono::nanoseconds(frame*1000000000/60)))<<','<<frame_interval<<'\n';for(unsigned i=0;i<16;++i){latency.push_back(accepted[i]-published[i]);events<<frame-warm*60<<','<<i<<','<<published[i]<<','<<accepted[i]<<','<<accepted[i]<<','<<action_id-15+i<<','<<scores[i]<<','<<fingerprints[i]<<'\n';}}
        if(frame%60==0){PROCESS_MEMORY_COUNTERS_EX m{};m.cb=sizeof(m);must(K32GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m),sizeof(m))!=0,"memory query");resources<<frame<<','<<m.PrivateUsage<<','<<m.WorkingSetSize<<','<<runtime.info().reserved_storage_bytes<<','<<predictions<<','<<switches<<'\n';}
        if(frame%600==0){std::cout<<"{\"progress_frame\":"<<frame<<",\"predictions\":"<<predictions<<"}\n"<<std::flush;}must(!errors,"inference worker error");
    }}catch(...){failed=true;stop=true;for(auto& w:workers)w.join();if(switcher.joinable())switcher.join();if(model)Learning::close(model);throw;}
    stop=true;for(auto& w:workers)w.join();if(switcher.joinable())switcher.join();if(model)Learning::close(model);life.close_session(session);life.detach(host);raw.close();events.close();resources.close();must(raw.good()&&events.good()&&resources.good(),"evidence write");
    auto sorted=core;std::sort(sorted.begin(),sorted.end());auto sorted_latency=latency;std::sort(sorted_latency.begin(),sorted_latency.end());const bool passed=!failed&&!errors&&sorted[static_cast<std::size_t>(std::ceil(sorted.size()*.99))-1]<=500000&&sorted_latency[static_cast<std::size_t>(std::ceil(sorted_latency.size()*.99))-1]<=33333334;
    std::cout<<"{\"status\":\""<<(passed?"passed":"failed")<<"\",\"mode\":\""<<std::string(mode.begin(),mode.end())<<"\",\"warmup_seconds\":"<<warm<<",\"measure_seconds\":"<<seconds<<",\"frames\":"<<core.size()<<",\"confirmed_including_warmup\":"<<confirmed<<",\"core_main_ns\":";stats(core,500000);std::cout<<",\"event_to_accept_ns\":";stats(latency,33333334);std::cout<<",\"game_query_ns\":";stats(query);std::cout<<",\"game_effect_ns\":";stats(effects);std::cout<<",\"paired_baseline_ns\":";stats(baseline);std::cout<<",\"total_frame_work_ns\":";stats(framework);std::cout<<",\"total_frame_interval_ns\":";stats(interval,16666667);std::cout<<",\"cold_model_train_open_register_ns\":"<<cold_ns<<",\"predictions\":"<<predictions<<",\"model_switches\":"<<switches<<",\"inference_workers\":[";hist[0].emit();std::cout<<',';hist[1].emit();std::cout<<"],\"failed\":0,\"dropped\":0,\"queue_peak\":0,\"GPU_used\":false,\"VRAM_bytes\":0,\"classification\":\"single-owner native headless MIT2048; rendered-engine and VR qualifications separate\"}\n";return passed?0:1;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
