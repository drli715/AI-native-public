#include "recovery.hpp"
#include "lifecycle_fixture.hpp"
#include "training_fixture.hpp"
#include "wire.hpp"
#include <filesystem>
namespace {
std::uint64_t now(){std::uint64_t n=0;na_monotonic_ns(&n);return n;}
na_command_reply exchange(const na_dispatch& d){std::cout<<"PACKET "<<recovery_hex(d.packet)<<std::endl;std::string line;if(!std::getline(std::cin,line)||line.rfind("REPLY ",0)!=0)throw std::runtime_error("missing host reply");return recovery_unhex<na_command_reply>(line.substr(6));}
}
int main(int argc,char** argv){try{
    if(argc!=4)throw std::runtime_error("controller seed|restore stage absolute-directory");
    const std::string mode=argv[1],stage=argv[2];
    native_agent_c::Runtime rt(4);auto hc=lifecycle_config();if(stage=="unknown-noquery"){hc.manifest.features&=~NA_HOST_QUERY;hc.manifest.mappings[0].capability.supports_query=0;hc.manifest.mappings[0].query_command[0]=0;}
    na_handle host=0;native_agent_c::check(na_host_attach(rt.handle(),&hc,&host));na_recovery_config cfg{};cfg.struct_size=sizeof(cfg);cfg.journal_bytes_max=16777216;cfg.action_limit=4;cfg.model_request_limit=3;cfg.cost_limit_micro_cny=1000;auto path=std::filesystem::u8path(argv[3]).u8string();if(path.size()>=sizeof(cfg.directory))throw std::runtime_error("path too long");std::memcpy(cfg.directory,path.c_str(),path.size()+1);native_agent_c::Recovery recovery(rt.handle(),host,cfg);na_handle weights=0;
    if(mode=="seed"){
        na_session_config sc{sizeof(sc),NA_GAMER_DIRECTION,15,0,7};na_handle session=0;native_agent_c::check(na_session_create(rt.handle(),host,&sc,&session));na_handle agent=0;na_agent_binding b{sizeof(b),15,101,1};native_agent_c::check(na_agent_bind(rt.handle(),session,&b,&agent));auto o=lifecycle_observation(rt.handle(),agent,1);native_agent_c::check(na_agent_observe(rt.handle(),agent,&o));
        const bool model=stage.rfind("model_",0)==0;
        if(model){weights=native_agent_c::Learning::open(learning_example::config());native_agent_c::Learning::add(weights,learning_example::initial());native_agent_c::Learning::activate(weights,1,0);}
        recovery.commit(weights);auto info=recovery.info();na_recovery_charge q{sizeof(q),0,1,info.generation,1,2,900};recovery.charge(q);
        if(model){if(stage=="model_old")recovery_gate(stage);auto trained=native_agent_c::Learning::train(learning_example::request());native_agent_c::Learning::add(weights,trained);if(stage=="model_registered")recovery_gate(stage);native_agent_c::Learning::activate(weights,2,1);if(stage=="model_before_commit")recovery_gate(stage);recovery.commit(weights);if(stage=="model_after_commit")recovery_gate(stage);native_agent_c::Learning::rollback(weights,2);recovery.commit(weights);recovery_gate("model_rollback");}
        if(stage=="before_submit")recovery_gate(stage);
        auto action=lifecycle_request(rt.handle(),agent,NA_ADAPTER_EXECUTE,1).action;na_handle a=0;native_agent_c::check(na_action_submit(rt.handle(),agent,&action,&a));if(stage=="before_commit")recovery_gate(stage);recovery.commit();if(stage=="after_submit"||stage=="before_dispatch")recovery_gate(stage);
        auto dispatch=recovery.prepare(a,NA_ADAPTER_EXECUTE,now()+30000000000ULL);if(stage=="after_prepare")recovery_gate(stage);auto reply=exchange(dispatch);recovery.complete(dispatch.lease,&reply);recovery_gate(stage);throw std::runtime_error("supervisor did not kill controller");
    }
    if(mode!="restore")throw std::runtime_error("unknown mode");
    weights=recovery.restore();const auto before=recovery.info();unsigned terminal=0,unknown=0,cancelled=0,queries=0;
    for(unsigned i=0;i<before.actions;++i){const auto a=recovery.action(i);na_action_info info{};info.struct_size=sizeof(info);native_agent_c::check(na_action_get(rt.handle(),a,&info));if(info.state==NA_OUTCOME_UNKNOWN&&info.supports_query){auto dispatch=recovery.prepare(a,NA_ADAPTER_QUERY,now()+30000000000ULL);auto reply=exchange(dispatch);info=recovery.complete(dispatch.lease,&reply);++queries;}if(info.state==NA_OUTCOME_UNKNOWN)++unknown;if(info.state==NA_SUCCEEDED)++terminal;if(info.state==NA_CANCELLED)++cancelled;}
    std::uint64_t version=0;if(weights){auto lease=native_agent_c::Learning::acquire(weights);na_weight_input x{};x.struct_size=sizeof(x);x.feature_count=2;x.features[0]=.2;x.features[1]=.4;version=native_agent_c::Learning::predict(weights,lease,x).version;native_agent_c::Learning::release(weights,lease);}
    if(!unknown){const auto a=recovery.agent(0).agent;na_agent_info ai{};ai.struct_size=sizeof(ai);native_agent_c::check(na_agent_get_info(rt.handle(),a,&ai));auto o=lifecycle_observation(rt.handle(),a,ai.observation_sequence+1);native_agent_c::check(na_agent_observe(rt.handle(),a,&o));auto request=lifecycle_request(rt.handle(),a,NA_ADAPTER_EXECUTE,100).action;na_handle action=0;native_agent_c::check(na_action_submit(rt.handle(),a,&request,&action));auto d=recovery.prepare(action,NA_ADAPTER_EXECUTE,now()+30000000000ULL);auto reply=exchange(d);recovery.complete(d.lease,&reply);}
    auto after=recovery.info();recovery.checkpoint();recovery.close();if(weights)native_agent_c::Learning::close(weights);
    std::cout<<"{\"status\":\"passed\",\"actions_before\":"<<before.action_used<<",\"actions_after\":"<<after.action_used<<",\"requests\":"<<after.model_requests_used<<",\"cost\":"<<after.cost_used_micro_cny<<",\"model_version\":"<<version<<",\"queries\":"<<queries<<",\"terminal\":"<<terminal<<",\"cancelled\":"<<cancelled<<",\"unknown\":"<<unknown<<",\"restores\":"<<after.restore_count<<"}"<<std::endl;return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}}
