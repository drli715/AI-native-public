#include "gamer.h"
#include <cmath>

VG_EXPORT std::uint64_t vg_abi() noexcept {
    return (std::uint64_t{3} << 48) | (sizeof(VgView) << 32)
        | (sizeof(VgMemory) << 16) | sizeof(VgCommand);
}

namespace {
double distance(const double* a, const double* b) noexcept {
    return std::hypot(a[0] - b[0], a[1] - b[1]);
}
bool finite3(const double* a) noexcept {
    return std::isfinite(a[0]) && std::isfinite(a[1]) && std::isfinite(a[2]);
}
void move(const VgView& v, VgMemory& m, VgCommand& c,
          const double* goal, bool recovery) noexcept {
    double x = goal[0] - v.position[0], y = goal[1] - v.position[1];
    const double n = std::hypot(x, y);
    if (n < 0.01) return;
    x /= n; y /= n;
    if (recovery && v.family != 2) {
        constexpr double d=0.7071067811865475244;
        constexpr double directions[8][2]{{0,1},{d,d},{1,0},{d,-d},{0,-1},{-d,-d},{-1,0},{-d,d}};
        const unsigned blocked=(v.flags>>8)&255;
        if (blocked==255) return;
        unsigned desired=0;double best=-2;
        for (unsigned i=0;i<8;++i) {
            const double score=x*directions[i][0]+y*directions[i][1];
            if(score>best){best=score;desired=i;}
        }
        c.argument=((blocked&(1u<<desired)) || m.stalls>0) ? 1 : 0;
        if (m.stalls>=2) {
            const double sign=(m.turns++%2==0)?1.0:-1.0;
            const double old=x;x=-y*sign;y=old*sign;
            c.argument=1;m.stalls=0;
        }
    }
    c.kind = 1; c.direction[0] = x; c.direction[1] = y;
}
}

VG_EXPORT std::uint32_t vg_aim(const VgView* v, std::uint64_t target_uid,
                               double* direction) noexcept {
    if (!v || !direction || v->size!=sizeof(VgView) || v->version!=1
        || v->family!=2 || !target_uid || !finite3(v->position)) return 1;
    if (!(v->flags&8) || v->target_uid!=target_uid || v->target_health<=0) return 2;
    if (!finite3(v->target) || !std::isfinite(v->target_health)) return 1;
    const double delta[3]{v->target[0]-v->position[0],v->target[1]-v->position[1],v->target[2]+0.5-(v->position[2]+1.0)};
    const double n=std::sqrt(delta[0]*delta[0]+delta[1]*delta[1]+delta[2]*delta[2]);
    if (n<0.001) return 2;
    for (int i=0;i<3;++i) direction[i]=delta[i]/n;
    return 0;
}

VG_EXPORT std::uint32_t vg_choose(std::uint32_t policy, const VgView* view,
                                  VgMemory* memory, VgCommand* command) noexcept {
    if (!view || !memory || !command || policy > 1 || view->size != sizeof(VgView)
        || view->version != 1 || view->family > 2 || view->reserved != 0 || (view->flags & ~0xff1fu)
        || !finite3(view->position) || !finite3(view->home) || !finite3(view->goal)
        || !std::isfinite(view->health) || view->health < 0
        || ((view->flags & 8) && (!finite3(view->target)
            || !std::isfinite(view->target_health)))
        || memory->phase > 2 || memory->decisions >= 128) return 1;
    const auto& v = *view;
    auto& m = *memory;
    VgCommand c{}; c.size = sizeof(c);
    if (m.decisions && distance(v.position, m.last_position) < 0.12) ++m.stalls;
    else m.stalls = 0;
    for (int i = 0; i < 3; ++i) m.last_position[i] = v.position[i];
    ++m.decisions;
    if (!(v.flags & 1)) { *command = c; return 0; }
    const bool candidate = policy == 0;
    if (v.family == 0) {
        if (distance(v.position, v.goal) <= 1.1 && std::abs(v.position[2]-v.goal[2]) <= 3)
            c.finish_proposal = 1;
        else move(v, m, c, v.goal, candidate);
    } else if (v.family == 1) {
        if (v.item_count > 0 && m.phase == 0) m.phase = 1;
        if (m.phase == 2 && v.item_count == 0) c.finish_proposal = 1;
        else if (m.phase >= 1) {
            if (distance(v.position, v.home) <= 1.1 && v.slot >= 0) {
                c.kind = 4; c.argument = static_cast<std::uint64_t>(v.slot); m.phase = 2;
            } else move(v, m, c, v.home, candidate);
        } else if ((v.flags & 8) && distance(v.position, v.target) <= 2.2) {
            c.kind = 3; c.argument = v.target_uid;
        } else move(v, m, c, (v.flags & 8) ? v.target : v.goal, candidate);
    } else {
        if (v.flags & 8) {
            m.seen = 1;
            for (int i=0;i<3;++i) m.reserved[i]=v.target[i];
            m.reserved[3]=0;
        } else ++m.reserved[3];
        // Lost sight is a reason to return, never a death certificate. The judge
        // may reject this proposal if the target survived or another actor killed it.
        if (m.seen && (((v.flags & 16) && !(v.flags & 8) && m.reserved[3]>=2)
            || ((v.flags & 8) && v.target_health <= 0))) m.phase = 1;
        if (m.phase == 1) {
            if (distance(v.position, v.home) <= 1.1) c.finish_proposal = 1;
            else move(v, m, c, v.home, candidate);
        } else if ((v.flags & 8) && distance(v.position, v.target) <= 2.4) {
            c.kind = 2;
            c.argument=v.target_uid;
            if (vg_aim(&v,c.argument,c.direction)!=0) c.kind=0;
        } else if (!(v.flags & 8) && m.seen) {
            double search[3]{m.reserved[0],m.reserved[1],m.reserved[2]};
            if (distance(v.position,search)<0.9) {
                search[0] += (m.turns++%2==0) ? 2.0 : -2.0;
            }
            move(v,m,c,search,candidate);
        } else move(v, m, c, (v.flags & 8) ? v.target : v.goal, candidate);
    }
    c.phase = m.phase;
    *command = c;
    return 0;
}
