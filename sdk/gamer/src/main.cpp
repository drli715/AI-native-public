#include <gamer/windows_host.hpp>
#include "../../../adapters/gamer-2048/extension.hpp"
#include <future>
#include <map>
#include <set>
#include <iomanip>
#include <iostream>
#include <chrono>
using namespace gamer;
namespace {
unsigned number(const std::string& s,unsigned max=1000000) { if(s.empty()||s.find_first_not_of("0123456789")!=s.npos) throw std::runtime_error("unsigned integer required");const auto n=std::stoull(s);if(n>max) throw std::runtime_error("integer bound");return static_cast<unsigned>(n); }
struct Options {
    fs::path game="command-game.exe",manifest="adapter.namp",pack="mit2048-fixed.gac",out,config;
    std::string policy="greedy";unsigned jobs=1,stop=256,timeout=3000,cost=128,pause=0,pause_ms=100;
    int empty=100,gain=1;bool resume=false,preflight=false;std::string config_text;
};
std::vector<Task> tasks(const fs::path& path) {
    std::istringstream in(read(path));std::string line;std::getline(in,line);if(!line.empty()&&line.back()=='\r') line.pop_back();if(line!="GAC1") throw std::runtime_error("taskpack version");std::vector<Task> out;std::set<std::string> ids;
    while(std::getline(in,line)) {
        if(!line.empty()&&line.back()=='\r') line.pop_back();
        if(line.empty()) continue;
        std::istringstream row(line);Task t;std::string seed,target,max,extra;
        if(!std::getline(row,t.id,'\t')||!std::getline(row,seed,'\t')||!std::getline(row,t.goal,'\t')||!std::getline(row,target,'\t')||!std::getline(row,max,'\t')||std::getline(row,extra,'\t')) throw std::runtime_error("task row schema");
        t.seed=number(seed,2147483647);t.target=number(target,1000000);t.max_actions=number(max,120);
        if(t.id.empty()||t.id.size()>64||t.id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")!=t.id.npos||!ids.insert(t.id).second||!t.seed||!t.target||!t.max_actions||out.size()==256) throw std::runtime_error("task bounds or duplicate id");
        if(t.goal!="tile"&&t.goal!="score"&&t.goal!="survive") throw std::runtime_error("unsupported goal");
        out.push_back(t);
    }if(out.empty()) throw std::runtime_error("empty taskpack");return out;
}
struct Result {
    std::string id,policy,status="not_run",reason="pending",board="-";std::uint64_t instance=0,score=0,maximum=0,actions=0,requests=0,evaluations=0,wall_us=0,decision_ns=0;bool outcome_known=false;
};
std::string row(const Result& r) { std::ostringstream s;s<<r.id<<'\t'<<r.policy<<'\t'<<r.status<<'\t'<<r.reason<<'\t'<<r.board<<'\t'<<r.instance<<'\t'<<r.score<<'\t'<<r.maximum<<'\t'<<r.actions<<'\t'<<r.requests<<'\t'<<r.evaluations<<'\t'<<r.wall_us<<'\t'<<r.decision_ns<<'\t'<<r.outcome_known;return s.str(); }
Result unrow(const std::string& s) { Result r;unsigned known=0;std::istringstream in(s);if(!(in>>r.id>>r.policy>>r.status>>r.reason>>r.board>>r.instance>>r.score>>r.maximum>>r.actions>>r.requests>>r.evaluations>>r.wall_us>>r.decision_ns>>known)||known>1) throw std::runtime_error("checkpoint row");std::string extra;if(in>>extra) throw std::runtime_error("checkpoint extra columns");r.outcome_known=known;return r; }
std::string json(const Result& r) {
    std::ostringstream s;s<<"{\"id\":"<<quote(r.id)<<",\"policy\":"<<quote(r.policy)<<",\"status\":"<<quote(r.status)<<",\"reason\":"<<quote(r.reason)<<",\"instance_id\":"<<r.instance<<",\"score\":"<<r.score<<",\"maximum\":"<<r.maximum<<",\"board\":"<<quote(r.board)<<",\"actions\":"<<r.actions<<",\"requests\":"<<r.requests<<",\"evaluations\":"<<r.evaluations<<",\"wall_us\":"<<r.wall_us<<",\"decision_ns\":"<<r.decision_ns<<",\"outcome_known\":"<<(r.outcome_known?"true":"false")<<",\"model_calls\":0,\"model_tokens\":0,\"model_fee\":0}";return s.str();
}
std::vector<std::wstring> args(const Options& o,const Task& t) { return {L"--manifest",fs::absolute(o.manifest).wstring(),L"--seed",std::to_wstring(t.seed)}; }
Result play(const Options& o,const Task& t,const std::string& policy) {
    Result r;r.id=t.id;r.policy=policy;r.status="error";r.reason="host_error";const auto start=std::chrono::steady_clock::now();
    const auto dir=o.out/"cases"/t.id/policy;fs::create_directories(dir);std::ofstream trace(dir/"trace.jsonl",std::ios::binary);
    try {
        WindowsHost host(o.game,args(o,t),dir);auto m=host.discover();r.instance=m.instance_id;host.request_timeout(o.timeout);
        na_adapter_report gaps{};gaps.struct_size=sizeof(gaps);native_agent_c::check(na_adapter_preflight(&m,NA_GAMER_DIRECTION,&gaps));
        // This deployment deliberately accepts only the player-only mapped host.
        if(m.granted_permissions!=NA_PLAYER||m.mapping_count!=1||m.observation_count!=6) throw std::runtime_error("player manifest scope");
        na_validation_context c{};c.struct_size=sizeof(c);c.identity={m.host_id,m.instance_id,m.world_generation,1,1};c.granted_permissions=NA_PLAYER;c.agent_alive=1;std::uint64_t serial=0;
        auto transact=[&](unsigned op,unsigned direction) {
            na_monotonic_ns(&c.now_monotonic_ns);na_adapter_request req{};req.struct_size=sizeof(req);req.operation=op;req.direction=NA_GAMER_DIRECTION;req.request_id=++serial;req.deadline_monotonic_ns=c.now_monotonic_ns+static_cast<std::uint64_t>(o.timeout)*1000000;
            auto& a=req.action;a.struct_size=sizeof(a);a.protocol={1,0,0,0};a.identity=c.identity;a.action_id=serial;a.observation_sequence=c.observation_sequence;a.valid_until_tick=~std::uint64_t{};a.deadline_monotonic_ns=req.deadline_monotonic_ns;std::strcpy(a.capability,m.mappings[0].capability.name);
            if(op==NA_ADAPTER_EXECUTE) { a.parameter_count=1;std::strcpy(a.parameters[0].name,m.mappings[0].capability.parameters[0].name);a.parameters[0].value.kind=NA_INT;a.parameters[0].value.integer=direction; }
            na_command_packet p{};p.struct_size=sizeof(p);native_agent_c::check(na_adapter_prepare(&m,&req,&c,&p));++r.requests;auto reply=host.exchange(p);
            na_monotonic_ns(&c.now_monotonic_ns);na_adapter_response response{};response.struct_size=sizeof(response);native_agent_c::check(na_adapter_complete(&m,&p,&reply,&c,&response));
            if(!response.outcome_known||response.state!=NA_SUCCEEDED) throw std::runtime_error("unconfirmed action");
            if(op==NA_ADAPTER_OBSERVE) c.observation_sequence=response.observation.sequence;
            return response;
        };
        gamer2048::Extension ext;gamer2048::Greedy greedy(o.empty,o.gain);gamer2048::FirstLegal first;const Strategy& strategy=policy=="first"?static_cast<const Strategy&>(first):static_cast<const Strategy&>(greedy);
        auto v=ext.observe(transact(NA_ADAPTER_OBSERVE,0).observation);r.outcome_known=true;
        auto event=[&](const char* name,int action=-1) { trace<<"{\"event\":"<<quote(name)<<",\"instance_id\":"<<r.instance<<",\"moves\":"<<v.moves<<",\"score\":"<<v.score<<",\"board\":"<<quote(gamer2048::board_text(v.board))<<",\"action\":"<<action<<",\"request_id\":"<<serial<<",\"world_generation\":"<<m.world_generation<<",\"observation_sequence\":"<<c.observation_sequence<<",\"permissions\":1,\"goal\":"<<quote(t.goal)<<",\"target\":"<<t.target<<",\"remaining_actions\":"<<t.max_actions-r.actions<<"}\n";trace.flush(); };
        event("attached");
        for(;;) {
            r.score=v.score;r.maximum=v.maximum;r.board=gamer2048::board_text(v.board);
            if(ext.completed(t,v)) { r.status="succeeded";r.reason="goal_confirmed";break; }
            if(r.actions>=t.max_actions||r.actions>=o.cost) { r.status="failed";r.reason="action_budget";break; }
            if(!v.legal) { r.status="failed";r.reason="game_over";break; }
            if(o.pause&&r.actions==o.pause) {
                const auto before=v;event("stopped");Sleep(o.pause_ms);v=ext.observe(transact(NA_ADAPTER_OBSERVE,0).observation);
                if(v.board!=before.board||v.score!=before.score||v.moves!=before.moves) throw std::runtime_error("live state changed while stopped");
                event("resumed");
            }
            const auto begin=std::chrono::steady_clock::now();const auto d=strategy.choose(v);r.decision_ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();r.evaluations+=d.evaluations;
            if(d.action>3||!(v.legal&(1u<<d.action))) throw std::runtime_error("illegal policy decision");
            const auto before=v;r.outcome_known=false;transact(NA_ADAPTER_EXECUTE,d.action);++r.actions;v=ext.observe(transact(NA_ADAPTER_OBSERVE,0).observation);r.outcome_known=true;
            if(!ext.transition(before,d.action,v)) throw std::runtime_error("host transition inconsistent with player observations");
            event("confirmed",static_cast<int>(d.action));
        }event("finished");
    } catch(const Timeout&) { r.status="timeout";r.reason="outcome_unknown";r.outcome_known=false; }
      catch(const std::exception& e) { r.status="error";r.reason="host_or_policy_error";r.outcome_known=false;write(dir/"error.txt",e.what()); }
    r.wall_us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();write(dir/"result.json",json(r)+"\n");return r;
}
using Results=std::map<std::string,Result>;
std::string key(const std::string& id,const std::string& p) { return id+":"+p; }
void checkpoint(const Options& o,std::uint64_t binding,const Results& rows) { std::string data="GAJ1 "+std::to_string(binding)+"\n";for(const auto& entry:rows) data+=row(entry.second)+"\n";durable(o.out/"checkpoint.gaj",std::to_string(hash(data))+"\n"+data); }
void report(const Options& o,const std::vector<Task>& ts,const std::vector<std::string>& policies,const Results& rows,const std::string& state,unsigned reused) {
    std::ostringstream s;s<<"{\"schema\":\"GamerReport1\",\"kit\":\"0.22.0\",\"status\":"<<quote(state)<<",\"task_count\":"<<ts.size()<<",\"reused_pairs\":"<<reused<<",\"policies\":[";
    for(unsigned p=0;p<policies.size();++p) {
        if(p) s<<',';
        unsigned successes=0;std::uint64_t actions=0,requests=0,wall=0,decisions=0,evals=0;std::map<std::string,unsigned> counts;
        for(const auto& t:ts) { auto it=rows.find(key(t.id,policies[p]));Result r;if(it!=rows.end()) r=it->second;counts[r.status]++;successes+=r.status=="succeeded";actions+=r.actions;requests+=r.requests;wall+=r.wall_us;decisions+=r.decision_ns;evals+=r.evaluations; }
        s<<"{\"name\":"<<quote(policies[p])<<",\"denominator\":"<<ts.size()<<",\"successes\":"<<successes<<",\"success_rate\":"<<std::setprecision(12)<<double(successes)/ts.size()<<",\"actions\":"<<actions<<",\"requests\":"<<requests<<",\"evaluations\":"<<evals<<",\"wall_us\":"<<wall<<",\"decision_ns\":"<<decisions<<",\"model_calls\":0,\"model_tokens\":0,\"model_fee\":0,\"counts\":{";bool comma=false;for(const auto& c:counts) { if(comma) s<<',';comma=true;s<<quote(c.first)<<':'<<c.second; }s<<"}}";
    }s<<"],\"cases\":[";bool comma=false;
    std::ostringstream csv;csv<<"id,policy,status,reason,score,maximum,actions,requests,evaluations,wall_us,decision_ns,model_calls,model_tokens,model_fee\n";
    std::ostringstream md;md<<"# Gamer paired report\n\nTask denominator per policy: "<<ts.size()<<". State: "<<state<<". Wall time includes native process startup/drain and pipe transport.\n\n|Task|Policy|Result|Score|Actions|Wall us|\n|---|---|---|---|---|---|\n";
    for(const auto& t:ts) for(const auto& p:policies) { Result r;r.id=t.id;r.policy=p;auto it=rows.find(key(t.id,p));if(it!=rows.end()) r=it->second;if(comma) s<<',';comma=true;s<<json(r);csv<<r.id<<','<<p<<','<<r.status<<','<<r.reason<<','<<r.score<<','<<r.maximum<<','<<r.actions<<','<<r.requests<<','<<r.evaluations<<','<<r.wall_us<<','<<r.decision_ns<<",0,0,0\n";md<<'|'<<r.id<<'|'<<p<<'|'<<r.status<<'|'<<r.score<<'|'<<r.actions<<'|'<<r.wall_us<<"|\n"; }
    s<<"],\"replay\":\"observational only; game seed restarts are new episodes; no deterministic wall-time claim\"}\n";write(o.out/"report.json",s.str());write(o.out/"scores.csv",csv.str());write(o.out/"report.md",md.str());
}
int execute(const Options& o) {
    const auto ts=tasks(o.pack);const std::vector<std::string> policies=o.policy=="paired"?std::vector<std::string>{"greedy","first"}:std::vector<std::string>{o.policy};
    const auto binding=hash(read(o.game)+read(o.manifest)+read(o.pack)+o.policy+o.config_text+std::to_string(o.cost)+":"+std::to_string(o.timeout)+":"+std::to_string(o.pause)+":"+std::to_string(o.pause_ms));
    Results rows;unsigned reused=0;fs::create_directories(o.out);
    if(o.resume) {
        std::istringstream saved(read(o.out/"checkpoint.gaj"));std::string checksum,data,line;std::getline(saved,checksum);data.assign(std::istreambuf_iterator<char>(saved),{});if(std::to_string(hash(data))!=checksum) throw std::runtime_error("checkpoint checksum");
        std::istringstream in(data);std::getline(in,line);if(line!="GAJ1 "+std::to_string(binding)) throw std::runtime_error("checkpoint configuration or host changed");
        std::set<std::string> allowed;for(const auto& t:ts) for(const auto& p:policies) allowed.insert(key(t.id,p));
        while(std::getline(in,line)) { auto r=unrow(line);const auto k=key(r.id,r.policy);if(!allowed.count(k)||!rows.emplace(k,r).second) throw std::runtime_error("checkpoint task identity"); }
        for(const auto& t:ts) { unsigned found=0;for(const auto& p:policies) found+=rows.count(key(t.id,p));if(found&&found!=policies.size()) throw std::runtime_error("partial committed pair");reused+=found==policies.size(); }
        bool interrupted=false;
        for(const auto& t:ts) if(fs::exists(o.out/("active-"+t.id+".gaj"))) { interrupted=true;for(const auto& p:policies) if(!rows.count(key(t.id,p))) { Result r;r.id=t.id;r.policy=p;r.status="outcome_unknown";r.reason="controller_interrupted";rows.emplace(key(t.id,p),r); } }
        if(interrupted) { report(o,ts,policies,rows,"interrupted",reused);return 3; }
    } else { if(fs::exists(o.out/"checkpoint.gaj")||fs::exists(o.out/"cases")) throw std::runtime_error("output exists; use --resume or a fresh directory");checkpoint(o,binding,rows); }
    std::vector<Task> pending;for(const auto& t:ts) if(!rows.count(key(t.id,policies[0]))) pending.push_back(t);unsigned executed=0;
    while(executed<pending.size()&&reused+executed<o.stop) {
        const auto n=std::min({o.jobs,static_cast<unsigned>(pending.size()-executed),o.stop-reused-executed});std::vector<std::future<std::vector<Result>>> workers;
        for(unsigned j=0;j<n;++j) { const auto t=pending[executed+j];durable(o.out/("active-"+t.id+".gaj"),std::to_string(binding));workers.push_back(std::async(std::launch::async,[&,t] { std::vector<Result> found;for(const auto& p:policies) found.push_back(play(o,t,p));return found; })); }
        for(unsigned j=0;j<n;++j) { for(const auto& r:workers[j].get()) rows.emplace(key(r.id,r.policy),r);checkpoint(o,binding,rows);fs::remove(o.out/("active-"+pending[executed+j].id+".gaj")); }
        executed+=n;
    }
    const bool complete=reused+executed==ts.size();report(o,ts,policies,rows,complete?"completed":"stopped",reused);return complete?0:3;
}
int preflight(const Options& o) {
    fs::create_directories(o.out);std::ifstream config(o.manifest,std::ios::binary);char magic[4]{};std::uint32_t bytes=0;na_adapter_manifest m{};
    config.read(magic,4);config.read(reinterpret_cast<char*>(&bytes),4);
    if(!config||std::memcmp(magic,"NAM1",4)||bytes!=sizeof(m)) throw std::runtime_error("incompatible NAM1 manifest");
    config.read(reinterpret_cast<char*>(&m),sizeof(m));if(!config||config.peek()!=std::char_traits<char>::eof()) throw std::runtime_error("manifest length");
    na_adapter_report gaps{};gaps.struct_size=sizeof(gaps);auto code=na_adapter_preflight(&m,NA_GAMER_DIRECTION,&gaps);
    bool ready=code==NA_OK&&m.granted_permissions==NA_PLAYER&&m.mapping_count==1&&m.observation_count==6;
    std::unique_ptr<WindowsHost> host;
    if(ready) { Task t;t.seed=1;host=std::make_unique<WindowsHost>(o.game,args(o,t),o.out/"host");m=host->discover();code=na_adapter_preflight(&m,NA_GAMER_DIRECTION,&gaps);ready=code==NA_OK&&m.granted_permissions==NA_PLAYER&&m.mapping_count==1&&m.observation_count==6; }
    std::ostringstream s;s<<"{\"ready\":"<<(ready?"true":"false")<<",\"status\":"<<code<<",\"instance_id\":"<<m.instance_id<<",\"gaps\":[";bool comma=false;
    for(unsigned i=0;i<gaps.gap_count;++i) { if(comma) s<<',';comma=true;s<<"{\"remediation\":"<<quote(gaps.gaps[i].remediation)<<"}"; }
    if(code==NA_OK&&!ready) { if(comma) s<<',';s<<"{\"remediation\":\"Supply the player-only MIT2048 six-field command adapter; map a new game through GameExtension\"}"; }
    s<<"]}\n";write(o.out/"preflight.json",s.str());return ready?0:4;
}
}
int main(int argc,char** argv) {
    try {
        Options o;
        for(int i=1;i<argc;++i) {
            const std::string arg=argv[i];auto val=[&] { if(i+1==argc) throw std::runtime_error("missing option value");return std::string(argv[++i]); };
            if(arg=="--game") o.game=fs::u8path(val());else if(arg=="--manifest") o.manifest=fs::u8path(val());else if(arg=="--pack") o.pack=fs::u8path(val());else if(arg=="--out") o.out=fs::u8path(val());else if(arg=="--policy") o.policy=val();else if(arg=="--policy-config") o.config=fs::u8path(val());else if(arg=="--jobs") o.jobs=number(val(),4);else if(arg=="--stop-after") o.stop=number(val(),256);else if(arg=="--cost-limit") o.cost=number(val(),128);else if(arg=="--timeout-ms") o.timeout=number(val(),30000);else if(arg=="--pause-after") o.pause=number(val(),120);else if(arg=="--pause-ms") o.pause_ms=number(val(),30000);else if(arg=="--resume") o.resume=true;else if(arg=="--preflight") o.preflight=true;else throw std::runtime_error("unknown option "+arg);
        }
        if(o.out.empty()||!o.jobs||!o.timeout||(o.policy!="greedy"&&o.policy!="first"&&o.policy!="paired")) throw std::runtime_error("output/jobs/timeout/policy invalid");
        if(!o.config.empty()) { o.config_text=read(o.config);std::istringstream c(o.config_text);std::string magic,empty,gain,extra;if(!(c>>magic>>empty>>gain)||magic!="GREEDY1"||(c>>extra)) throw std::runtime_error("strategy config schema");o.empty=number(empty,10000);o.gain=number(gain,10000); }
        return o.preflight?preflight(o):execute(o);
    }catch(const std::exception& e) { std::cerr<<"gamer: "<<e.what()<<'\n';return 2; }
}
