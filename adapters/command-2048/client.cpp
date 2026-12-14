// Native deployment example: persistent Windows pipe, installed public SDK only.
#include <native_agent/adapter.hpp>
#include <windows.h>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
std::string quoted(const std::string& s) {
    if(s.find('"')!=std::string::npos) throw std::invalid_argument("quote in path");return '"'+s+'"';
}
class Pipe {
    HANDLE reader=nullptr,writer=nullptr,process=nullptr;
public:
    Pipe(const std::string& game,const std::string& manifest,unsigned seed) {
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};HANDLE childIn=nullptr,childOut=nullptr;
        if(!CreatePipe(&childIn,&writer,&sa,0)||!CreatePipe(&reader,&childOut,&sa,0)) throw std::runtime_error("pipe create");
        SetHandleInformation(writer,HANDLE_FLAG_INHERIT,0);SetHandleInformation(reader,HANDLE_FLAG_INHERIT,0);
        STARTUPINFOA si{};si.cb=sizeof(si);si.dwFlags=STARTF_USESTDHANDLES;si.hStdInput=childIn;si.hStdOutput=childOut;si.hStdError=GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION pi{};std::string command=quoted(game)+" --manifest "+quoted(manifest)+" --seed "+std::to_string(seed);
        const bool ok=CreateProcessA(game.c_str(),command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi);
        CloseHandle(childIn);CloseHandle(childOut);if(!ok) throw std::runtime_error("game launch");process=pi.hProcess;CloseHandle(pi.hThread);
    }
    ~Pipe() { if(writer) CloseHandle(writer);if(process) { if(WaitForSingleObject(process,2000)!=WAIT_OBJECT_0) TerminateProcess(process,4);CloseHandle(process); }if(reader) CloseHandle(reader); }
    std::string line() {
        std::string out;const auto until=GetTickCount64()+3000;
        while(GetTickCount64()<until) {
            DWORD available=0;if(!PeekNamedPipe(reader,nullptr,0,nullptr,&available,nullptr)) break;
            if(!available) { Sleep(1);continue; }
            char c;DWORD read=0;if(!ReadFile(reader,&c,1,&read,nullptr)||read!=1) break;
            if(c=='\n') { if(!out.empty()&&out.back()=='\r') out.pop_back();return out; }out+=c;if(out.size()>65536) break;
        }
        throw std::runtime_error("game pipe timeout, closure or oversized frame");
    }
    na_command_reply exchange(const na_command_packet& p) {
        const auto data="NAP1 "+native_agent_c::packet_hex(&p,sizeof(p))+"\n";DWORD n=0;
        if(!WriteFile(writer,data.data(),static_cast<DWORD>(data.size()),&n,nullptr)||n!=data.size()) throw std::runtime_error("pipe write");
        auto raw=line();std::istringstream stream(raw+"\n");na_command_reply reply{};
        if(!native_agent_c::read_reply(stream,reply)) throw std::runtime_error("invalid game reply");return reply;
    }
};
}
int main(int argc,char** argv) {
    try {
        if(argc<3||argc>5) { std::cerr<<"usage: command-client.exe game.exe manifest.namp [seed=1] [steps=32]\n";return 2; }
        const auto seed=argc>3?static_cast<unsigned>(std::stoul(argv[3])):1;const auto steps=argc>4?static_cast<unsigned>(std::stoul(argv[4])):32;
        if(steps>100) throw std::invalid_argument("steps exceeds bounded receipt budget");
        Pipe pipe(argv[1],argv[2],seed);na_adapter_manifest manifest{};const auto discovery=pipe.line();
        if(discovery.size()!=5+2*sizeof(manifest)||discovery.compare(0,5,"NAD1 ")) throw std::runtime_error("invalid discovery");
        auto digit=[](char c)->unsigned { if(c>='0'&&c<='9') return c-'0';if(c>='a'&&c<='f') return c-'a'+10;throw std::runtime_error("invalid discovery hex"); };
        auto* bytes=reinterpret_cast<unsigned char*>(&manifest);
        for(std::size_t i=0;i<sizeof(manifest);++i) bytes[i]=static_cast<unsigned char>(digit(discovery[5+2*i])*16+digit(discovery[6+2*i]));
        na_adapter_report report{};report.struct_size=sizeof(report);native_agent_c::check(na_adapter_preflight(&manifest,2,&report));
        na_validation_context context{};context.struct_size=sizeof(context);context.identity={manifest.host_id,manifest.instance_id,manifest.world_generation,1,1};context.granted_permissions=1;context.agent_alive=1;
        std::uint64_t serial=0;
        auto transact=[&](unsigned op,unsigned direction) {
            na_monotonic_ns(&context.now_monotonic_ns);na_adapter_request r{};r.struct_size=sizeof(r);r.operation=op;r.direction=2;r.request_id=++serial;r.deadline_monotonic_ns=context.now_monotonic_ns+3000000000ULL;
            auto& a=r.action;a.struct_size=sizeof(a);a.protocol={1,0,0,0};a.identity=context.identity;a.action_id=serial;a.observation_sequence=context.observation_sequence;a.valid_until_tick=~std::uint64_t{};a.deadline_monotonic_ns=r.deadline_monotonic_ns;
            std::strcpy(a.capability,manifest.mappings[0].capability.name);
            if(op==2) { a.parameter_count=1;std::strcpy(a.parameters[0].name,manifest.mappings[0].capability.parameters[0].name);a.parameters[0].value.kind=NA_INT;a.parameters[0].value.integer=direction; }
            na_command_packet p{};p.struct_size=sizeof(p);native_agent_c::check(na_adapter_prepare(&manifest,&r,&context,&p));auto reply=pipe.exchange(p);
            na_monotonic_ns(&context.now_monotonic_ns);na_adapter_response response{};response.struct_size=sizeof(response);native_agent_c::check(na_adapter_complete(&manifest,&p,&reply,&context,&response));
            if(!response.outcome_known||response.state!=NA_SUCCEEDED) throw std::runtime_error("unconfirmed game effect");
            if(op==1) context.observation_sequence=response.observation.sequence;return response;
        };
        auto observed=transact(1,0);unsigned completed=0;
        for(;completed<steps;++completed) {
            const auto mask=static_cast<unsigned>(observed.observation.state[1].value.integer);if(!mask) throw std::runtime_error("board ended before task completed");
            unsigned direction=0;while(!(mask&(1u<<direction))) ++direction;
            transact(2,direction);observed=transact(1,0);
            if(observed.observation.state[2].value.integer!=completed+1) throw std::runtime_error("game move count mismatch");
            std::cout<<"{\"event\":\"move\",\"move\":"<<completed+1<<",\"score\":"<<observed.observation.state[0].value.integer<<",\"board\":\""<<observed.observation.state[5].value.text<<"\"}\n";
        }
        std::cout<<"{\"status\":\"passed\",\"core\":\"0.17.0\",\"confirmed_moves\":"<<completed<<",\"python_required\":false}\n";return 0;
    } catch(const std::exception& e) { std::cerr<<"native command task failed: "<<e.what()<<'\n';return 1; }
}
