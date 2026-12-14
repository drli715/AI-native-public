// Test-only real MIT2048 host. Faults execute in the game process under QA authority.
#include <native_agent/adapter.hpp>
#include "../oss-2048/game.hpp"
#include <windows.h>
#include <fstream>
#include <iostream>
#include <map>
namespace {
struct Saved { unsigned direction,state; };
class Host {
public:
    na_adapter_manifest manifest{};oss2048::Game game;unsigned seed=1,fault=0,at=3;bool qaRole=true,stale=false;std::string priorBoard;std::map<std::uint64_t,Saved> receipts;
    na_status exchange(const na_command_packet& p,na_command_reply& r) {
        r={};r.struct_size=sizeof(r);r.identity=p.identity;r.request_id=p.request_id;r.action_id=p.action_id;r.state=NA_OUTCOME_UNKNOWN;
        if(p.struct_size!=sizeof(p)||!p.request_id||p.parameter_count>NA_MAX_PARAMETERS||!std::memchr(p.command,0,64)||!std::memchr(p.capability,0,64)||!std::memchr(p.adapter_id,0,64)) return NA_INVALID_ARGUMENT;
        if(p.identity.host_id!=manifest.host_id||p.identity.instance_id!=manifest.instance_id||p.identity.world_generation!=manifest.world_generation) return NA_STALE_WORLD;
        if(p.identity.session_id!=1||p.identity.agent_id!=1||std::strcmp(p.adapter_id,manifest.adapter_id)) return NA_INVALID_ARGUMENT;
        std::uint64_t now;na_monotonic_ns(&now);if(now>=p.deadline_monotonic_ns) return NA_DEADLINE_EXCEEDED;
        if(p.operation==NA_ADAPTER_OBSERVE) {
            if(p.parameter_count||std::strcmp(p.command,"inspect")) return NA_INVALID_ARGUMENT;
            auto code=game.exchange(p,r);if(code) return code;
            if(stale) { std::strcpy(r.values[5].value.text,priorBoard.c_str());stale=false; }
            if(qaRole) { auto& v=r.values[r.value_count++];std::strcpy(v.name,"qa_seed");v.value.kind=NA_INT;v.value.integer=seed; }return NA_OK;
        }
        if(!p.action_id) return NA_INVALID_ARGUMENT;
        if(!std::strcmp(p.command,"set_fault")) {
            if(!qaRole) return NA_PERMISSION_DENIED;
            if(p.operation!=NA_ADAPTER_EXECUTE||std::strcmp(p.capability,"qa.fault")||p.parameter_count!=1||!std::memchr(p.parameters[0].name,0,64)||std::strcmp(p.parameters[0].name,"mode")||p.parameters[0].value.kind!=NA_INT||p.parameters[0].value.integer<0||p.parameters[0].value.integer>5||game.moves) return NA_INVALID_ARGUMENT;
            fault=static_cast<unsigned>(p.parameters[0].value.integer);
        } else if(!std::strcmp(p.command,"truth")) {
            if(!qaRole) return NA_PERMISSION_DENIED;
            if(p.operation!=NA_ADAPTER_EXECUTE||std::strcmp(p.capability,"qa.truth")||p.parameter_count) return NA_INVALID_ARGUMENT;
            r.value_count=1;std::strcpy(r.values[0].name,"qa_seed");r.values[0].value.kind=NA_INT;r.values[0].value.integer=seed;
        } else if(!std::strcmp(p.command,"move")) {
            if(p.operation!=NA_ADAPTER_EXECUTE||std::strcmp(p.capability,"puzzle.slide")||p.parameter_count!=1||!std::memchr(p.parameters[0].name,0,64)||std::strcmp(p.parameters[0].name,"direction")||p.parameters[0].value.kind!=NA_INT||p.parameters[0].value.integer<0||p.parameters[0].value.integer>3) return NA_INVALID_ARGUMENT;
            const auto direction=static_cast<unsigned>(p.parameters[0].value.integer);auto found=receipts.find(p.action_id);
            if(found!=receipts.end()) { if(found->second.direction!=direction) return NA_CONFLICT;r.confirmed=1;r.state=found->second.state;return NA_OK; }
            if(receipts.size()>=128) return NA_BACKPRESSURE;
            const bool inject=game.moves+1==at;if(inject&&fault==4) return NA_INTERNAL_ERROR;
            char board[NA_TEXT_BYTES]{};game.text(board);priorBoard=board;auto code=game.exchange(p,r);if(code) return code;
            if(inject&&fault==1) game.score+=4;
            if(inject&&fault==2) { auto legal=game.legal();unsigned d=0;while(d<4&&!(legal&(1u<<d))) ++d;if(d<4) game.step(d); }
            if(inject&&fault==3) stale=true;
            receipts.emplace(p.action_id,Saved{direction,NA_SUCCEEDED});
            // Effect happened, reply is late: controller preserves unknown outcome.
            if(inject&&fault==5) Sleep(1200);
        } else return NA_UNKNOWN_CAPABILITY;
        r.confirmed=1;r.state=NA_SUCCEEDED;return NA_OK;
    }
};
}
int main(int argc,char** argv) {
    try {
        std::string path,role="qa",gap;unsigned seed=1,at=3;
        for(int i=1;i<argc;++i) { std::string a=argv[i];if(i+1>=argc) return 2;std::string v=argv[++i];if(a=="--manifest") path=v;else if(a=="--role") role=v;else if(a=="--seed") seed=std::stoul(v);else if(a=="--at") at=std::stoul(v);else if(a=="--gap") gap=v;else return 2; }
        if((role!="qa"&&role!="player")||!seed||at>100) return 2;
        std::ifstream input(path,std::ios::binary);auto m=native_agent_c::read_manifest(input);m.instance_id=(std::uint64_t(GetCurrentProcessId())<<32)^GetTickCount64();if(!m.instance_id) m.instance_id=1;
        if(role=="player") { m.granted_permissions=NA_PLAYER;m.mapping_count=1;m.observation_count=6; }
        if(gap=="observation") m.features&=~NA_HOST_OBSERVE;else if(gap=="results") m.features&=~NA_HOST_RESULTS;else if(gap=="control") m.mapping_count=1;else if(gap=="truth") m.observation_count=6;else if(!gap.empty()) return 2;
        oss2048::prime();oss2048::game_srand(seed);Host host;host.manifest=m;host.seed=seed;host.at=at;host.qaRole=role=="qa";
        std::cout<<"NAD1 "<<native_agent_c::packet_hex(&m,sizeof(m))<<'\n';std::cout.flush();
        while(std::cin.peek()!=std::char_traits<char>::eof()) { na_command_packet p{};if(!native_agent_c::read_packet(std::cin,p)) return 2;na_command_reply r{};r.transport_status=host.exchange(p,r);native_agent_c::write_reply(std::cout,r);if(!std::cout) return 3; }return 0;
    } catch(const std::exception& e) { std::cerr<<"QA game: "<<e.what()<<'\n';return 2; }
}
