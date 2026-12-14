// N20 adapter only. MIT2048 mechanics and the frozen Agent core are unchanged.
#include <native_agent/adapter.hpp>
#include "../oss-2048/game.hpp"
#include <windows.h>
#include <fstream>
#include <iostream>
#include <vector>

namespace {
bool same(const na_identity& a,const na_identity& b) {
    return a.host_id==b.host_id&&a.instance_id==b.instance_id&&a.world_generation==b.world_generation&&a.session_id==b.session_id&&a.agent_id==b.agent_id;
}
struct Receipt { na_command_packet packet{}; unsigned state=NA_RUNNING; std::uint64_t revision=1; };
class Host {
public:
    na_adapter_manifest manifest;
    oss2048::Game game;
    std::vector<Receipt> receipts;
    bool deferred;
    Host(na_adapter_manifest m,bool d):manifest(m),deferred(d) { receipts.reserve(128); }
    na_status exchange(const na_command_packet& p,na_command_reply& r) {
        r={};r.struct_size=sizeof(r);r.identity=p.identity;r.request_id=p.request_id;r.action_id=p.action_id;r.state=NA_OUTCOME_UNKNOWN;
        if(p.struct_size!=sizeof(p)||!p.request_id||p.parameter_count>NA_MAX_PARAMETERS||!std::memchr(p.command,0,64)||!std::memchr(p.capability,0,64)||!std::memchr(p.adapter_id,0,64)) return NA_INVALID_ARGUMENT;
        if(p.identity.host_id!=manifest.host_id||p.identity.instance_id!=manifest.instance_id||p.identity.world_generation!=manifest.world_generation) return NA_STALE_WORLD;
        if(!p.identity.session_id||!p.identity.agent_id||std::strcmp(p.adapter_id,manifest.adapter_id)) return NA_INVALID_ARGUMENT;
        std::uint64_t now=0;na_monotonic_ns(&now);if(now>=p.deadline_monotonic_ns) return NA_DEADLINE_EXCEEDED;
        if(p.operation==NA_ADAPTER_OBSERVE) {
            if(p.parameter_count||std::strcmp(p.command,manifest.observe_command)) return NA_INVALID_ARGUMENT;
            return game.exchange(p,r);
        }
        const auto& map=manifest.mappings[0];
        if(!p.action_id||std::strcmp(p.capability,map.capability.name)) return NA_UNKNOWN_CAPABILITY;
        Receipt* saved=nullptr;
        for(auto& row:receipts) if(row.packet.action_id==p.action_id&&same(row.packet.identity,p.identity)) saved=&row;
        if(p.operation==NA_ADAPTER_EXECUTE) {
            if(std::strcmp(p.command,map.execute_command)||p.parameter_count!=1||!std::memchr(p.parameters[0].name,0,64)||std::strcmp(p.parameters[0].name,"direction")||p.parameters[0].value.kind!=NA_INT||p.parameters[0].value.integer<0||p.parameters[0].value.integer>3) return NA_INVALID_ARGUMENT;
            if(saved) {
                if(!map.capability.idempotency||saved->packet.parameters[0].value.integer!=p.parameters[0].value.integer) return NA_CONFLICT;
            } else {
                if(receipts.size()==128) return NA_BACKPRESSURE;
                receipts.push_back({p,NA_RUNNING,1});saved=&receipts.back();
                if(!deferred) { na_command_reply ignored{};const auto code=game.exchange(p,ignored);saved->state=code?NA_FAILED:NA_SUCCEEDED;++saved->revision; }
            }
        } else if(p.operation==NA_ADAPTER_QUERY) {
            if(!(manifest.features&NA_HOST_QUERY)) return NA_UNSUPPORTED;
            if(p.parameter_count||std::strcmp(p.command,map.query_command)) return NA_INVALID_ARGUMENT;
            if(!saved) return NA_OK;
            if(saved->state==NA_RUNNING) {
                na_command_reply ignored{};const auto code=now>=saved->packet.deadline_monotonic_ns?static_cast<na_status>(NA_DEADLINE_EXCEEDED):game.exchange(saved->packet,ignored);
                saved->state=code?NA_FAILED:NA_SUCCEEDED;++saved->revision;
            }
        } else if(p.operation==NA_ADAPTER_CANCEL) {
            if(p.parameter_count||std::strcmp(p.command,map.cancel_command)) return NA_INVALID_ARGUMENT;
            if(!saved) return NA_OK;
            if(saved->state==NA_RUNNING) { saved->state=NA_CANCELLED;++saved->revision; }
        } else return NA_UNSUPPORTED;
        r.confirmed=1;r.state=saved->state;r.sequence=saved->revision;return NA_OK;
    }
};
}
int main(int argc,char** argv) {
    try {
        std::string path;unsigned seed=1;bool deferred=false,noquery=false,nonidem=false;
        for(int i=1;i<argc;++i) {
            const std::string arg=argv[i];
            if(arg=="--manifest"&&i+1<argc) path=argv[++i];
            else if(arg=="--seed"&&i+1<argc) seed=static_cast<unsigned>(std::stoul(argv[++i]));
            else if(arg=="--deferred") deferred=true;
            else if(arg=="--no-query") noquery=true;
            else if(arg=="--non-idempotent") nonidem=true;
            else return 2;
        }
        std::ifstream input(path,std::ios::binary);auto m=native_agent_c::read_manifest(input);
        // The supplied file is configuration, never a claim about a live process.
        m.instance_id=(static_cast<std::uint64_t>(GetCurrentProcessId())<<32)^GetTickCount64();if(!m.instance_id) m.instance_id=1;
        if(noquery) { m.features&=~NA_HOST_QUERY;m.mappings[0].capability.supports_query=0;m.mappings[0].query_command[0]=0; }
        if(nonidem) { m.features&=~NA_HOST_IDEMPOTENT;m.mappings[0].capability.idempotency=0; }
        na_adapter_report report{};report.struct_size=sizeof(report);native_agent_c::check(na_adapter_preflight(&m,NA_GAMER_DIRECTION,&report));
        oss2048::prime();oss2048::game_srand(seed);Host host(m,deferred);
        // Versioned discovery is emitted by this live game, before NAP1 requests.
        std::cout<<"NAD1 "<<native_agent_c::packet_hex(&m,sizeof(m))<<'\n';std::cout.flush();
        while(std::cin.peek()!=std::char_traits<char>::eof()) {
            na_command_packet p{};if(!native_agent_c::read_packet(std::cin,p)) return 2;
            na_command_reply r{};r.transport_status=host.exchange(p,r);native_agent_c::write_reply(std::cout,r);if(!std::cout) return 3;
        }
        return 0;
    } catch(const std::exception& e) { std::cerr<<"command adapter startup failed: "<<e.what()<<'\n';return 2; }
}
