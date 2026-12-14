#include "cooperation.hpp"
#include "lifecycle.hpp"
#include "memory.hpp"
#include "policy.hpp"
#include "action.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
using namespace native_agent_c;
namespace {
std::uint64_t now(){std::uint64_t n=0;check(na_monotonic_ns(&n));return n;}
void require(bool b){if(!b)throw std::runtime_error("cooperative host invariant");}
template<class T>T sized(){T t{};t.struct_size=sizeof(t);return t;}
na_host_config config(){
    auto h=sized<na_host_config>();h.entity_count=2;h.entities[0]={101,1};h.entities[1]={102,2};
    auto& m=h.manifest;m.struct_size=sizeof(m);m.schema_major=1;m.directions=2;m.features=NA_HOST_OBSERVE|NA_HOST_RESULTS|NA_HOST_LIFECYCLE;m.granted_permissions=3;m.transport_kind=1;m.observation_thread=1;m.host_id=71;m.instance_id=1;m.world_generation=1;m.max_observation_age_ns=60000000000ULL;m.coordinate_scale=1;
    std::strcpy(m.adapter_id,"cooperative_delivery");std::strcpy(m.game_build,"native-stateful-coop-v1");std::strcpy(m.host_protocol,"NAP1");std::strcpy(m.observe_command,"observe");std::strcpy(m.coordinate_frame,"non_spatial");
    m.mapping_count=1;auto& mapping=m.mappings[0];mapping.directions=2;std::strcpy(mapping.execute_command,"deliver");auto& c=mapping.capability;c.struct_size=sizeof(c);std::strcpy(c.name,"work.deliver");c.required_permissions=1;c.execution_thread=1;c.parameter_count=1;auto& p=c.parameters[0];std::strcpy(p.name,"job");p.kind=NA_INT;p.required=1;p.integer_min=0;p.integer_max=15;std::strcpy(mapping.argument_names[0],"job");
    m.observation_count=1;auto& o=m.observations[0];std::strcpy(o.source,"completed");std::strcpy(o.target,"completed");o.kind=NA_INT;o.permissions=1;o.required=1;m.requirement_count=1;std::strcpy(m.requirements[0].capability,c.name);m.requirements[0].directions=2;return h;
}
struct Run {
    Runtime rt{2};Lifecycle life{rt};Actions actions{rt};Policy policy{rt};Memory memory{rt};na_handle host=0,session=0;std::array<na_handle,2> agents{};
    std::array<bool,16> done{};std::array<std::uint64_t,2> requests{};std::array<na_observation,2> observations{};std::uint64_t board_version=0;unsigned complete=0,conflicts=0,message_peak=0,held_peak=0,deliveries=0;bool cooperative;
    explicit Run(bool coop):cooperative(coop){
        host=life.attach(config());session=life.session(host,{sizeof(na_session_config),2,3,0,7});
        for(unsigned i=0;i<2;++i)agents[i]=life.bind(session,{sizeof(na_agent_binding),3,101+i,1+i});
        if(coop){
            Cooperation::open(rt.handle(),host,{sizeof(na_coop_config),16,32,2,60000000000ULL});
            auto c=sized<na_memory_config>();c.max_entries=4;auto path=std::filesystem::absolute(std::filesystem::path("cooperation-demo-memory")/std::to_string(now())).u8string();std::strcpy(c.directory,path.c_str());memory.open(host,c);
            for(unsigned i=0;i<2;++i)memory.bind(agents[i],{sizeof(na_memory_identity),0,1,101+i});
        }
    }
    na_observation observe(unsigned i,unsigned round){
        auto o=sized<na_observation>();o.protocol={1,0,0,0};o.identity=life.agent_info(agents[i]).identity;o.sequence=round+1;o.permissions=1;o.sampled_monotonic_ns=now();o.state_count=1;std::strcpy(o.state[0].name,"completed");o.state[0].value.kind=NA_INT;o.state[0].value.integer=complete;life.observe(agents[i],o);return o;
    }
    na_coop_claim_view reserve(unsigned actor,unsigned kind,std::uint64_t key){
        auto query=na_coop_claim_query{sizeof(na_coop_claim_query),kind,key};auto view=sized<na_coop_claim_view>();auto rc=na_coop_inspect(rt.handle(),agents[actor],&query,&view);require(rc==NA_OK||rc==NA_NOT_FOUND);
        auto q=na_coop_claim_request{sizeof(na_coop_claim_request),kind,key,++requests[actor],view.version,60000000000ULL};return Cooperation::claim(rt.handle(),agents[actor],q);
    }
    void update(unsigned actor,const na_coop_claim_view& v,unsigned operation){Cooperation::update(rt.handle(),agents[actor],{sizeof(na_coop_change),v.kind,operation,0,v.key,v.version});}
    bool execute(unsigned actor,unsigned job,unsigned round,const na_coop_claim_view& task,const na_coop_claim_view& resource){
        auto g=sized<na_policy_graph>();g.version=1;g.node_count=1;auto& n=g.nodes[0];n.kind=NA_POLICY_ACTION;n.timeout_ns=1000000000;n.parameter_count=1;std::strcpy(n.key,"work.deliver");std::strcpy(n.parameters[0].name,"job");n.parameters[0].value.kind=NA_INT;n.parameters[0].value.integer=job;policy.load(agents[actor],g);
        auto state=policy.tick(agents[actor],observations[actor]);require(state.state==NA_POLICY_RUNNING&&state.token&&state.parameter_count==1);
        auto a=sized<na_action>();a.protocol={1,0,0,0};a.identity=observations[actor].identity;a.action_id=round+1;a.observation_sequence=observations[actor].sequence;a.valid_until_tick=UINT64_MAX;a.deadline_monotonic_ns=now()+1000000000;a.parameter_count=state.parameter_count;std::strcpy(a.capability,state.key);std::copy_n(state.parameters,state.parameter_count,a.parameters);
        const auto ticket=actions.submit(agents[actor],a);auto d=actions.prepare(ticket,NA_ADAPTER_EXECUTE,a.deadline_monotonic_ns);check(na_dispatch_check(rt.handle(),d.lease));require(d.packet.parameters[0].value.integer==job);
        if(cooperative){auto tq=na_coop_claim_query{sizeof(na_coop_claim_query),1,job+1};auto rq=na_coop_claim_query{sizeof(na_coop_claim_query),2,job+1};auto tv=Cooperation::inspect(rt.handle(),agents[actor],tq);auto rv=Cooperation::inspect(rt.handle(),agents[actor],rq);require(tv.owner==agents[actor]&&tv.version==task.version&&rv.owner==agents[actor]&&rv.version==resource.version);}
        const bool accepted=!done[job];if(accepted){done[job]=true;++complete;}else ++conflicts;++deliveries;
        auto reply=sized<na_command_reply>();reply.identity=d.packet.identity;reply.request_id=d.packet.request_id;reply.action_id=d.packet.action_id;reply.confirmed=1;reply.state=accepted?NA_SUCCEEDED:NA_FAILED;reply.sequence=round+1;na_action_info result{};check(actions.complete(d.lease,&reply,result));require(result.state==reply.state);actions.release(ticket);
        policy.resolve(agents[actor],state.token,accepted?NA_POLICY_SUCCEEDED:NA_POLICY_FAILED);policy.clear(agents[actor]);
        if(cooperative){
            require(accepted);update(actor,task,NA_COOP_COMPLETE);update(actor,resource,NA_COOP_RELEASE);
            auto u=sized<na_memory_update>();u.scope=NA_MEMORY_TEAM;u.expected_version=board_version;u.value_size=sizeof(complete);std::strcpy(u.key,"delivery.progress");std::memcpy(u.data,&complete,sizeof(complete));board_version=memory.put(agents[actor],u).version;
            auto q=sized<na_memory_query>();q.scope=NA_MEMORY_TEAM;std::strcpy(q.key,u.key);auto v=memory.get(agents[1-actor],q);unsigned shared=0;std::memcpy(&shared,v.data,sizeof(shared));require(shared==complete&&v.version==board_version);
        }
        return accepted;
    }
    void run(unsigned seed){
        std::array<unsigned,16> order{};std::iota(order.begin(),order.end(),0);std::mt19937 random(seed);std::shuffle(order.begin(),order.end(),random);
        for(unsigned round=0;round<8;++round){
            const auto start=now();for(unsigned i=0;i<2;++i)observations[i]=observe(i,round);
            std::array<unsigned,2> jobs{};std::array<na_coop_claim_view,2> tasks{},resources{};
            for(unsigned actor=0;actor<2;++actor){
                unsigned avoid_station=16;
                if(cooperative&&actor==1){auto q=na_coop_receive_query{sizeof(na_coop_receive_query),1,round};auto m=Cooperation::receive(rt.handle(),agents[1],q);require(m.message_id==round+1);avoid_station=m.data[0];}
                bool selected=false;
                for(auto candidate:order)if(!done[candidate]&&candidate!=avoid_station){
                    if(cooperative){auto query=na_coop_claim_query{sizeof(na_coop_claim_query),1,candidate+1};auto v=sized<na_coop_claim_view>();auto rc=na_coop_inspect(rt.handle(),agents[actor],&query,&v);if(rc==NA_OK&&v.state!=NA_COOP_AVAILABLE)continue;require(rc==NA_OK||rc==NA_NOT_FOUND);tasks[actor]=reserve(actor,1,candidate+1);resources[actor]=reserve(actor,2,candidate+1);}
                    jobs[actor]=candidate;selected=true;break;
                }
                require(selected);
                if(cooperative&&actor==0){auto q=sized<na_coop_message_request>();q.channel=1;q.message_id=round+1;q.target=agents[1];q.ttl_ns=60000000000ULL;q.data_size=1;q.data[0]=static_cast<std::uint8_t>(jobs[0]);Cooperation::send(rt.handle(),agents[0],q);}
            }
            if(cooperative){auto s=Cooperation::stats(rt.handle(),agents[0]);message_peak=std::max(message_peak,s.messages);held_peak=std::max(held_peak,s.held);}
            for(unsigned actor=0;actor<2;++actor){const auto begin=now();const bool accepted=execute(actor,jobs[actor],round,tasks[actor],resources[actor]);const auto end=now();std::cout<<"{\"type\":\"action\",\"seed\":"<<seed<<",\"cooperative\":"<<(cooperative?"true":"false")<<",\"round\":"<<round<<",\"actor\":"<<actor<<",\"job\":"<<jobs[actor]<<",\"accepted\":"<<(accepted?"true":"false")<<",\"host_completed\":"<<complete<<",\"action_ns\":"<<end-begin<<",\"event_to_confirmation_ns\":"<<end-start<<",\"task_token\":"<<tasks[actor].version<<",\"resource_token\":"<<resources[actor].version<<"}\n";}
        }
        require(deliveries==16&&complete==(cooperative?16u:8u));
        if(cooperative){memory.close(host);Cooperation::close(rt.handle(),host);}
        std::cout<<"{\"type\":\"summary\",\"seed\":"<<seed<<",\"cooperative\":"<<(cooperative?"true":"false")<<",\"completed\":"<<complete<<",\"conflicts\":"<<conflicts<<",\"actions\":"<<deliveries<<",\"message_peak\":"<<message_peak<<",\"held_peak\":"<<held_peak<<",\"discarded\":0,\"deadline_misses\":0,\"host\":\"native-stateful-coop-v1\"}\n";
    }
};
}
int main(int argc,char** argv){try{if(argc!=3)return 2;const unsigned seed=static_cast<unsigned>(std::stoul(argv[1]));const std::string mode=argv[2];if(seed<1||seed>32||(mode!="independent"&&mode!="cooperative"))return 2;Run run(mode=="cooperative");run.run(seed);return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
