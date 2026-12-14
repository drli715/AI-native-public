// Native QA coordinator. Replace the game-specific judge/generator to add a game.
#include <qa/windows_host.hpp>
#include "../../../adapters/qa-2048/judge.hpp"
#include <atomic>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
namespace {
namespace fs=qa::fs;
using qa::quote;using qa::Case;
unsigned number(const std::string& s,unsigned min,unsigned max) {
    if(s.empty()||s.find_first_not_of("0123456789")!=std::string::npos) throw std::invalid_argument("invalid unsigned integer");
    auto n=std::stoull(s);if(n<min||n>max) throw std::invalid_argument("integer out of bounds");return static_cast<unsigned>(n);
}
const std::vector<std::string> scenarios={"none","score_bonus","duplicate_move","stale_board","error","timeout"};
unsigned scenario(const std::string& s) { for(unsigned i=0;i<scenarios.size();++i) if(s==scenarios[i]) return i;throw std::invalid_argument("unknown scenario"); }
std::string caseLine(const Case& c) { return c.id+'\t'+std::to_string(c.seed)+'\t'+std::to_string(c.steps)+'\t'+c.scenario+'\t'+std::to_string(c.at)+'\n'; }
std::vector<Case> load(const fs::path& p) {
    std::istringstream f(qa::read(p));std::string line;std::getline(f,line);if(!line.empty()&&line.back()=='\r') line.pop_back();if(line!="QAC1") throw std::invalid_argument("expected QAC1 header");std::vector<Case> cases;std::set<std::string> ids;
    while(std::getline(f,line)) {
        if(!line.empty()&&line.back()=='\r') line.pop_back();
        if(line.empty()) continue;
        std::istringstream row(line);std::vector<std::string> fields;std::string v;while(std::getline(row,v,'\t')) fields.push_back(v);
        if(fields.size()!=5) throw std::invalid_argument("case row needs5 fields");
        Case c;c.id=fields[0];
        if(c.id.empty()||c.id.size()>64||c.id=="."||c.id==".."||c.id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=std::string::npos||!ids.insert(c.id).second) throw std::invalid_argument("unsafe or duplicate case id");
        c.seed=number(fields[1],1,2147483647);c.steps=number(fields[2],1,100);c.scenario=fields[3];scenario(c.scenario);c.at=number(fields[4],1,100);cases.push_back(c);if(cases.size()>256) throw std::invalid_argument("case capacity256");
    }if(cases.empty()) throw std::invalid_argument("empty case pack");return cases;
}
struct Options {
    fs::path game,manifest,pack,out,stopFile;std::string one,role="qa",gap;unsigned jobs=1,stopAfter=256,pauseAfter=0,pauseMs=100;bool resume=false,preflight=false;
};
struct Result {
    std::string id,status="not_run",field,expected,actual,board;unsigned step=0,code=0,paused=0;std::uint64_t instance=0,score=0,moves=0;
    std::string json() const {
        return "{\"id\":"+quote(id)+",\"status\":"+quote(status)+",\"step\":"+std::to_string(step)+",\"field\":"+quote(field)+",\"expected\":"+quote(expected)+",\"actual\":"+quote(actual)+",\"status_code\":"+std::to_string(code)+",\"outcome_known\":"+(status=="timeout"||status=="error"?"false":"true")+",\"instance_id\":"+std::to_string(instance)+",\"board\":"+quote(board)+",\"score\":"+std::to_string(score)+",\"moves\":"+std::to_string(moves)+",\"live_pauses\":"+std::to_string(paused)+"}";
    }
};
std::vector<std::wstring> hostArgs(const Options& o,const Case& c) {
    auto wide=[](const std::string& s) { return fs::u8path(s).wstring(); };
    std::vector<std::wstring> a={L"--manifest",fs::absolute(o.manifest).wstring(),L"--seed",std::to_wstring(c.seed),L"--at",std::to_wstring(c.at),L"--role",wide(o.role)};if(!o.gap.empty()) { a.push_back(L"--gap");a.push_back(wide(o.gap)); }return a;
}
std::string preflight(const na_adapter_manifest& m,bool& ready) {
    na_adapter_report report{};report.struct_size=sizeof(report);auto status=na_adapter_preflight(&m,NA_QA_DIRECTION,&report);
    std::string gaps="[";unsigned count=0;
    auto add=[&](const std::string& cap,const std::string& fix) { if(count++) gaps+=',';gaps+="{\"capability\":"+quote(cap)+",\"remediation\":"+quote(fix)+"}"; };
    for(unsigned i=0;i<report.gap_count;++i) add(report.gaps[i].capability,report.gaps[i].remediation);
    bool truth=false;for(unsigned i=0;i<m.observation_count;++i) if(std::strcmp(m.observations[i].target,"qa_seed")==0&&(m.observations[i].permissions&NA_QA)) truth=true;
    if(!truth) add("qa_seed","Map QA-authorized test truth; use an authorized independent prepared QA instance.");
    if((m.granted_permissions&(NA_QA|NA_ENV_ADMIN))!=(NA_QA|NA_ENV_ADMIN)) add("QA permission","Use an explicit QA test connection with QA and environment-admin grants.");
    ready=status==NA_OK&&!count;return "{\"ready\":"+std::string(ready?"true":"false")+",\"status_code\":"+std::to_string(status)+",\"instance_id\":"+std::to_string(m.instance_id)+",\"build\":"+quote(m.game_build)+",\"direction\":\"qa\",\"gaps\":"+gaps+"]}";
}
class Session {
    qa::WindowsHost& host;na_adapter_manifest manifest;na_validation_context context{};std::uint64_t serial=0;unsigned ms;
public:
    Session(qa::WindowsHost& h,const na_adapter_manifest& m,unsigned timeout):host(h),manifest(m),ms(timeout) {
        context.struct_size=sizeof(context);context.identity={m.host_id,m.instance_id,m.world_generation,1,1};context.granted_permissions=m.granted_permissions;context.agent_alive=1;host.request_timeout(ms);
    }
    na_status transact(unsigned op,const char* cap,const char* param,unsigned v,na_adapter_response& response) {
        na_monotonic_ns(&context.now_monotonic_ns);na_adapter_request r{};r.struct_size=sizeof(r);r.operation=op;r.direction=NA_QA_DIRECTION;r.request_id=++serial;r.deadline_monotonic_ns=context.now_monotonic_ns+std::uint64_t(ms)*1000000;
        auto& a=r.action;a.struct_size=sizeof(a);a.protocol={1,0,0,0};a.identity=context.identity;a.action_id=serial;a.observation_sequence=context.observation_sequence;a.valid_until_tick=~std::uint64_t{};a.deadline_monotonic_ns=r.deadline_monotonic_ns;
        if(cap) std::strcpy(a.capability,cap);
        if(param) { a.parameter_count=1;std::strcpy(a.parameters[0].name,param);a.parameters[0].value.kind=NA_INT;a.parameters[0].value.integer=v; }
        na_command_packet p{};p.struct_size=sizeof(p);auto status=na_adapter_prepare(&manifest,&r,&context,&p);if(status) return status;
        auto reply=host.exchange(p);na_monotonic_ns(&context.now_monotonic_ns);response={};response.struct_size=sizeof(response);status=na_adapter_complete(&manifest,&p,&reply,&context,&response);
        if(!status&&op==NA_ADAPTER_OBSERVE) context.observation_sequence=response.observation.sequence;
        return status;
    }
    na_observation observe() { na_adapter_response r{};auto s=transact(NA_ADAPTER_OBSERVE,nullptr,nullptr,0,r);if(s) throw std::runtime_error("observe status "+std::to_string(s));return r.observation; }
};
na_observation playerView(const na_observation& o,const na_adapter_manifest& m) {
    auto out=o;out.state_count=0;out.permissions=NA_PLAYER;
    for(unsigned i=0;i<o.state_count;++i) for(unsigned j=0;j<m.observation_count;++j) if(!std::strcmp(o.state[i].name,m.observations[j].target)&&!(m.observations[j].permissions&~NA_PLAYER)) out.state[out.state_count++]=o.state[i];
    return out;
}
std::string stateJson(const na_observation& o) {
    return "{\"board\":"+quote(qa2048::value(o,"board").text)+",\"score\":"+std::to_string(qa2048::value(o,"score").integer)+",\"moves\":"+std::to_string(qa2048::value(o,"moves").integer)+",\"legal\":"+std::to_string(qa2048::value(o,"legal").integer)+"}";
}
Result execute(const Options& o,const Case& c) {
    Result result;result.id=c.id;const auto dir=o.out/"cases"/c.id;fs::create_directories(dir);std::ofstream trace(dir/"trace.jsonl",std::ios::binary);
    qa::write(dir/"repro.qac","QAC1\n"+caseLine(c));
    try {
        qa::WindowsHost host(o.game,hostArgs(o,c),dir);auto m=host.discover();result.instance=m.instance_id;bool ready=false;const auto pf=preflight(m,ready);qa::write(dir/"preflight.json",pf+'\n');if(!ready) throw std::runtime_error("QA preflight gaps; see preflight.json");
        Session session(host,m,c.scenario=="timeout"?300:3000);auto initial=session.observe();na_adapter_response configured{};auto code=session.transact(NA_ADAPTER_EXECUTE,"qa.fault","mode",scenario(c.scenario),configured);
        if(code||!configured.outcome_known) throw std::runtime_error("QA fault configuration status "+std::to_string(code));
        auto before=playerView(initial,m);trace<<"{\"event\":\"initial\",\"state\":"<<stateJson(before)<<"}\n";trace.flush();qa2048::Judge judge;result.status="normal";
        for(unsigned step=1;step<=c.steps;++step) {
            result.step=step;const auto d=judge.choose(before);trace<<"{\"event\":\"submit\",\"step\":"<<step<<",\"direction\":"<<d<<",\"before\":"<<stateJson(before)<<"}\n";trace.flush();
            na_adapter_response response{};code=session.transact(NA_ADAPTER_EXECUTE,"puzzle.slide","choice",d,response);
            if(code||!response.outcome_known||response.state!=NA_SUCCEEDED) { result.status="error";result.code=code;result.actual="host rejected or unconfirmed action";break; }
            auto after=playerView(session.observe(),m);trace<<"{\"event\":\"observed\",\"step\":"<<step<<",\"state\":"<<stateJson(after)<<"}\n";trace.flush();
            result.board=qa2048::value(after,"board").text;result.score=qa2048::value(after,"score").integer;result.moves=qa2048::value(after,"moves").integer;
            auto f=judge.compare(before,d,after);if(f) { result.status="defect";result.field=f.field;result.expected=f.expected;result.actual=f.actual;break; }before=after;
            if(o.pauseAfter==step) {
                const auto checkpoint="QAS1 "+std::to_string(m.instance_id)+" "+stateJson(before)+"\n";qa::durable(dir/"live-checkpoint.qas",checkpoint);
                trace<<"{\"event\":\"stopped\",\"step\":"<<step<<",\"state\":"<<stateJson(before)<<"}\n";trace.flush();Sleep(o.pauseMs);
                if(qa::read(dir/"live-checkpoint.qas")!=checkpoint) throw std::runtime_error("live checkpoint changed");
                auto resumed=playerView(session.observe(),m);if(stateJson(resumed)!=stateJson(before)||resumed.identity.instance_id!=m.instance_id) throw std::runtime_error("live host diverged during stop");before=resumed;++result.paused;
                trace<<"{\"event\":\"resumed\",\"step\":"<<step<<",\"same_instance\":true,\"state\":"<<stateJson(before)<<"}\n";trace.flush();
            }
        }
    } catch(const qa::Timeout& e) { result.status="timeout";result.code=NA_DEADLINE_EXCEEDED;result.actual=e.what(); }
      catch(const std::exception& e) { result.status="error";result.code=NA_INTERNAL_ERROR;result.actual=e.what(); }
    trace<<"{\"event\":\"terminal\",\"result\":"<<result.json()<<"}\n";trace.flush();qa::write(dir/"result.json",result.json()+'\n');
    const auto argv="[\"qa-runner.exe\",\"--game\",\"qa-game.exe\",\"--manifest\",\"adapter.namp\",\"--pack\","+quote((dir/"repro.qac").u8string())+",\"--out\",\"NEW_REPRO_DIRECTORY\"]";
    qa::write(dir/"reproduce.json","{\"argv\":"+argv+",\"cwd\":\"package directory\",\"same_seed_and_actions\":true}\n");
    if(result.status=="defect") qa::write(dir/"defect.md","# QA defect: "+result.id+"\n\nBuild: MIT2048-90343eb-QA-0.21.0; core0.17.0 / ABI1.15.\n\nFirst failing action: "+std::to_string(result.step)+"; field: "+result.field+".\n\nExpected: "+result.expected+"\n\nActual: "+result.actual+"\n\nEvidence: trace.jsonl, protocol.jsonl, result.json, launch.json. Reproduction: run the argv in reproduce.json using repro.qac and a new output directory.\n");
    return result;
}
std::string saveRows(const std::vector<Result>& rows) {
    std::ostringstream f;for(const auto& r:rows) if(r.status!="not_run") f<<std::quoted(r.id)<<' '<<std::quoted(r.status)<<' '<<r.step<<' '<<r.code<<' '<<r.paused<<' '<<r.instance<<' '<<r.score<<' '<<r.moves<<' '<<std::quoted(r.field)<<' '<<std::quoted(r.expected)<<' '<<std::quoted(r.actual)<<' '<<std::quoted(r.board)<<'\n';return f.str();
}
void checkpoint(const Options& o,const std::string& config,const std::vector<Result>& rows) {
    auto data="QAJ1 "+config+'\n'+saveRows(rows);qa::durable(o.out/"checkpoint.qaj",data+"CHECK "+std::to_string(qa::hash(data))+"\n");
}
void restore(const Options& o,const std::string& config,std::vector<Result>& rows) {
    const auto data=qa::read(o.out/"checkpoint.qaj");const auto pos=data.rfind("CHECK ");if(pos==std::string::npos) throw std::runtime_error("checkpoint footer missing");
    if(data.substr(pos)!="CHECK "+std::to_string(qa::hash(data.substr(0,pos)))+"\n") throw std::runtime_error("checkpoint corrupt");
    std::istringstream f(data.substr(0,pos));std::string header;std::getline(f,header);if(header!="QAJ1 "+config) throw std::runtime_error("checkpoint/config/build incompatible");std::string line;std::set<std::string> seen;
    while(std::getline(f,line)) {
        Result r;std::istringstream s(line);s>>std::quoted(r.id)>>std::quoted(r.status)>>r.step>>r.code>>r.paused>>r.instance>>r.score>>r.moves>>std::quoted(r.field)>>std::quoted(r.expected)>>std::quoted(r.actual)>>std::quoted(r.board);s>>std::ws;
        if(!s.eof()||s.fail()||!seen.insert(r.id).second) throw std::runtime_error("checkpoint row malformed");
        bool found=false;
        for(auto& current:rows) if(current.id==r.id) { if(qa::read(o.out/"cases"/r.id/"result.json")!=r.json()+'\n') throw std::runtime_error("checkpoint evidence mismatch");current=r;found=true;break; }
        if(!found) throw std::runtime_error("checkpoint unknown case");
    }
    // A prior uncommitted case may have executed effects. Preserve unknown; do not replay.
    for(auto& r:rows) if(r.status=="not_run"&&fs::exists(o.out/"cases"/r.id)) { r.status="error";r.code=NA_DISCONNECTED;r.actual="interrupted uncommitted case; outcome_unknown; manual reconciliation required";qa::write(o.out/"cases"/r.id/"result.json",r.json()+'\n'); }
}
int batch(const Options& o,std::vector<Case> cases) {
    if(!o.one.empty()) { cases.erase(std::remove_if(cases.begin(),cases.end(),[&](const Case& c){return c.id!=o.one;}),cases.end());if(cases.empty()) throw std::invalid_argument("case not found"); }
    wchar_t self[32768]{};if(!GetModuleFileNameW(nullptr,self,32768)) throw std::runtime_error("runner identity");
    const auto config=std::to_string(qa::hash(qa::read(o.pack)))+" "+std::to_string(qa::hash(qa::read(o.game)))+" "+std::to_string(qa::hash(qa::read(o.manifest)))+" "+std::to_string(qa::hash(qa::read(self)))+" "+std::to_string(qa::hash(qa::read(fs::path(self).parent_path()/"libnative_agent.dll")))+" "+o.one+" role="+o.role+" gap="+o.gap;
    if(o.resume) { if(!fs::is_directory(o.out)) throw std::runtime_error("resume directory absent"); }else if(!fs::create_directories(o.out)) throw std::runtime_error("output exists; use new directory or --resume");
    qa::Handle owner(CreateFileW((o.out/".owner.lock").c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(owner.value==INVALID_HANDLE_VALUE) throw std::runtime_error("another coordinator owns output");
    std::vector<Result> rows;for(const auto& c:cases) { Result r;r.id=c.id;rows.push_back(r); }if(o.resume) restore(o,config,rows);
    std::vector<unsigned> pending;unsigned reused=0;for(unsigned i=0;i<rows.size();++i) { if(rows[i].status=="not_run") pending.push_back(i);else ++reused; }
    const auto limit=std::min<unsigned>(o.stopAfter,pending.size());std::atomic<unsigned> next{0},active{0},peak{0};std::mutex mutex;std::exception_ptr error;
    checkpoint(o,config,rows);std::vector<std::thread> threads;
    for(unsigned worker=0;worker<std::min(o.jobs,limit);++worker) threads.emplace_back([&] {
        try {
            while(true) { if(!o.stopFile.empty()&&fs::exists(o.stopFile)) break;const auto n=next.fetch_add(1);if(n>=limit) break;auto current=active.fetch_add(1)+1;auto old=peak.load();while(current>old&&!peak.compare_exchange_weak(old,current)) {}
                const auto index=pending[n];auto r=execute(o,cases[index]);active.fetch_sub(1);std::lock_guard<std::mutex> lock(mutex);rows[index]=std::move(r);checkpoint(o,config,rows);
            }
        }catch(...) { std::lock_guard<std::mutex> lock(mutex);if(!error) error=std::current_exception(); }
    });for(auto& thread:threads) thread.join();if(error) std::rethrow_exception(error);
    std::map<std::string,unsigned> counts;for(const auto& r:rows) ++counts[r.status];
    std::string json="{\"schema\":\"qa-report-v1\",\"kit\":\"0.21.0\",\"core\":\"0.17.0\",\"status\":"+quote(counts["not_run"]?"stopped":"completed")+",\"sample_count\":"+std::to_string(rows.size())+",\"reused_cases\":"+std::to_string(reused)+",\"peak_instances\":"+std::to_string(peak.load())+",\"counts\":{";unsigned k=0;for(auto [name,count]:counts) { if(k++) json+=',';json+=quote(name)+':'+std::to_string(count); }json+="},\"cases\":[";k=0;for(const auto& r:rows) { if(k++) json+=',';json+=r.json(); }json+="]}\n";qa::write(o.out/"report.json",json);std::cout<<json;
    qa::write(o.out/"report.md","# QA batch report\n\nSamples: "+std::to_string(rows.size())+". Normal: "+std::to_string(counts["normal"])+". Defects: "+std::to_string(counts["defect"])+". Errors: "+std::to_string(counts["error"])+". Timeouts: "+std::to_string(counts["timeout"])+". Not run: "+std::to_string(counts["not_run"])+".\n\nErrors/timeouts/not-run remain in the denominator. Ground-truth coverage and false positives require a separately frozen labeled sample set. A completed batch can contain defects and is not a passing game. See report.json and cases/.\n");
    return counts["not_run"]?3:0;
}
}
int main(int argc,char** argv) {
    try {
        std::map<std::string,std::string> args;std::set<std::string> flags;
        for(int i=1;i<argc;++i) { std::string a=argv[i];if(a=="--resume"||a=="--preflight"||a=="--generate") flags.insert(a);else { if(i+1>=argc||args.count(a)) throw std::invalid_argument("argument missing/duplicate");args[a]=argv[++i]; } }
        const std::set<std::string> allowed={"--game","--manifest","--pack","--out","--case","--jobs","--stop-after-cases","--stop-file","--pause-after","--pause-ms","--role","--gap","--seed-start","--count","--steps","--scenario"};for(auto& [name,v]:args) if(!allowed.count(name)) throw std::invalid_argument("unknown option "+name);
        auto get=[&](const char* n,const std::string& d=""){auto it=args.find(n);return it==args.end()?d:it->second;};
        if(flags.count("--generate")) { qa2048::Generator generator;auto which=get("--scenario","none");scenario(which);auto cases=generator.generate(number(get("--seed-start","1"),1,2147483647),number(get("--count","12"),1,256),number(get("--steps","12"),1,100),which);auto out=fs::u8path(get("--out"));if(out.empty()||fs::exists(out)) throw std::invalid_argument("new generator output required");std::string data="QAC1\n";for(auto& c:cases) data+=caseLine(c);qa::write(out,data);std::cout<<"{\"generated\":"<<cases.size()<<"}\n";return 0; }
        Options o;o.game=fs::absolute(fs::u8path(get("--game","qa-game.exe")));o.manifest=fs::absolute(fs::u8path(get("--manifest","adapter.namp")));o.pack=fs::u8path(get("--pack","mit2048-fixed.qac"));o.out=fs::u8path(get("--out"));if(o.out.empty()) throw std::invalid_argument("--out required");o.out=fs::absolute(o.out);o.one=get("--case");o.role=get("--role","qa");o.gap=get("--gap");o.jobs=number(get("--jobs","1"),1,8);o.stopAfter=number(get("--stop-after-cases","256"),0,256);o.pauseAfter=number(get("--pause-after","0"),0,100);o.pauseMs=number(get("--pause-ms","100"),1,1000);o.resume=flags.count("--resume");o.preflight=flags.count("--preflight");if(!get("--stop-file").empty()) o.stopFile=fs::u8path(get("--stop-file"));
        if(o.preflight) { if(!fs::create_directories(o.out)) throw std::runtime_error("new preflight output required");Case c;qa::WindowsHost host(o.game,hostArgs(o,c),o.out);bool ready=false;auto text=preflight(host.discover(),ready);qa::write(o.out/"preflight.json",text+'\n');std::cout<<text<<'\n';return ready?0:4; }
        return batch(o,load(o.pack));
    }catch(const std::exception& e) { std::cerr<<"QA runner: "<<e.what()<<'\n';return 2; }
}
