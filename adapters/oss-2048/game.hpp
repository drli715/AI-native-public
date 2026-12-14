#pragma once
#include <native_agent/lifecycle.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>
#include <stdexcept>
// MIT upstream mechanics are included verbatim. RNG isolation belongs to this
// game adapter, so paired runs do not depend on owner-thread interleavings.
namespace oss2048 {
inline thread_local std::uint32_t random_state=20261019;
inline int game_rand() { random_state=random_state*1664525u+1013904223u; return static_cast<int>((random_state>>1)&0x7fffffffu); }
inline void game_srand(std::time_t seed) { random_state=static_cast<std::uint32_t>(seed); }
inline std::time_t game_time(std::time_t*) { return 20261019; }
#define SIZE 4
#define rand game_rand
#define srand game_srand
#define time game_time
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable:4702) // Fixed upstream C has an unreachable fallback return.
#endif
#include "upstream/rules.inc"
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#undef rand
#undef srand
#undef time
#undef SIZE
inline void prime() { std::uint8_t board[4][4]{}; initBoard(board); }
struct SemanticSnapshot {
    std::uint64_t sequence=0,sampled_monotonic_ns=0,moves=0,episodes=0;
    std::uint32_t score=0,legal=0,maximum=0; char board[NA_TEXT_BYTES]{};
};
inline na_observation semantic_observation(const na_identity& identity,const SemanticSnapshot& state) {
    na_observation out{}; out.struct_size=sizeof(out); out.protocol={1,0,0,0}; out.identity=identity;
    out.sequence=state.sequence; out.sampled_monotonic_ns=state.sampled_monotonic_ns; out.permissions=NA_PLAYER; out.state_count=6;
    const char* names[]={"score","legal","moves","episode","maximum","board"};
    const std::int64_t values[]={state.score,state.legal,static_cast<std::int64_t>(state.moves),static_cast<std::int64_t>(state.episodes),state.maximum};
    for(unsigned i=0;i<6;++i) { std::strcpy(out.state[i].name,names[i]); out.state[i].value.kind=i==5?NA_TEXT:NA_INT; if(i<5) out.state[i].value.integer=values[i]; }
    std::strcpy(out.state[5].value.text,state.board); return out;
}
class Game {
public:
    Game() { initBoard(board_); }
    std::uint64_t moves=0,episodes=1;
    std::uint32_t score=0;
    unsigned legal() const {
        unsigned mask=0;
        for(unsigned i=0;i<4;++i) { std::uint8_t copy[4][4]; std::memcpy(copy,board_,sizeof(copy)); auto points=score; if(move(copy,points,i)) mask|=1u<<i; }
        return mask;
    }
    unsigned choose() const {
        unsigned best=0; std::int64_t merit=-1;
        for(unsigned i=0;i<4;++i) { std::uint8_t copy[4][4]; std::memcpy(copy,board_,sizeof(copy)); auto points=score;
            if(move(copy,points,i)) { const auto v=std::int64_t(countEmpty(copy))*100+points-score; if(v>merit) { merit=v; best=i; } }
        }
        return best;
    }
    bool step(unsigned d) { if(d>3||!move(board_,score,d)) return false; addRandom(board_); ++moves; return true; }
    void restart() { initBoard(board_); score=0; ++episodes; }
    std::uint64_t fingerprint() const { std::uint64_t h=1469598103934665603ULL; for(const auto& column:board_) for(auto v:column) h=(h^v)*1099511628211ULL; return h; }
    unsigned maximum() const { unsigned m=0; for(const auto& column:board_) for(auto v:column) if(v>m) m=v; return m?1u<<m:0; }
    void text(char* out) const { unsigned k=0; for(unsigned y=0;y<4;++y) for(unsigned x=0;x<4;++x) k+=static_cast<unsigned>(std::sprintf(out+k,"%02x",board_[x][y])); }
    SemanticSnapshot snapshot() {
        SemanticSnapshot out; out.sequence=++sequence_; na_monotonic_ns(&out.sampled_monotonic_ns);
        out.score=score; out.legal=legal(); out.moves=moves; out.episodes=episodes; out.maximum=maximum(); text(out.board); return out;
    }
    na_status exchange(const na_command_packet& p,na_command_reply& r) {
        r={}; r.struct_size=sizeof(r); r.identity=p.identity; r.request_id=p.request_id; r.action_id=p.action_id; r.state=NA_OUTCOME_UNKNOWN;
        if(p.struct_size<sizeof(p)||!p.request_id||p.parameter_count>NA_MAX_PARAMETERS||!std::memchr(p.command,0,sizeof(p.command))) return NA_INVALID_ARGUMENT;
        if(p.operation==NA_ADAPTER_OBSERVE&&std::strcmp(p.command,"inspect")==0) {
            r.sequence=++sequence_; na_monotonic_ns(&r.sampled_monotonic_ns); r.value_count=6;
            const char* names[]={"score","legal","moves","episode","maximum","board"};
            const std::int64_t ints[]={score,legal(),static_cast<std::int64_t>(moves),static_cast<std::int64_t>(episodes),maximum()};
            for(unsigned i=0;i<6;++i) { std::strcpy(r.values[i].name,names[i]); r.values[i].value.kind=i==5?NA_TEXT:NA_INT; if(i<5) r.values[i].value.integer=ints[i]; }
            text(r.values[5].value.text);
        } else if(p.operation==NA_ADAPTER_EXECUTE&&std::strcmp(p.command,"move")==0) {
            if(p.parameter_count!=1||!std::memchr(p.parameters[0].name,0,sizeof(p.parameters[0].name))||std::strcmp(p.parameters[0].name,"direction")||p.parameters[0].value.kind!=NA_INT||p.parameters[0].value.integer<0||p.parameters[0].value.integer>3) return NA_INVALID_ARGUMENT;
            if(!step(static_cast<unsigned>(p.parameters[0].value.integer))) return NA_CONFLICT;
        } else if(p.operation==NA_ADAPTER_EXECUTE&&std::strcmp(p.command,"restart")==0) {
            if(legal()!=0) return NA_CONFLICT;
            restart();
        } else return NA_UNSUPPORTED;
        r.confirmed=1; r.state=NA_SUCCEEDED; return NA_OK;
    }
private:
    static bool move(std::uint8_t b[4][4],std::uint32_t& s,unsigned d) { switch(d) { case 0:return moveUp(b,&s); case 1:return moveLeft(b,&s); case 2:return moveDown(b,&s); case 3:return moveRight(b,&s); default:return false; } }
    std::uint8_t board_[4][4]{}; std::uint64_t sequence_=0;
};
inline na_host_config config(unsigned host=1) {
    na_host_config c{}; c.struct_size=sizeof(c); c.entity_count=8;
    for(unsigned i=0;i<8;++i) c.entities[i]={101+i,1+i};
    auto& m=c.manifest; m.struct_size=sizeof(m); m.schema_major=1; m.directions=NA_GAMER_DIRECTION; m.features=NA_HOST_OBSERVE|NA_HOST_RESULTS|NA_HOST_LIFECYCLE;
    m.granted_permissions=3; m.transport_kind=1; m.observation_thread=NA_HOST_MAIN_THREAD; m.host_id=host; m.instance_id=2; m.world_generation=3; m.max_observation_age_ns=1000000000; m.coordinate_scale=1;
    std::strcpy(m.adapter_id,"oss_2048"); std::strcpy(m.game_build,"2048.c-1.0.3-90343eb"); std::strcpy(m.host_protocol,"NAP1"); std::strcpy(m.observe_command,"inspect"); std::strcpy(m.coordinate_frame,"non_spatial");
    m.mapping_count=2;
    for(unsigned i=0;i<2;++i) { auto& map=m.mappings[i]; map.directions=2; map.capability.struct_size=sizeof(map.capability); map.capability.required_permissions=1; map.capability.execution_thread=1;
        std::strcpy(map.capability.name,i?"tiles.restart":"tiles.move"); std::strcpy(map.execute_command,i?"restart":"move"); }
    auto& move=m.mappings[0]; move.capability.parameter_count=1; auto& parameter=move.capability.parameters[0]; std::strcpy(parameter.name,"direction"); parameter.kind=NA_INT; parameter.required=1; parameter.integer_max=3; std::strcpy(move.argument_names[0],"direction");
    m.observation_count=6; const char* names[]={"score","legal","moves","episode","maximum","board"};
    for(unsigned i=0;i<6;++i) { auto& o=m.observations[i]; std::strcpy(o.source,names[i]); std::strcpy(o.target,names[i]); o.kind=i==5?NA_TEXT:NA_INT; o.permissions=1; o.required=1; }
    m.requirement_count=1; std::strcpy(m.requirements[0].capability,"tiles.move"); m.requirements[0].directions=2; return c;
}
}
