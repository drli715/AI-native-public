#include <qa/windows_host.hpp>
#include <native_agent/lifecycle.hpp>
#include <native_agent/action.hpp>
#include <native_agent/policy.hpp>
#include <native_agent/cooperation.hpp>
#include <native_agent/memory.hpp>
#include <array>
#include <algorithm>
#include <iostream>
#include <memory>
using namespace native_agent_c;
namespace fs=std::filesystem;
namespace {
template<class T>T sized(){T v{};v.struct_size=sizeof(v);return v;}
void need(bool b,const char* message){if(!b)throw std::runtime_error(message);}
std::uint64_t clock_ns(){std::uint64_t n=0;check(na_monotonic_ns(&n));return n;}
std::string values(const na_observation& o){std::string s="[";for(unsigned i=0;i<8;++i){if(i)s+=',';s+=std::to_string(o.state[i].value.integer);}return s+"]";}
struct Task{std::string mode,policy;unsigned seed=0,budget=0,defect=0,direction=0;std::uint64_t digest=0;
    explicit Task(const fs::path& p){auto raw=qa::read(p);digest=qa::hash(raw);std::istringstream f(raw);std::string version;f>>version>>mode>>seed>>budget>>defect>>policy;need(bool(f),"task format");f>>std::ws;need(f.eof(),"task trailing data");need(version=="ORCHARD_TASK_V1"&&seed>=1&&seed<=8&&budget>=1&&budget<=128&&defect<=1&&(policy=="nearest"||policy=="farthest"),"task limits");if(mode=="qa")direction=1;else if(mode=="gamer")direction=2;else if(mode=="teammate")direction=4;else if(mode=="npc")direction=8;else throw std::runtime_error("task direction");need(!defect||mode=="qa","defect requires QA task");}
};
struct Private{std::uint32_t role=0,confirmed=0;};
struct Run{
    Task task;fs::path state,out;Runtime runtime{8};Lifecycle life{runtime};Actions actions{runtime};Policy policy{runtime};Memory memory{runtime};
    std::unique_ptr<qa::WindowsHost> pipe;na_handle host=0,session=0;std::array<na_handle,4> agents{};
    std::array<na_observation,4> obs{};std::array<Private,4> private_data{};std::array<std::uint64_t,4> versions{};
    std::array<na_coop_claim_view,4> held{};
    std::array<int,4> targets{};
    na_memory_config memory_config{};
    std::uint64_t serial=0,event_sequence=0;unsigned steps=0,findings=0,interruptions=0,claims=0,messages=0,late_commits=0;bool resumed=false;std::ofstream trace;
    Run(Task t,fs::path s,fs::path o):task(std::move(t)),state(std::move(s)),out(std::move(o)){}
    na_observation observe(unsigned i){
        auto q=sized<na_adapter_request>();q.operation=NA_ADAPTER_OBSERVE;q.direction=task.direction;q.request_id=++serial;q.deadline_monotonic_ns=clock_ns()+3000000000ULL;q.action.struct_size=sizeof(q.action);
        auto r=life.dispatch(agents[i],q,[&](const na_dispatch& d,na_command_reply& reply){
            reply=pipe->exchange(d.packet);
            if(!reply.transport_status){auto event=sized<na_host_event_data>();event.type=NA_HOST_FRAME;event.sequence=++event_sequence;event.world_generation=reply.identity.world_generation;event.host_tick=reply.host_tick;event.simulation_ns=reply.simulation_ns;life.event(host,event);}
            return reply.transport_status;
        });
        check(r.status);need(r.value.outcome_known&&r.value.state==NA_SUCCEEDED&&r.value.observation.state_count==8,"observation");
        // dispatch_end already commits a successfully mapped observation.
        obs[i]=r.value.observation;need(obs[i].state[6].value.integer==i,"actor routing");return obs[i];
    }
    void save_progress(){
        // Each private update is critical and confirmed separately. The fixed
        // 128-action budget bounds this journal; no per-action checkpoint I/O.
        const auto body=std::to_string(task.digest)+" "+std::to_string(steps)+" "+std::to_string(serial)+" "+std::to_string(findings)+"\n";
        qa::durable(state/"agent.save","ORCHARD_AGENT_1 "+std::to_string(qa::hash(body))+"\n"+body);
    }
    void put_private(unsigned i){
        auto u=sized<na_memory_update>();u.scope=NA_MEMORY_ACTOR;u.tier=NA_MEMORY_CRITICAL;u.expected_version=versions[i];u.value_size=sizeof(Private);std::strcpy(u.key,"role.progress");std::memcpy(u.data,&private_data[i],sizeof(Private));
        for(unsigned attempt=0;attempt<3;++attempt){
            auto receipt=sized<na_memory_receipt>();const auto status=na_memory_put(runtime.handle(),agents[i],&u,&receipt);
            if(status!=NA_PERSISTENCE_LATE){check(status);versions[i]=receipt.version;return;}
            ++late_commits;
            // Stop the unhealthy endpoint and reopen its actual journal. A late
            // in-flight flush finishes on close; an unconfirmed queued update
            // may be absent. Only a verified unchanged disk version permits a
            // CAS memory retry; no game action is replayed.
            memory.close(host);memory.open(host,memory_config);
            for(unsigned n=0;n<4;++n)memory.bind(agents[n],{sizeof(na_memory_identity),0,7000+task.direction*10+task.seed,101+n});
            auto q=sized<na_memory_query>();q.scope=NA_MEMORY_ACTOR;std::strcpy(q.key,u.key);auto value=sized<na_memory_value>();const auto found=na_memory_get(runtime.handle(),agents[i],&q,&value);
            if(found==NA_OK&&value.durable&&value.version==u.expected_version+1&&value.value_size==sizeof(Private)&&!std::memcmp(value.data,u.data,sizeof(Private))){versions[i]=value.version;return;}
            need((found==NA_NOT_FOUND&&!u.expected_version)||(found==NA_OK&&value.durable&&value.version==u.expected_version),"late transaction requires manual reconciliation");
        }
        throw std::runtime_error("memory persistence retry budget exhausted");
    }
    void open(const fs::path& executable,const fs::path& manifest,bool resume){
        resumed=resume;need(!fs::exists(out),"fresh output directory required");fs::create_directories(out);
        if(resume){
            const auto raw=qa::read(state/"agent.save");const auto end=raw.find('\n');need(end!=std::string::npos,"agent save header");std::istringstream header(raw.substr(0,end));std::string version;std::uint64_t sum=0;header>>version>>sum;const auto body=raw.substr(end+1);need(version=="ORCHARD_AGENT_1"&&sum==qa::hash(body),"agent save checksum");std::uint64_t digest=0;std::istringstream p(body);p>>digest>>steps>>serial>>findings;need(bool(p)&&digest==task.digest&&steps<=task.budget,"agent save task/budget");
        }else{need(!fs::exists(state),"fresh state directory required");fs::create_directories(state);}
        std::vector<std::wstring> args={L"--manifest",fs::absolute(manifest).wstring(),L"--save",fs::absolute(state/"world.save").wstring(),L"--seed",std::to_wstring(task.seed),L"--defect",std::to_wstring(task.defect)};if(resume)args.push_back(L"--resume");
        pipe=std::make_unique<qa::WindowsHost>(executable,args,out/"host");auto m=pipe->discover();auto report=sized<na_adapter_report>();check(na_adapter_preflight(&m,task.direction,&report));need(report.ready,"direction preflight");
        auto config=sized<na_host_config>();config.manifest=m;config.entity_count=4;for(unsigned i=0;i<4;++i)config.entities[i]={101+i,1};host=life.attach(config);
        const unsigned permissions=NA_PLAYER|NA_TEAM|(task.direction==1?unsigned(NA_QA):0u);
        session=life.session(host,{sizeof(na_session_config),task.direction,permissions,0,7});
        for(unsigned i=0;i<4;++i)agents[i]=life.bind(session,{sizeof(na_agent_binding),permissions,101+i,1});
        for(unsigned i=0;i<4;++i)observe(i);
        need(obs[0].state[7].value.integer==steps,"world and budget mismatch; reconcile instead of replay");
        memory_config=sized<na_memory_config>();memory_config.max_entries=16;const auto path=fs::absolute(state/"memory").u8string();need(path.size()<sizeof(memory_config.directory),"memory path");std::strcpy(memory_config.directory,path.c_str());memory.open(host,memory_config);
        unsigned sum=0;
        for(unsigned i=0;i<4;++i){memory.bind(agents[i],{sizeof(na_memory_identity),0,7000+task.direction*10+task.seed,101+i});private_data[i].role=i+1;
            if(resume){auto q=sized<na_memory_query>();q.scope=NA_MEMORY_ACTOR;std::strcpy(q.key,"role.progress");auto value=memory.get(agents[i],q);need(value.value_size==sizeof(Private)&&value.durable,"private memory format/durability");std::memcpy(&private_data[i],value.data,sizeof(Private));need(private_data[i].role==i+1,"private role isolation");versions[i]=value.version;sum+=private_data[i].confirmed;}
            else put_private(i);
        }need(!resume||sum==steps,"memory and budget mismatch; reconcile required");
        if(task.direction==4){
            Cooperation::open(runtime.handle(),host,{sizeof(na_coop_config),16,16,4,60000000000ULL});
            auto g=sized<na_policy_graph>();g.version=1;g.node_count=1;g.nodes[0].kind=NA_POLICY_ACTION;g.nodes[0].timeout_ns=1000000000;std::strcpy(g.nodes[0].key,"orchard.act");policy.load(agents[1],g);auto pending=policy.tick(agents[1],obs[1]);need(pending.token!=0,"replaceable intention");policy.interrupt(agents[1]);policy.resolve(agents[1],pending.token,NA_POLICY_INTERRUPTED);policy.clear(agents[1]);++interruptions;
        }
        trace.open(out/"trace.jsonl",std::ios::binary);need(bool(trace),"trace open");save_progress();
    }
    int choose_target(unsigned i,int available,int pos){
        int target=0,best=task.policy=="nearest"?100:-1;
        for(int p=1;p<=4;++p)if(available&(1<<p)){
            if((task.direction==4||task.direction==8)&&((p-1)%2)!=int(i))continue;
            int distance=std::abs(pos-p);if((task.policy=="nearest"&&distance<best)||(task.policy=="farthest"&&distance>best)){target=p;best=distance;}
        }return target;
    }
    void reserve(unsigned i,int target){
        if(task.direction!=4||held[i].key)return;
        na_coop_claim_query q{sizeof(q),NA_COOP_RESOURCE,static_cast<std::uint64_t>(target)};auto v=sized<na_coop_claim_view>();auto rc=na_coop_inspect(runtime.handle(),agents[i],&q,&v);need(rc==NA_OK||rc==NA_NOT_FOUND,"claim inspect");
        held[i]=Cooperation::claim(runtime.handle(),agents[i],{sizeof(na_coop_claim_request),NA_COOP_RESOURCE,static_cast<std::uint64_t>(target),++serial,v.version,60000000000ULL});++claims;
        auto msg=sized<na_coop_message_request>();msg.channel=1;msg.data_size=1;msg.message_id=serial;msg.target=agents[1-i];msg.ttl_ns=60000000000ULL;msg.data[0]=static_cast<std::uint8_t>(target);auto sent=Cooperation::send(runtime.handle(),agents[i],msg);auto got=Cooperation::receive(runtime.handle(),agents[1-i],{sizeof(na_coop_receive_query),1,sent.sequence-1});need(got.data[0]==target,"teammate intent");++messages;
    }
    bool perform(unsigned i){
        auto before=observe(i);const int pos=int(before.state[0].value.integer),cargo=int(before.state[1].value.integer),available=int(before.state[2].value.integer),services=int(before.state[5].value.integer);
        int kind=0,step=0;
        if(i>=2){const int destination=i==2?2:4,bit=i==2?1:2;if(services&bit)return false;if(pos==destination)kind=i==2?3:4;else step=pos<destination?1:-1;}
        else if(cargo){reserve(i,cargo);if(!pos)kind=2;else step=-1;}
        else{if(!targets[i]||!(available&(1<<targets[i])))targets[i]=choose_target(i,available,pos);const int target=targets[i];if(!target)return false;reserve(i,target);if(pos==target)kind=1;else step=pos<target?1:-1;}
        auto graph=sized<na_policy_graph>();graph.version=1;graph.node_count=1;auto& node=graph.nodes[0];node.kind=NA_POLICY_ACTION;node.timeout_ns=2000000000ULL;std::strcpy(node.key,"orchard.act");node.parameter_count=2;std::strcpy(node.parameters[0].name,"kind");node.parameters[0].value.kind=NA_INT;node.parameters[0].value.integer=kind;std::strcpy(node.parameters[1].name,"step");node.parameters[1].value.kind=NA_INT;node.parameters[1].value.integer=step;
        policy.load(agents[i],graph);auto instruction=policy.tick(agents[i],before);need(instruction.state==NA_POLICY_RUNNING&&instruction.token,"local policy action");
        auto action=sized<na_action>();action.protocol={1,0,0,0};action.identity=life.agent_info(agents[i]).identity;action.action_id=++serial;action.observation_sequence=before.sequence;action.deadline_monotonic_ns=clock_ns()+3000000000ULL;action.valid_until_tick=UINT64_MAX;std::strcpy(action.capability,instruction.key);action.parameter_count=instruction.parameter_count;std::copy_n(instruction.parameters,instruction.parameter_count,action.parameters);
        auto ticket=actions.submit(agents[i],action);auto dispatch=actions.prepare(ticket,NA_ADAPTER_EXECUTE,action.deadline_monotonic_ns);check(na_dispatch_check(runtime.handle(),dispatch.lease));auto reply=pipe->exchange(dispatch.packet);na_action_info result{};check(actions.complete(dispatch.lease,&reply,result));need(result.state==NA_SUCCEEDED,"game refused effect");actions.release(ticket);policy.resolve(agents[i],instruction.token,NA_POLICY_SUCCEEDED);policy.clear(agents[i]);
        ++steps;++private_data[i].confirmed;put_private(i);auto after=observe(i);
        bool found=kind==2&&after.state[4].value.integer-before.state[4].value.integer!=10;if(found)++findings;
        trace<<"{\"actor\":"<<i<<",\"kind\":"<<kind<<",\"step\":"<<step<<",\"action_id\":"<<action.action_id<<",\"total_actions\":"<<steps<<",\"before\":"<<values(before)<<",\"after\":"<<values(after)<<",\"finding\":"<<(found?"true":"false")<<"}\n";trace.flush();
        if(task.direction==4&&kind==2){need(held[i].key!=0,"delivery claim");Cooperation::update(runtime.handle(),agents[i],{sizeof(na_coop_change),NA_COOP_RESOURCE,NA_COOP_RELEASE,0,held[i].key,held[i].version});held[i]={};}
        save_progress();return true;
    }
    void run(unsigned pause_after){
        const unsigned began=steps;bool completed=false;
        while(steps<task.budget){
            auto world=observe(0);completed=world.state[3].value.integer==4&&(task.direction!=8||world.state[5].value.integer==3);if(completed)break;
            bool progress=false;const unsigned members=task.direction==8?4:task.direction==4?2:1;
            for(unsigned i=0;i<members&&steps<task.budget;++i){progress=perform(i)||progress;if(pause_after&&steps-began>=pause_after)break;}
            need(progress,"no legal progress");if(pause_after&&steps-began>=pause_after)break;
        }
        auto world=observe(0);completed=world.state[3].value.integer==4&&(task.direction!=8||world.state[5].value.integer==3);
        const bool paused=!completed&&pause_after&&steps-began>=pause_after;
        need(paused||completed,"task action budget exceeded");
        if(completed)need(task.direction!=1||((findings>0)==(task.defect!=0)),"QA result mismatch");
        auto stats=memory.stats(host);need(stats.entries==4,"bounded private memory");save_progress();
        std::ostringstream report;report<<"{\"status\":\"passed\",\"mode\":"<<qa::quote(task.mode)<<",\"seed\":"<<task.seed<<",\"resumed\":"<<(resumed?"true":"false")<<",\"paused\":"<<(paused?"true":"false")<<",\"completed\":"<<(completed?"true":"false")<<",\"total_actions\":"<<steps<<",\"phase_actions\":"<<steps-began<<",\"remaining_budget\":"<<task.budget-steps<<",\"delivered\":"<<world.state[3].value.integer<<",\"score\":"<<world.state[4].value.integer<<",\"services\":"<<world.state[5].value.integer<<",\"findings\":"<<findings<<",\"claims\":"<<claims<<",\"messages\":"<<messages<<",\"interruptions\":"<<interruptions<<",\"memory_entries\":"<<stats.entries<<",\"private_progress\":[";
        for(unsigned i=0;i<4;++i){if(i)report<<',';report<<"{\"role\":"<<private_data[i].role<<",\"confirmed\":"<<private_data[i].confirmed<<"}";}report<<"],\"late_persistence_acks\":"<<late_commits<<",\"core\":\"0.17.0\",\"python_required\":false,\"model_requests\":0}\n";
        qa::write(out/"report.json",report.str());std::cout<<report.str();
        trace.close();memory.close(host);if(task.direction==4)Cooperation::close(runtime.handle(),host);life.close_session(session);life.detach(host);runtime.close();pipe.reset();
    }
};
}
int main(int argc,char** argv){try{
    fs::path task,host,manifest,state,out;bool resume=false;unsigned pause=0;
    for(int i=1;i<argc;++i){const std::string a=argv[i];if(a=="--task"&&i+1<argc)task=fs::u8path(argv[++i]);else if(a=="--host"&&i+1<argc)host=fs::u8path(argv[++i]);else if(a=="--manifest"&&i+1<argc)manifest=fs::u8path(argv[++i]);else if(a=="--state"&&i+1<argc)state=fs::u8path(argv[++i]);else if(a=="--out"&&i+1<argc)out=fs::u8path(argv[++i]);else if(a=="--resume")resume=true;else if(a=="--pause-after"&&i+1<argc)pause=std::stoul(argv[++i]);else throw std::runtime_error("unknown argument");}
    need(!task.empty()&&!host.empty()&&!manifest.empty()&&!state.empty()&&!out.empty(),"required --task --host --manifest --state --out");
    auto* runner=new Run(Task(task),state,out);runner->open(host,manifest,resume);runner->run(pause);delete runner;return 0;
}catch(const std::exception& e){std::cerr<<"orchard agent: "<<e.what()<<'\n';TerminateProcess(GetCurrentProcess(),1);return 1;}}
