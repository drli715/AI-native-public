#include "recovery.hpp"
#include "lifecycle_fixture.hpp"
#include <filesystem>
#include <iostream>
#include <thread>
namespace {
unsigned checks=0;
void require(bool b){++checks;if(!b)throw std::runtime_error("recovery check "+std::to_string(checks));}
[[maybe_unused]] std::uint64_t now(){std::uint64_t n=0;na_monotonic_ns(&n);return n;}
}
int main(){try{
#ifdef NA_TEST_RECOVERY
    const auto directory=std::filesystem::absolute("recovery-unit-"+std::to_string(now()));
    na_recovery_config cfg{};cfg.struct_size=sizeof(cfg);cfg.journal_bytes_max=4194304;cfg.action_limit=2;cfg.model_request_limit=3;cfg.cost_limit_micro_cny=1000;auto path=directory.u8string();std::memcpy(cfg.directory,path.c_str(),path.size()+1);
    AdapterFixture external;na_handle saved_agent=0;na_recovery_charge charge{};
    {
        native_agent_c::Runtime rt(4);auto config=lifecycle_config();na_handle host=0;native_agent_c::check(na_host_attach(rt.handle(),&config,&host));
        native_agent_c::Recovery recovery(rt.handle(),host,cfg);require(recovery.info().generation==0);
        na_handle w=0;na_recovery_info info{};info.struct_size=sizeof(info);require(na_recovery_restore(rt.handle(),host,&w,&info)==NA_NOT_FOUND);
        na_session_config sc{sizeof(sc),NA_GAMER_DIRECTION,15,0,7};na_handle session=0;native_agent_c::check(na_session_create(rt.handle(),host,&sc,&session));
        na_handle agents[2]{};na_handle actions[2]{};
        for(unsigned i=0;i<2;++i){na_agent_binding b{sizeof(b),15,101+i,1+i};native_agent_c::check(na_agent_bind(rt.handle(),session,&b,&agents[i]));auto o=lifecycle_observation(rt.handle(),agents[i],1);native_agent_c::check(na_agent_observe(rt.handle(),agents[i],&o));auto a=lifecycle_request(rt.handle(),agents[i],NA_ADAPTER_EXECUTE,i+1).action;native_agent_c::check(na_action_submit(rt.handle(),agents[i],&a,&actions[i]));}
        saved_agent=agents[0];recovery.commit();require(recovery.info().generation==1);
        charge={sizeof(charge),0,1,1,0,2,900};recovery.charge(charge);const auto generation=recovery.info().generation;recovery.charge(charge);require(recovery.info().generation==generation&&recovery.info().model_requests_used==2);
        auto bad=charge;bad.cost_micro_cny=901;require(na_recovery_charge_budget(rt.handle(),host,&bad,&info)==NA_CONFLICT);
        bad={sizeof(bad),0,2,generation,0,2,0};require(na_recovery_charge_budget(rt.handle(),host,&bad,&info)==NA_CAPACITY_EXCEEDED);
        na_status thread_status=0;std::thread t([&]{thread_status=na_recovery_checkpoint(rt.handle(),host);});t.join();require(thread_status==NA_WRONG_THREAD);
        require(na_host_detach(rt.handle(),host)==NA_BUSY);
        auto d=recovery.prepare(actions[0],NA_ADAPTER_EXECUTE,now()+1000000000);na_command_reply reply{};native_agent_c::check(external.exchange(d.packet,reply));auto result=recovery.complete(d.lease,&reply);require(result.state==NA_SUCCEEDED&&external.effects()==1);recovery.checkpoint();recovery.close();
    }
    {
        native_agent_c::Runtime rt(4);auto config=lifecycle_config();na_handle host=0;native_agent_c::check(na_host_attach(rt.handle(),&config,&host));native_agent_c::Recovery recovery(rt.handle(),host,cfg);require(recovery.restore()==0);auto info=recovery.info();require(info.agents==2&&info.actions==2&&info.action_used==1&&info.model_requests_used==2&&info.cost_used_micro_cny==900&&info.restore_count==1);
        auto mapping=recovery.agent(0);require(mapping.saved_agent==saved_agent&&mapping.agent!=saved_agent);na_agent_info ai{};ai.struct_size=sizeof(ai);native_agent_c::check(na_agent_get_info(rt.handle(),mapping.agent,&ai));require(ai.identity.agent_id==saved_agent&&ai.observation_sequence==1&&ai.last_sampled_monotonic_ns==0);require(na_agent_get_info(rt.handle(),saved_agent,&ai)==NA_INVALID_HANDLE);
        na_action_info action{};action.struct_size=sizeof(action);native_agent_c::check(na_action_get(rt.handle(),recovery.action(0),&action));require(action.state==NA_SUCCEEDED);native_agent_c::check(na_action_get(rt.handle(),recovery.action(1),&action));require(action.state==NA_CANCELLED);
        na_dispatch d{};d.struct_size=sizeof(d);require(na_recovery_prepare(rt.handle(),host,recovery.action(0),NA_ADAPTER_EXECUTE,now()+1000000000,&d)==NA_CONFLICT);
        recovery.charge(charge);require(recovery.info().model_requests_used==2);
        auto o=lifecycle_observation(rt.handle(),mapping.agent,2);native_agent_c::check(na_agent_observe(rt.handle(),mapping.agent,&o));auto request=lifecycle_request(rt.handle(),mapping.agent,NA_ADAPTER_EXECUTE,3).action;na_handle a=0;native_agent_c::check(na_action_submit(rt.handle(),mapping.agent,&request,&a));d=recovery.prepare(a,NA_ADAPTER_EXECUTE,now()+1000000000);na_command_reply reply{};native_agent_c::check(external.exchange(d.packet,reply));require(na_recovery_complete(rt.handle(),host,d.lease,nullptr,&action)==NA_INTERNAL_ERROR&&action.state==NA_OUTCOME_UNKNOWN);recovery.close();
    }
    {
        native_agent_c::Runtime rt(4);auto config=lifecycle_config();na_handle host=0;native_agent_c::check(na_host_attach(rt.handle(),&config,&host));native_agent_c::Recovery recovery(rt.handle(),host,cfg);recovery.restore();require(recovery.info().action_used==2&&recovery.info().restore_count==2);
        na_handle unknown=0;for(unsigned i=0;i<recovery.info().actions;++i){na_action_info info{};info.struct_size=sizeof(info);native_agent_c::check(na_action_get(rt.handle(),recovery.action(i),&info));if(info.state==NA_OUTCOME_UNKNOWN)unknown=info.action;}require(unknown!=0);
        auto d=recovery.prepare(unknown,NA_ADAPTER_QUERY,now()+1000000000);na_command_reply reply{};native_agent_c::check(external.exchange(d.packet,reply));require(recovery.complete(d.lease,&reply).state==NA_SUCCEEDED&&external.effects()==2);
        auto mapping=recovery.agent(0);auto o=lifecycle_observation(rt.handle(),mapping.agent,3);native_agent_c::check(na_agent_observe(rt.handle(),mapping.agent,&o));auto request=lifecycle_request(rt.handle(),mapping.agent,NA_ADAPTER_EXECUTE,4).action;na_handle a=0;native_agent_c::check(na_action_submit(rt.handle(),mapping.agent,&request,&a));d={};d.struct_size=sizeof(d);require(na_recovery_prepare(rt.handle(),host,a,NA_ADAPTER_EXECUTE,now()+1000000000,&d)==NA_CAPACITY_EXCEEDED&&d.lease==0);recovery.checkpoint();
    }
#else
    na_recovery_config cfg{};require(na_recovery_open(0,0,&cfg)==NA_UNSUPPORTED);
#endif
    std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<"}\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}}
