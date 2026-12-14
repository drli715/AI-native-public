#include "lifecycle_fixture.hpp"
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>
using native_agent_c::check;
using native_agent_c::Lifecycle;
using native_agent_c::Runtime;
int checks=0;
void expect(bool value) { ++checks; if(!value) throw std::runtime_error("lifecycle check "+std::to_string(checks)+" failed"); }
na_session_config session_config() { return {sizeof(na_session_config),NA_GAMER_DIRECTION,NA_PLAYER,0,1}; }
na_agent_binding binding(std::uint64_t id=101,std::uint64_t generation=1) { return {sizeof(na_agent_binding),NA_PLAYER,id,generation}; }
int main() {
    try {
        Runtime runtime(8); Lifecycle life(runtime); AdapterFixture game(3);
        auto config=lifecycle_config(); auto host=life.attach(config); auto session=life.session(host,session_config()); auto agent=life.bind(session,binding());
        auto exchange=[&](const na_dispatch& d,na_command_reply& reply) { return game.exchange(d.packet,reply); };
        expect(game.value()==41 && game.effects()==0);
        na_handle unused=0; expect(na_host_attach(runtime.handle(),&config,&unused)==NA_CONFLICT && !unused);
        auto bind=binding(); expect(na_agent_bind(runtime.handle(),session,&bind,&unused)==NA_CONFLICT && !unused);
        expect(na_agent_release(runtime.handle(),agent)==NA_INVALID_HANDLE);
        std::vector<na_handle> reservations; for(int i=0;i<7;++i) reservations.push_back(runtime.reserve());
        auto peer=binding(102,2); expect(na_agent_bind(runtime.handle(),session,&peer,&unused)==NA_CAPACITY_EXCEEDED);
        for(auto slot:reservations) runtime.release(slot);
        auto observed=life.dispatch(agent,lifecycle_request(runtime.handle(),agent,NA_ADAPTER_OBSERVE,1),exchange);
        expect(observed.status==NA_OK && observed.value.observation.state[0].value.integer==41 && life.agent_info(agent).observation_sequence==1);
        std::promise<bool> ready; auto ready_future=ready.get_future(); std::promise<void> start; auto start_future=start.get_future();
        auto other=std::async(std::launch::async,[&] {
            bool announced=false;
            try {
                Lifecycle separate(runtime); AdapterFixture second(13,11,12,141); auto cfg=lifecycle_config(11,12,13);
                auto h=separate.attach(cfg); auto s=separate.session(h,session_config()); auto a=separate.bind(s,binding());
                auto transport=[&](const na_dispatch& d,na_command_reply& reply) { return second.exchange(d.packet,reply); };
                auto first=separate.dispatch(a,lifecycle_request(runtime.handle(),a,NA_ADAPTER_OBSERVE,1000),transport);
                ready.set_value(first.status==0 && second.value()==141); announced=true;
                if(start_future.wait_for(std::chrono::seconds(2))!=std::future_status::ready) return false;
                auto changed=separate.dispatch(a,lifecycle_request(runtime.handle(),a,NA_ADAPTER_EXECUTE,1001),transport);
                const bool correct=changed.status==0 && second.value()==142 && second.effects()==1;
                separate.close_session(s); separate.detach(h); return correct;
            } catch(...) { if(!announced) ready.set_value(false); return false; }
        });
        expect(ready_future.wait_for(std::chrono::seconds(2))==std::future_status::ready && ready_future.get());
        auto changed=life.dispatch(agent,lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,2),[&](const na_dispatch& d,na_command_reply& reply) {
            start.set_value();
            expect(other.wait_for(std::chrono::seconds(2))==std::future_status::ready);
            return game.exchange(d.packet,reply);
        });
        expect(changed.status==NA_OK && game.value()==42 && other.get());
        std::cout<<"two independent owners: host A 41->42 while host B 141->142 inside A's active dispatch\n";
        auto probe=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_OBSERVE,3);
        std::atomic<int> failures{0},callbacks{0}; std::vector<std::thread> workers;
        for(int t=0;t<8;++t) workers.emplace_back([&] {
            for(int i=0;i<100;++i) {
                na_host_info hi{}; hi.struct_size=sizeof(hi); na_agent_info ai{}; ai.struct_size=sizeof(ai);
                if(na_host_get_info(runtime.handle(),host,&hi)!=NA_OK || hi.owner_thread || na_agent_get_info(runtime.handle(),agent,&ai)!=NA_OK || ai.owner_thread) ++failures;
                auto denied=life.dispatch(agent,probe,[&](const auto&,auto&)->na_status { ++callbacks; return NA_OK; });
                if(denied.status!=NA_WRONG_THREAD) ++failures;
                auto e=lifecycle_event(NA_HOST_PAUSE,999,3);
                if(na_host_event(runtime.handle(),host,&e)!=NA_WRONG_THREAD || na_agent_unbind(runtime.handle(),agent)!=NA_WRONG_THREAD || na_host_detach(runtime.handle(),host)!=NA_WRONG_THREAD) ++failures;
            }
        });
        for(auto& worker:workers) worker.join();
        expect(!failures && !callbacks);
        std::cout<<"8x100 worker metadata/dispatch/event/teardown checks: failures="<<failures<<" engine callbacks="<<callbacks<<'\n';
        na_dispatch pending{}; pending.struct_size=sizeof(pending); check(na_dispatch_begin(runtime.handle(),agent,&probe,&pending));
        auto blocked=std::async(std::launch::async,[&] {
            na_adapter_response out{}; out.struct_size=sizeof(out);
            return na_runtime_destroy(runtime.handle())==NA_BUSY && na_dispatch_check(runtime.handle(),pending.lease)==NA_WRONG_THREAD && na_dispatch_end(runtime.handle(),pending.lease,nullptr,&out)==NA_WRONG_THREAD;
        });
        expect(blocked.get() && life.host_info(host).active_dispatches==1);
        na_adapter_response out{}; out.struct_size=sizeof(out); expect(na_dispatch_end(runtime.handle(),pending.lease,nullptr,&out)==NA_INTERNAL_ERROR && out.state==NA_OUTCOME_UNKNOWN);
        check(na_dispatch_begin(runtime.handle(),agent,&probe,&pending)); life.close_session(session);
        expect(na_dispatch_check(runtime.handle(),pending.lease)==NA_INVALID_HANDLE && na_runtime_destroy(runtime.handle())==NA_BUSY);
        expect(na_dispatch_end(runtime.handle(),pending.lease,nullptr,&out)==NA_INVALID_HANDLE && !life.host_info(host).active_dispatches);
        na_agent_info stale{}; stale.struct_size=sizeof(stale); expect(na_agent_get_info(runtime.handle(),agent,&stale)==NA_INVALID_HANDLE);
        const auto old_agent=agent; session=life.session(host,session_config()); agent=life.bind(session,binding()); expect(agent!=old_agent && game.value()==42);
        expect(life.dispatch(agent,lifecycle_request(runtime.handle(),agent,NA_ADAPTER_OBSERVE,4),exchange).status==NA_OK);
        std::uint64_t sequence=0;
        auto emit=[&](std::uint32_t type,std::uint64_t world,std::uint64_t id=0,std::uint64_t generation=0) { auto e=lifecycle_event(type,++sequence,world); e.entity_id=id; e.entity_generation=generation; life.event(host,e); return e; };
        auto reentrant=life.dispatch(agent,lifecycle_request(runtime.handle(),agent,NA_ADAPTER_OBSERVE,40),[&](const na_dispatch& d,na_command_reply& reply) {
            emit(NA_HOST_FRAME,3); return game.exchange(d.packet,reply);
        });
        expect(reentrant.status==NA_OK && life.host_info(host).last_event_sequence==1 && game.value()==42);
        auto plan=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,5); check(na_dispatch_begin(runtime.handle(),agent,&plan,&pending));
        emit(NA_HOST_PAUSE,3); expect(na_dispatch_check(runtime.handle(),pending.lease)==NA_PAUSED);
        const auto effects=game.effects(); expect(life.dispatch(agent,plan,exchange).status==NA_PAUSED && game.effects()==effects);
        expect(na_dispatch_end(runtime.handle(),pending.lease,nullptr,&out)==NA_INTERNAL_ERROR);
        emit(NA_HOST_RESUME,3);
        auto latest=lifecycle_observation(runtime.handle(),agent,10); life.observe(agent,latest);
        expect(na_agent_observe(runtime.handle(),agent,&latest)==NA_STALE_OBSERVATION);
        plan=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,6); plan.action.parameter_count=2; std::strcpy(plan.action.parameters[1].name,"target"); plan.action.parameters[1].value.kind=NA_ENTITY; plan.action.parameters[1].value.entity=102;
        expect(na_dispatch_begin(runtime.handle(),agent,&plan,&pending)==NA_INVALID_HANDLE);
        auto visible=lifecycle_observation(runtime.handle(),agent,11,102); life.observe(agent,visible); plan.action.observation_sequence=11;
        check(na_dispatch_begin(runtime.handle(),agent,&plan,&pending)); auto delayed=lifecycle_observation(runtime.handle(),agent,12,102);
        emit(NA_HOST_ENTITY_DESTROYED,3,102,2); expect(na_dispatch_check(runtime.handle(),pending.lease)==NA_INVALID_HANDLE);
        expect(na_dispatch_end(runtime.handle(),pending.lease,nullptr,&out)==NA_INVALID_HANDLE && out.state==NA_OUTCOME_UNKNOWN);
        emit(NA_HOST_ENTITY_ADDED,3,102,3);
        expect(na_agent_observe(runtime.handle(),agent,&delayed)==NA_STALE_OBSERVATION);
        expect(na_dispatch_begin(runtime.handle(),agent,&plan,&pending)==NA_INVALID_HANDLE);
        visible=lifecycle_observation(runtime.handle(),agent,12,102); life.observe(agent,visible); plan.action.observation_sequence=12;
        check(na_dispatch_begin(runtime.handle(),agent,&plan,&pending)); expect(na_dispatch_check(runtime.handle(),pending.lease)==NA_OK); expect(na_dispatch_end(runtime.handle(),pending.lease,nullptr,&out)==NA_INTERNAL_ERROR);
        auto bad=lifecycle_event(NA_HOST_ENTITY_DESTROYED,sequence+1,3); bad.entity_id=102; bad.entity_generation=2;
        expect(na_host_event(runtime.handle(),host,&bad)==NA_INVALID_HANDLE && life.host_info(host).last_event_sequence==sequence);
        auto frame=emit(NA_HOST_FRAME,3); expect(na_host_event(runtime.handle(),host,&frame)==NA_OK);
        frame.host_tick=1; expect(na_host_event(runtime.handle(),host,&frame)==NA_CONFLICT);
        frame.sequence=sequence-1; expect(na_host_event(runtime.handle(),host,&frame)==NA_STALE_OBSERVATION);
        plan=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,7); check(na_dispatch_begin(runtime.handle(),agent,&plan,&pending));
        latest=lifecycle_observation(runtime.handle(),agent,13); life.observe(agent,latest); expect(na_dispatch_check(runtime.handle(),pending.lease)==NA_STALE_OBSERVATION); expect(na_dispatch_end(runtime.handle(),pending.lease,nullptr,&out)==NA_INTERNAL_ERROR);
        plan=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,8); check(na_dispatch_begin(runtime.handle(),agent,&plan,&pending));
        game.world_generation(4); emit(NA_HOST_WORLD_CHANGED,4);
        expect(game.value()==42 && na_dispatch_check(runtime.handle(),pending.lease)==NA_STALE_WORLD);
        na_command_reply late{}; late.struct_size=sizeof(late); late.identity=pending.packet.identity; late.request_id=pending.packet.request_id; late.action_id=pending.packet.action_id; late.state=NA_SUCCEEDED; late.confirmed=1;
        expect(na_dispatch_end(runtime.handle(),pending.lease,&late,&out)==NA_STALE_WORLD && out.state==NA_OUTCOME_UNKNOWN);
        expect(na_agent_get_info(runtime.handle(),agent,&stale)==NA_INVALID_HANDLE && !life.host_info(host).entity_count);
        emit(NA_HOST_ENTITY_ADDED,4,101,1); session=life.session(host,session_config()); agent=life.bind(session,binding());
        expect(agent!=old_agent && life.dispatch(agent,lifecycle_request(runtime.handle(),agent,NA_ADAPTER_OBSERVE,9),exchange).status==NA_OK);
        expect(life.dispatch(agent,lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,10),exchange).status==NA_OK && game.value()==43);
        auto current=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_OBSERVE,11); check(na_dispatch_begin(runtime.handle(),agent,&current,&pending));
        emit(NA_HOST_DISCONNECTED,4); expect(na_dispatch_check(runtime.handle(),pending.lease)==NA_DISCONNECTED);
        expect(na_dispatch_end(runtime.handle(),pending.lease,nullptr,&out)==NA_DISCONNECTED && !life.host_info(host).connected);
        life.detach(host); na_host_info gone{}; gone.struct_size=sizeof(gone);
        expect(na_host_get_info(runtime.handle(),host,&gone)==NA_INVALID_HANDLE && game.value()==43);
        config.manifest.world_generation=4; auto reattached=life.attach(config); expect(reattached!=host); life.detach(reattached);
        {
            Runtime reuse(2); Lifecycle controller(reuse); auto cfg=lifecycle_config(); cfg.entity_count=1;
            auto h=controller.attach(cfg); auto s=controller.session(h,session_config()); auto a=controller.bind(s,binding());
            auto body=std::make_unique<AdapterFixture>(); int invoked=0;
            auto receiver=[&](const na_dispatch& d,na_command_reply& reply) { ++invoked; return body->exchange(d.packet,reply); };
            expect(controller.dispatch(a,lifecycle_request(reuse.handle(),a,NA_ADAPTER_OBSERVE,800),receiver).status==NA_OK);
            auto old_plan=lifecycle_request(reuse.handle(),a,NA_ADAPTER_EXECUTE,801); na_dispatch d{}; d.struct_size=sizeof(d); check(na_dispatch_begin(reuse.handle(),a,&old_plan,&d));
            body.reset(); auto dead=lifecycle_event(NA_HOST_ENTITY_DESTROYED,1,3); dead.entity_id=101; dead.entity_generation=1; controller.event(h,dead);
            expect(na_dispatch_check(reuse.handle(),d.lease)==NA_INVALID_HANDLE && na_dispatch_end(reuse.handle(),d.lease,nullptr,&out)==NA_INVALID_HANDLE);
            body=std::make_unique<AdapterFixture>(3,1,2,55); auto born=lifecycle_event(NA_HOST_ENTITY_ADDED,2,3); born.entity_id=101; born.entity_generation=2; controller.event(h,born);
            const auto before=invoked; expect(controller.dispatch(a,old_plan,receiver).status==NA_INVALID_HANDLE && invoked==before && body->value()==55);
            auto expired=binding(); expect(na_agent_bind(reuse.handle(),s,&expired,&unused)==NA_INVALID_HANDLE);
            auto fresh=controller.bind(s,binding(101,2)); expect(fresh!=a);
            auto seen=controller.dispatch(fresh,lifecycle_request(reuse.handle(),fresh,NA_ADAPTER_OBSERVE,802),receiver);
            expect(seen.status==NA_OK && seen.value.observation.state[0].value.integer==55);
            expect(controller.dispatch(fresh,lifecycle_request(reuse.handle(),fresh,NA_ADAPTER_EXECUTE,803),receiver).status==NA_OK && body->value()==56);
            controller.close_session(s); controller.detach(h); reuse.close();
        }
        {
            Runtime owner(2); Lifecycle controller(owner); AdapterFixture backend; auto c=lifecycle_config(); auto h=controller.attach(c); auto s=controller.session(h,session_config()); auto a=controller.bind(s,binding());
            std::unique_ptr<Runtime> moved;
            auto result=controller.dispatch(a,lifecycle_request(owner.handle(),a,NA_ADAPTER_OBSERVE,900),[&](const na_dispatch& data,na_command_reply& reply) {
                moved=std::make_unique<Runtime>(std::move(owner)); return backend.exchange(data.packet,reply);
            });
            expect(result.status==NA_OK && !owner.handle() && moved);
            Lifecycle transferred(*moved); expect(transferred.host_info(h).active_dispatches==0); moved->close();
        }
        Runtime bounded(2); Lifecycle limits(bounded); auto capacity_config=lifecycle_config(); capacity_config.entity_count=64;
        for(std::uint32_t i=0;i<64;++i) capacity_config.entities[i]={1000+i,i+1};
        std::vector<na_handle> hosts;
        for(std::uint64_t i=0;i<8;++i) { capacity_config.manifest.host_id=100+i; hosts.push_back(limits.attach(capacity_config)); }
        capacity_config.manifest.host_id=999; expect(na_host_attach(bounded.handle(),&capacity_config,&unused)==NA_CAPACITY_EXCEEDED);
        auto add=lifecycle_event(NA_HOST_ENTITY_ADDED,1,3); add.entity_id=9999; add.entity_generation=65;
        expect(na_host_event(bounded.handle(),hosts[0],&add)==NA_CAPACITY_EXCEEDED);
        auto destroy=lifecycle_event(NA_HOST_ENTITY_DESTROYED,1,3); destroy.entity_id=1000; destroy.entity_generation=1; limits.event(hosts[0],destroy); add.sequence=2; limits.event(hosts[0],add); expect(limits.host_info(hosts[0]).entity_count==64);
        std::vector<na_handle> sessions; for(int i=0;i<32;++i) sessions.push_back(limits.session(hosts[0],session_config()));
        auto sc=session_config(); expect(na_session_create(bounded.handle(),hosts[0],&sc,&unused)==NA_CAPACITY_EXCEEDED);
        auto first=limits.bind(sessions[0],binding(1001,2)); auto second=limits.bind(sessions[0],binding(1002,3));
        auto third=binding(1003,4); expect(na_agent_bind(bounded.handle(),sessions[0],&third,&unused)==NA_CAPACITY_EXCEEDED);
        auto observe_request=lifecycle_request(bounded.handle(),first,NA_ADAPTER_OBSERVE,500); std::vector<na_handle> tokens;
        for(std::uint64_t i=0;i<32;++i) { observe_request.request_id=500+i; na_dispatch d{}; d.struct_size=sizeof(d); check(na_dispatch_begin(bounded.handle(),first,&observe_request,&d)); tokens.push_back(d.lease); }
        na_dispatch full{}; full.struct_size=sizeof(full); expect(na_dispatch_begin(bounded.handle(),first,&observe_request,&full)==NA_CAPACITY_EXCEEDED);
        for(auto token:tokens) expect(na_dispatch_end(bounded.handle(),token,nullptr,&out)==NA_INTERNAL_ERROR);
        limits.unbind(second); limits.unbind(first); for(auto s:sessions) limits.close_session(s); for(auto h:hosts) limits.detach(h);
        bounded.close(); runtime.close();
        std::cout<<checks<<" lifecycle checks passed; two hosts, world/entity reuse, pause, ordering, visibility, owner threads and bounded leases\n";
        return 0;
    } catch(const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; }
}
