#include "npc.h"
#include <cmath>
#include <algorithm>
namespace {
bool view(const VnView* v) noexcept {
    if(!v || v->size!=sizeof(*v) || v->version!=1 || v->role<1 || v->role>4 || !v->world || !v->character || !v->uid || (v->flags&~31ull) || v->now_ns<v->sampled_ns || v->now_ns-v->sampled_ns>500000000 || !std::isfinite(v->health) || v->health<0) return false;
    for(unsigned i=0;i<3;++i) if(!std::isfinite(v->position[i]) || !std::isfinite(v->home[i]) || ((v->flags&2) && !std::isfinite(v->peer[i]))) return false;
    for(unsigned i=0;i<4;++i) { if(!v->roster[i]) return false; for(unsigned j=0;j<i;++j) if(v->roster[i]==v->roster[j]) return false; }
    return v->roster[v->role-1]==v->character && (!(v->flags&2) || v->peer_uid);
}
bool memory(const VnMemory* m) noexcept {
    if(!m || !m->w[0] || !m->w[1] || m->w[2]<1 || m->w[2]>4 || m->w[4]>10000 || m->w[5]!=m->w[4] || (m->w[6] && m->w[6]!=m->w[5]) || m->w[7]>1 || (m->w[7] && !m->w[6]) || m->w[12]>9 || m->w[15]>1 || m->w[20]!=1) return false;
    for(unsigned i=16;i<20;++i) if(m->w[i]>100) return false;
    return true;
}
bool identity(const VnView* v,const VnMemory* m) noexcept { return view(v) && memory(m) && v->world==m->w[0] && v->character==m->w[1] && v->role==m->w[2]; }
std::uint64_t hash(const VnEvent& e) noexcept {
    const std::uint64_t a[]{e.size,e.kind,e.id,e.world,e.character,e.source_role,e.source_character,e.recipient_role,e.value,e.deadline};
    std::uint64_t h=14695981039346656037ull;
    for(auto n:a) for(unsigned j=0;j<8;++j) {h^=(n>>(j*8))&255;h*=1099511628211ull;}
    return h;
}
}
VN_EXPORT std::uint64_t vn_abi() noexcept { return (1ull<<48)|(216ull<<32)|(1280ull<<16)|56; }
VN_EXPORT std::uint32_t vn_init(const VnView* v,VnMemory* m) noexcept {
    if(!view(v)||!m) return 1;
    VnMemory n{};n.w[0]=v->world;n.w[1]=v->character;n.w[2]=v->role;n.w[11]=7000+v->role;n.w[12]=9;n.w[20]=1;
    *m=n;return 0;
}
VN_EXPORT std::uint32_t vn_validate(const VnView* v,const VnMemory* m) noexcept { return identity(v,m) && !m->w[6] && !m->w[7] ? 0u:5u; }
VN_EXPORT std::uint32_t vn_apply(const VnView* v,const VnEvent* e,VnMemory* m) noexcept {
    if(!identity(v,m)||!e || e->size!=sizeof(*e) || !e->id || e->kind<1 || e->kind>9) return 1;
    if(e->world!=v->world || e->character!=v->character || e->recipient_role!=v->role || e->source_role<1 || e->source_role>4 || v->roster[e->source_role-1]!=e->source_character) return 5;
    if(e->deadline<v->tick) return 4;
    const auto slot=32+(e->id%64)*2;const auto h=hash(*e);
    if(m->w[slot]==e->id) return m->w[slot+1]==h?2u:3u;
    if(m->w[3]>=64 && e->id<=m->w[3]-64) return 4;
    if((e->kind==1 && v->role!=1 && v->role!=4) || (e->kind==2 && v->role!=2) || (e->kind==3 && v->role!=3) || (e->kind==8 && v->role!=4) || (e->kind==6 && e->source_role!=v->role)) return 5;
    if((e->kind!=9 && e->value>100) || (e->kind==9 && (v->role!=1 || !e->value))) return 5;
    if(m->w[7] || (m->w[6] && e->kind!=5 && e->kind!=6 && e->kind!=7 && e->kind!=9)) return 7;
    m->w[slot]=e->id;m->w[slot+1]=h;m->w[3]=std::max(m->w[3],e->id);++m->w[8];
    if(e->kind==6) m->w[13]=e->value;
    else if(e->kind==7) m->w[15+e->source_role]=e->value;
    else if(e->kind==9){m->w[21]=e->value;m->w[22]=e->deadline;}
    else {m->w[12]=e->kind;if(e->kind==5){m->w[21]=0;m->w[22]=0;m->w[24]=0;m->w[25]=0;}}
    return 0;
}
VN_EXPORT std::uint32_t vn_choose(const VnView* v,VnMemory* m,VnCommand* c) noexcept {
    if(!identity(v,m)||!c) return 1;
    if(m->w[6] || m->w[7]) return 7;
    if(m->w[4]>=10000) return 6;
    if(!(v->flags&1)) return 5;
    VnCommand n{};n.size=sizeof(n);n.id=m->w[4]+1;
    const auto intent=m->w[12];
    auto move=[&](double x,double y,std::uint64_t kind){const double d=std::hypot(x,y);if(d<0.001){x=1;y=0;}else{x/=d;y/=d;}n.kind=kind;n.direction[0]=x;n.direction[1]=y;};
    if(intent==5) { /* Explicit stop overrides all autonomous behavior. */ }
    else if(v->flags&16)return 8;
    else if(v->health<=65 && v->potions && v->tick>=m->w[25]){n.kind=5;}
    else if(v->health<=85 && v->food && !(v->flags&12) && v->tick>=m->w[24]){n.kind=5;n.peer=1;}
    else if(v->flags&4){
        if(v->role==1 && (v->flags&2)){
            const double x=v->peer[0]-v->position[0],y=v->peer[1]-v->position[1],z=v->peer[2]-v->position[2]-0.5,d=std::sqrt(x*x+y*y+z*z);
            if(std::hypot(x,y)<=4.5 && d>0.001){n.kind=2;n.peer=v->peer_uid;n.direction[0]=x/d;n.direction[1]=y/d;n.direction[2]=z/d;}
            else move(x,y,1);
        }else{
            double x=(v->flags&2)?v->position[0]-v->peer[0]:v->position[0]-v->home[0];
            double y=(v->flags&2)?v->position[1]-v->peer[1]:v->position[1]-v->home[1];
            if(std::hypot(v->position[0]-v->home[0],v->position[1]-v->home[1])>18){x=v->home[0]-v->position[0];y=v->home[1]-v->position[1];}
            move(x,y,7);
        }
    }else if(intent==1){
        const double x=v->home[0]+(m->w[15]?-1.5:1.5)-v->position[0],y=v->home[1]-v->position[1];if(std::hypot(x,y)>0.25)move(x,y,1);
    }else if(intent==8){if(!(v->flags&2))return 5;n.kind=6;n.peer=v->peer_uid;
    }else if(intent==2||intent==3){if(!(v->flags&2)||(intent==2?!v->food:!v->potions))return 5;n.kind=intent==2?3:4;n.peer=v->peer_uid;
    }else if(intent==4){if(!v->potions)return 5;n.kind=5;
    }else if(std::hypot(v->home[0]-v->position[0],v->home[1]-v->position[1])>3){move(v->home[0]-v->position[0],v->home[1]-v->position[1],1);
    }else return 8;
    if(n.kind==5){if(n.peer==1)m->w[24]=v->tick+300;else m->w[25]=v->tick+60;}
    ++m->w[4];m->w[5]=n.id;m->w[6]=n.id;m->w[23]=n.kind;*c=n;return 0;
}
VN_EXPORT std::uint32_t vn_result(VnMemory* m,std::uint64_t id,std::uint32_t result) noexcept {
    if(!memory(m)||!id||id!=m->w[6]||result>3) return 1;
    if(m->w[7]) return 7;
    if(result==2){m->w[7]=1;return 0;}
    if(m->w[12]==1 && m->w[23]==1 && result==1)m->w[15]^=1;
    m->w[6]=0;m->w[12]=9;m->w[23]=0;return 0;
}
VN_EXPORT std::uint32_t vn_read(const VnView* v,const VnMemory* m,std::uint64_t role,std::uint64_t character,std::uint64_t scope,std::uint64_t subject,std::uint64_t* out) noexcept {
    if(!identity(v,m)||!out||role<1||role>4||v->roster[role-1]!=character||scope>2) return 5;
    if(scope && (role!=v->role || character!=v->character)) return 5;
    if(scope==2 && (subject<1||subject>4))return 1;
    *out=scope==0?m->w[13]:scope==1?m->w[11]:m->w[15+subject];return 0;
}
