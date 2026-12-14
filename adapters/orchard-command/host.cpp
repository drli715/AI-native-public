// Orchard Relay: an original headless command game; no Agent rules in the core.
#define NOMINMAX
#include <windows.h>
#include <native_agent/adapter.hpp>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>
namespace fs=std::filesystem;
using native_agent_c::check;
namespace {
void need(bool b,const char* why){if(!b)throw std::runtime_error(why);}
std::uint64_t hash(const std::string& s){std::uint64_t h=1469598103934665603ULL;for(unsigned char c:s)h=(h^c)*1099511628211ULL;return h;}
struct Receipt{std::uint64_t id=0;int actor=0,kind=0,step=0;unsigned state=0;};
struct Game{
    unsigned seed=1,defect=0,available=30,delivered=0,score=0,services=0;
    std::uint64_t instance=0,tick=0,sequence=0;
    std::array<int,4> pos{},cargo{};
    std::array<std::uint64_t,4> connections{}; // Owned pipe registration, not saved Agent memory.
    std::vector<Receipt> receipts;
    fs::path save;
    void persist(){
        std::ostringstream s;s<<seed<<' '<<defect<<' '<<available<<' '<<delivered<<' '<<score<<' '<<services<<' '<<instance<<' '<<tick<<' '<<sequence<<'\n';
        for(unsigned i=0;i<4;++i)s<<pos[i]<<' '<<cargo[i]<<'\n';
        s<<receipts.size()<<'\n';for(const auto& r:receipts)s<<r.id<<' '<<r.actor<<' '<<r.kind<<' '<<r.step<<' '<<r.state<<'\n';
        const auto data=s.str();std::ostringstream file;file<<"ORCHARD_SAVE_1 "<<hash(data)<<'\n'<<data;
        const auto temp=fs::path(save.wstring()+L".tmp");const auto bytes=file.str();
        HANDLE h=CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);need(h!=INVALID_HANDLE_VALUE,"save open");
        DWORD n=0;const bool ok=WriteFile(h,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr)&&n==bytes.size()&&FlushFileBuffers(h);CloseHandle(h);
        need(ok&&MoveFileExW(temp.c_str(),save.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH),"save commit");
    }
    void load(){
        std::ifstream f(save,std::ios::binary);std::string header;need(bool(std::getline(f,header)),"save missing");
        std::string magic;std::uint64_t checksum=0;std::istringstream head(header);head>>magic>>checksum;
        const std::string raw((std::istreambuf_iterator<char>(f)),{});need(magic=="ORCHARD_SAVE_1"&&raw.size()<1024*1024&&hash(raw)==checksum,"save checksum/version");
        std::istringstream s(raw);s>>seed>>defect>>available>>delivered>>score>>services>>instance>>tick>>sequence;
        need(seed>=1&&seed<=8&&defect<=1&&available<32&&delivered<=4&&services<=3&&instance,"save bounds");
        for(unsigned i=0;i<4;++i){s>>pos[i]>>cargo[i];need(pos[i]>=0&&pos[i]<=5&&cargo[i]>=0&&cargo[i]<=4,"save actor");}
        unsigned count=0;s>>count;need(count<=512,"save receipt bound");
        for(unsigned i=0;i<count;++i){Receipt r;s>>r.id>>r.actor>>r.kind>>r.step>>r.state;need(r.id&&r.actor>=0&&r.actor<4&&r.kind>=0&&r.kind<=4&&(r.state==NA_SUCCEEDED||r.state==NA_FAILED),"save receipt");receipts.push_back(r);}
        need(bool(s),"save truncated");s>>std::ws;need(s.eof(),"save trailing data");
    }
    int slot(std::uint64_t id){
        for(int i=0;i<4;++i)if(connections[i]==id)return i;
        for(int i=0;i<4;++i)if(!connections[i]){connections[i]=id;return i;}
        return -1;
    }
    bool act(int actor,int kind,int step){
        auto& p=pos[actor];auto& c=cargo[actor];bool ok=false;
        if(kind==0&&(step==1||step==-1)&&p+step>=0&&p+step<=5){p+=step;ok=true;}
        if(kind==1&&step==0&&actor<2&&!c&&p>=1&&p<=4&&(available&(1u<<p))){available&=~(1u<<p);c=p;ok=true;}
        if(kind==2&&step==0&&actor<2&&c&&p==0){c=0;++delivered;score+=defect?11:10;ok=true;}
        if(kind==3&&step==0&&actor==2&&p==2&&!(services&1)){services|=1;score+=5;ok=true;}
        if(kind==4&&step==0&&actor==3&&p==4&&!(services&2)){services|=2;score+=7;ok=true;}
        if(ok)++tick;
        return ok;
    }
    na_status exchange(const na_adapter_manifest& m,const na_command_packet& p,na_command_reply& r){
        r={};r.struct_size=sizeof(r);r.identity=p.identity;r.request_id=p.request_id;r.action_id=p.action_id;r.state=NA_OUTCOME_UNKNOWN;
        if(p.struct_size!=sizeof(p)||p.parameter_count>8||!p.request_id||!p.identity.agent_id||!p.identity.session_id)return NA_INVALID_ARGUMENT;
        if(p.identity.host_id!=m.host_id||p.identity.instance_id!=instance||p.identity.world_generation!=m.world_generation)return NA_STALE_WORLD;
        if(!std::memchr(p.command,0,64)||!std::memchr(p.capability,0,64)||!std::memchr(p.adapter_id,0,64)||std::strcmp(p.adapter_id,m.adapter_id))return NA_INVALID_ARGUMENT;
        std::uint64_t now=0;na_monotonic_ns(&now);if(now>=p.deadline_monotonic_ns)return NA_DEADLINE_EXCEEDED;
        const int actor=slot(p.identity.agent_id);if(actor<0)return NA_BACKPRESSURE;
        r.sequence=++sequence;r.host_tick=tick;r.simulation_ns=tick*16666667ULL;r.sampled_monotonic_ns=now;
        if(p.operation==NA_ADAPTER_OBSERVE){
            if(p.parameter_count||std::strcmp(p.command,"inspect"))return NA_INVALID_ARGUMENT;
            const char* names[]={"position","cargo","available","delivered","score","services","actor","effects"};
            const std::int64_t values[]={pos[actor],cargo[actor],available,delivered,score,services,actor,static_cast<std::int64_t>(tick)};
            r.value_count=8;for(unsigned i=0;i<8;++i){std::strcpy(r.values[i].name,names[i]);r.values[i].value.kind=NA_INT;r.values[i].value.integer=values[i];}
            r.confirmed=1;r.state=NA_SUCCEEDED;return NA_OK;
        }
        if(std::strcmp(p.capability,"orchard.act")||!p.action_id)return NA_UNKNOWN_CAPABILITY;
        Receipt* previous=nullptr;for(auto& x:receipts)if(x.id==p.action_id&&x.actor==actor)previous=&x;
        if(p.operation==NA_ADAPTER_EXECUTE){
            if(std::strcmp(p.command,"act")||p.parameter_count!=2)return NA_INVALID_ARGUMENT;
            if(!std::memchr(p.parameters[0].name,0,64)||!std::memchr(p.parameters[1].name,0,64)||std::strcmp(p.parameters[0].name,"kind")||std::strcmp(p.parameters[1].name,"step"))return NA_INVALID_ARGUMENT;
            if(p.parameters[0].value.kind!=NA_INT||p.parameters[1].value.kind!=NA_INT)return NA_INVALID_ARGUMENT;
            const auto kind=p.parameters[0].value.integer,step=p.parameters[1].value.integer;
            if(kind<0||kind>4||step<-1||step>1)return NA_INVALID_ARGUMENT;
            if(previous){if(previous->kind!=kind||previous->step!=step)return NA_CONFLICT;}
            else{
                if(receipts.size()>=512)return NA_BACKPRESSURE;
                const auto state=act(actor,static_cast<int>(kind),static_cast<int>(step))?NA_SUCCEEDED:NA_FAILED;
                receipts.push_back({p.action_id,actor,static_cast<int>(kind),static_cast<int>(step),static_cast<unsigned>(state)});
                previous=&receipts.back();persist(); // Confirm only after game-owned durable state.
            }
        }else if(p.operation==NA_ADAPTER_QUERY){if(p.parameter_count||std::strcmp(p.command,"query"))return NA_INVALID_ARGUMENT;}
        else if(p.operation==NA_ADAPTER_CANCEL){if(p.parameter_count||std::strcmp(p.command,"cancel"))return NA_INVALID_ARGUMENT;}
        else return NA_UNSUPPORTED;
        if(previous){r.confirmed=1;r.state=previous->state;}return NA_OK;
    }
};
}
int main(int argc,char** argv){try{
    fs::path manifest;Game game;bool resume=false;
    for(int i=1;i<argc;++i){const std::string a=argv[i];if(a=="--manifest"&&i+1<argc)manifest=fs::u8path(argv[++i]);else if(a=="--save"&&i+1<argc)game.save=fs::u8path(argv[++i]);else if(a=="--seed"&&i+1<argc)game.seed=std::stoul(argv[++i]);else if(a=="--defect"&&i+1<argc)game.defect=std::stoul(argv[++i]);else if(a=="--resume")resume=true;else return 2;}
    need(!game.save.empty()&&game.seed>=1&&game.seed<=8&&game.defect<=1,"host arguments");
    if(resume)game.load();else{need(!fs::exists(game.save),"refuse existing world");game.instance=(GetTickCount64()<<16)^GetCurrentProcessId();game.pos={int(game.seed%5),int((game.seed+2)%5),0,0};game.persist();}
    std::ifstream f(manifest,std::ios::binary);auto m=native_agent_c::read_manifest(f);m.instance_id=game.instance;
    na_adapter_report report{};report.struct_size=sizeof(report);check(na_adapter_preflight(&m,15,&report));
    std::cout<<"NAD1 "<<native_agent_c::packet_hex(&m,sizeof(m))<<'\n';std::cout.flush();
    while(std::cin.peek()!=std::char_traits<char>::eof()){na_command_packet p{};if(!native_agent_c::read_packet(std::cin,p))return 2;na_command_reply r{};r.transport_status=game.exchange(m,p,r);native_agent_c::write_reply(std::cout,r);}
    return 0;
}catch(const std::exception& e){std::cerr<<"orchard host: "<<e.what()<<'\n';return 1;}}
