#include "adapter.hpp"
#include "game.hpp"
#include <vector>
#include <string>
#include <iostream>
// Independent native game process. Dedup/query/cancel live in the adapter;
// upstream mechanics and the engine-independent core are unchanged.
namespace {
bool identity_equal(const na_identity& a,const na_identity& b) { return a.host_id==b.host_id&&a.instance_id==b.instance_id&&a.world_generation==b.world_generation&&a.session_id==b.session_id&&a.agent_id==b.agent_id; }
struct Receipt { na_command_packet packet{}; unsigned state=NA_RUNNING; std::uint64_t revision=1; };
class Host {
public:
    Host(bool idem,bool query,bool deferred):idempotent(idem),queryable(query),defer(deferred) { receipts.reserve(128); }
    na_status exchange(const na_command_packet& p,na_command_reply& r) {
        r={}; r.struct_size=sizeof(r); r.identity=p.identity; r.request_id=p.request_id; r.action_id=p.action_id; r.state=NA_OUTCOME_UNKNOWN;
        if(p.struct_size<sizeof(p)||p.parameter_count>NA_MAX_PARAMETERS||!p.request_id||!std::memchr(p.command,0,NA_NAME_BYTES)||!std::memchr(p.capability,0,NA_NAME_BYTES)) return NA_INVALID_ARGUMENT;
        std::uint64_t clock=0; na_monotonic_ns(&clock); if(clock>=p.deadline_monotonic_ns) return NA_DEADLINE_EXCEEDED;
        if(p.operation!=NA_ADAPTER_OBSERVE&&!p.action_id) return NA_INVALID_ARGUMENT;
        if((p.operation==NA_ADAPTER_QUERY&&std::strcmp(p.command,"lookup"))||(p.operation==NA_ADAPTER_CANCEL&&std::strcmp(p.command,"stop"))) return NA_UNKNOWN_CAPABILITY;
        if(p.identity.host_id!=1||p.identity.instance_id!=2||p.identity.world_generation!=3) return NA_STALE_WORLD;
        if(p.operation==NA_ADAPTER_OBSERVE) return game.exchange(p,r);
        Receipt* saved=nullptr;
        for(auto& entry:receipts) if(entry.packet.action_id==p.action_id&&identity_equal(entry.packet.identity,p.identity)) saved=&entry;
        if(p.operation==NA_ADAPTER_EXECUTE) {
            if(saved&&idempotent) {
                if(std::strcmp(saved->packet.capability,p.capability)||saved->packet.parameter_count!=p.parameter_count||std::memcmp(saved->packet.parameters,p.parameters,sizeof(p.parameters))) return NA_CONFLICT;
            } else {
                if(receipts.size()==128) return NA_BACKPRESSURE;
                receipts.push_back({p,NA_RUNNING,1}); saved=&receipts.back();
                if(!defer) { const auto code=game.exchange(p,r); if(code) { saved->state=NA_FAILED; return code; } saved->state=NA_SUCCEEDED; ++saved->revision; }
            }
        } else if(p.operation==NA_ADAPTER_QUERY) {
            if(!queryable) return NA_UNSUPPORTED;
            if(!saved) return NA_OK;
            if(saved->state==NA_RUNNING) {
                na_command_reply result{}; const auto code=clock>=saved->packet.deadline_monotonic_ns?static_cast<na_status>(NA_DEADLINE_EXCEEDED):game.exchange(saved->packet,result);
                saved->state=code?NA_FAILED:NA_SUCCEEDED; ++saved->revision;
            }
        } else if(p.operation==NA_ADAPTER_CANCEL) {
            if(!saved) return NA_OK;
            if(saved->state==NA_RUNNING) { saved->state=NA_CANCELLED; ++saved->revision; }
        } else return NA_UNSUPPORTED;
        r={}; r.struct_size=sizeof(r); r.identity=p.identity; r.request_id=p.request_id; r.action_id=p.action_id;
        r.confirmed=1; r.state=saved->state; r.sequence=saved->revision; return NA_OK;
    }
    bool idempotent,queryable,defer; oss2048::Game game; std::vector<Receipt> receipts;
};
}
int main(int argc,char** argv) {
    bool idem=false,query=true,deferred=false,manifest=false; unsigned seed=1;
    for(int i=1;i<argc;++i) { const std::string arg=argv[i];
        if(arg=="--idempotent") idem=true;
        else if(arg=="--no-query") query=false;
        else if(arg=="--deferred") deferred=true;
        else if(arg=="--manifest") manifest=true;
        else if(arg=="--seed"&&i+1<argc) seed=static_cast<unsigned>(std::stoul(argv[++i]));
        else return 2;
    }
    if(manifest) {
        auto c=oss2048::config(); c.manifest.features|=NA_HOST_CANCEL;
        if(idem) c.manifest.features|=NA_HOST_IDEMPOTENT;
        if(query) c.manifest.features|=NA_HOST_QUERY;

        auto& map=c.manifest.mappings[0]; map.capability.idempotency=idem?1u:0u; map.capability.supports_query=query?1u:0u;
        if(query) std::strcpy(map.query_command,"lookup");
        std::strcpy(map.cancel_command,"stop"); std::strcpy(c.manifest.game_build,"2048.c-90343eb-actions-v1");
        std::cout.write(reinterpret_cast<const char*>(&c),sizeof(c)); return 0;
    }
    oss2048::prime(); oss2048::game_srand(seed); Host host(idem,query,deferred);
    while(std::cin.peek()!=std::char_traits<char>::eof()) {
        na_command_packet p{}; if(!native_agent_c::read_packet(std::cin,p)) return 2;
        na_command_reply r{}; r.transport_status=host.exchange(p,r); native_agent_c::write_reply(std::cout,r); if(!std::cout) return 3;
    }
    return 0;
}

