#include "teammate.h"
#include <cmath>
#include <limits>

namespace {
constexpr std::uint32_t max_actions=4096;
bool finite3(const double* p) noexcept {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}
bool view_ok(const VtView* v) noexcept {
    return v && v->size==sizeof(VtView) && v->version==1 && !(v->flags&~31u)
        && !(v->blocked&~255u) && v->world && v->uid && v->leader_uid
        && v->uid!=v->leader_uid && v->now_ns>=v->sampled_ns
        && v->now_ns-v->sampled_ns<=500000000 && finite3(v->position)
        && std::isfinite(v->health) && v->health>=0
        && (!(v->flags&8) || ((v->flags&6)==6 && finite3(v->leader)))
        && (!(v->flags&16) || (v->target_uid && v->target_uid!=v->uid
            && v->target_uid!=v->leader_uid && finite3(v->target)
            && std::isfinite(v->target_health) && v->target_health>=0));
}
bool memory_ok(const VtMemory* m) noexcept {
    return m && m->initialized==1 && m->world && m->uid && m->leader_uid
        && m->mode<=5 && m->owner<=1 && m->online<=1 && m->unknown<=1
        && m->actions<=max_actions && m->action_id==m->actions
        && (!m->pending || m->pending==m->action_id)
        && (!m->unknown || m->pending) && finite3(m->last_position);
}
bool identity(const VtView& v, const VtMemory& m) noexcept {
    return v.world==m.world && v.uid==m.uid && v.leader_uid==m.leader_uid;
}
bool same_event(const VtEvent& a, const VtEvent& b) noexcept {
    return a.size==b.size && a.kind==b.kind && a.id==b.id && a.world==b.world
        && a.uid==b.uid && a.actor_uid==b.actor_uid && a.deadline_tick==b.deadline_tick
        && a.goal[0]==b.goal[0] && a.goal[1]==b.goal[1] && a.goal[2]==b.goal[2];
}
double distance(const double* a,const double* b) noexcept {
    return std::hypot(a[0]-b[0],a[1]-b[1]);
}
void move(const VtView& v,VtMemory& m,VtCommand& c,const double* goal,bool recovery) noexcept {
    if (v.blocked==255) return;
    double x=goal[0]-v.position[0],y=goal[1]-v.position[1];
    const double n=std::hypot(x,y);
    if (!std::isfinite(n) || n<0.001) return;
    x/=n;y/=n;
    if (recovery) {
        constexpr double d=0.7071067811865475244;
        constexpr double dirs[8][2]{{0,1},{d,d},{1,0},{d,-d},{0,-1},{-d,-d},{-1,0},{-d,d}};
        unsigned best=0;double score=-2;
        for (unsigned i=0;i<8;++i) {
            const double s=x*dirs[i][0]+y*dirs[i][1];
            if (s>score){score=s;best=i;}
        }
        c.jump=((v.blocked&(1u<<best)) || m.stalls>=2)?1u:0u;
        if (m.stalls>=3) {
            const double sign=(m.turns++%2==0)?1.0:-1.0;
            const double old=x;x=-y*sign;y=old*sign;
            m.stalls=0;
        }
    }
    c.kind=1;c.direction[0]=x;c.direction[1]=y;
}
}
VT_EXPORT std::uint64_t vt_abi() noexcept {
    return (std::uint64_t{1}<<48)|(sizeof(VtView)<<32)|(sizeof(VtMemory)<<16)|sizeof(VtCommand);
}
VT_EXPORT std::uint32_t vt_init(const VtView* v,VtMemory* m) noexcept {
    if (!view_ok(v) || !m) return 1;
    if ((v->flags&6)!=6) return 5;
    VtMemory next{};
    next.world=v->world;next.uid=v->uid;next.leader_uid=v->leader_uid;
    next.owner=1;next.online=1;next.initialized=1;
    for (unsigned i=0;i<3;++i) next.last_position[i]=v->position[i];
    *m=next;return 0;
}
VT_EXPORT std::uint32_t vt_apply(const VtView* v,const VtEvent* e,VtMemory* m) noexcept {
    if (!view_ok(v) || !memory_ok(m) || !e || e->size!=sizeof(VtEvent)
        || !e->id || e->kind<1 || e->kind>8 || !finite3(e->goal)) return 1;
    if (!identity(*v,*m) || e->world!=m->world || e->uid!=m->uid
        || e->actor_uid!=m->leader_uid) return 5;
    if (e->id==m->event_id) return same_event(*e,m->last_event)?2u:3u;
    if (e->id<m->event_id || e->deadline_tick<v->tick) return 4;
    if (m->unknown) return 7;
    // Disconnect is a trusted local lifecycle event. Other orders require
    // a live, native verified party; remote packets cannot assert this flag.
    if (e->kind!=6 && (v->flags&6)!=6) return 5;
    if (!m->owner && e->kind!=8 && e->kind!=6) return 5;
    if (e->kind==7 && !m->owner) return 3;
    // Caller must first obtain a real native neutral/cancellation receipt.
    if ((e->kind==7 || e->kind==8) && m->pending) return 7;
    if (e->kind==8 && m->owner) return 3;
    VtMemory next=*m;
    next.event_id=e->id;next.last_event=*e;next.stalls=0;
    next.mode=e->kind<=5?e->kind:5;
    if (e->kind==6) next.online=0;
    else next.online=1;
    if (e->kind==7) next.owner=0;
    if (e->kind==8) next.owner=1;
    *m=next;return 0;
}
VT_EXPORT std::uint32_t vt_choose(std::uint32_t policy,const VtView* v,VtMemory* m,VtCommand* out) noexcept {
    if (policy>1 || !view_ok(v) || !memory_ok(m) || !out) return 1;
    if (!identity(*v,*m)) return 5;
    if (m->pending || m->unknown) return 7;
    VtCommand c{};c.size=sizeof(c);c.owner=m->owner;c.order_id=m->event_id;
    // A manual controller owns the character. This is no Agent dispatch.
    if (!m->owner) {*out=c;return 0;}
    if (m->actions>=max_actions) return 6;
    VtMemory next=*m;
    if (distance(v->position,next.last_position)<0.02 && next.action_id) {
        if (next.stalls<16) ++next.stalls;
    } else next.stalls=0;
    for (unsigned i=0;i<3;++i) next.last_position[i]=v->position[i];
    const bool permitted=(v->flags&7)==7 && next.online && next.mode && next.mode!=5;
    const bool fresh_order=next.last_event.deadline_tick>=v->tick;
    if (permitted && fresh_order) {
        if ((next.mode==2 || next.mode==3) && (v->flags&16) && v->target_health>0) {
            if (distance(v->position,v->target)<=2.4) {
                const double d[3]{v->target[0]-v->position[0],v->target[1]-v->position[1],v->target[2]-v->position[2]-0.5};
                const double n=std::sqrt(d[0]*d[0]+d[1]*d[1]+d[2]*d[2]);
                if (std::isfinite(n) && n>0.001) {
                    c.kind=2;c.target_uid=v->target_uid;
                    for (unsigned i=0;i<3;++i)c.direction[i]=d[i]/n;
                }
            } else if (next.mode==2 || ((v->flags&8) && distance(v->target,v->leader)<=8)) {
                move(*v,next,c,v->target,policy==0);
            }
        } else if (next.mode==4) {
            if (distance(v->position,next.last_event.goal)>1.1
                || std::abs(v->position[2]-next.last_event.goal[2])>3)
                move(*v,next,c,next.last_event.goal,policy==0);
        } else if ((v->flags&8) && distance(v->position,v->leader)>2.0) {
            move(*v,next,c,v->leader,policy==0);
        }
    }
    c.id=++next.action_id;++next.actions;next.pending=c.id;
    *m=next;*out=c;return 0;
}
VT_EXPORT std::uint32_t vt_result(VtMemory* m,std::uint64_t id,std::uint32_t result) noexcept {
    if (!memory_ok(m) || !id || result>2) return 1;
    if (id!=m->pending) return 3;
    if (result==2) {m->unknown=1;return 0;}
    m->unknown=0;m->pending=0;return 0;
}
