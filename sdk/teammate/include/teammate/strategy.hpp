#pragma once
#include "kit.h"
#include <cmath>
namespace teammate {
struct Choice { uint32_t kind=TM_IDLE; double x=0,z=0; };
/* Replace per game; inputs contain only authorized player/team state. */
class Strategy {
public:
    virtual ~Strategy()=default;
    virtual Choice choose(const tm_observation&,const tm_intent&,bool cooperative) const=0;
};
class LocalStrategy final:public Strategy {
public:
    Choice choose(const tm_observation& o,const tm_intent& i,bool coop) const override {
        if(coop && (!o.peer_online || i.mode==TM_HOLD || i.mode==TM_MANUAL)) return {};
        double x=o.exit_x,z=o.exit_z; uint32_t at=TM_IDLE;
        if(!coop || i.mode==TM_ASSIST) {
            if(o.resource_available) { x=o.resource_x;z=o.resource_z;at=TM_INTERACT; }
            else if(coop) { x=o.leader_x;z=o.leader_z; }
        } else { x=o.leader_x;z=o.leader_z;at=i.mode==TM_SUPPORT?TM_GUARD:TM_IDLE; }
        const double radius=at==TM_INTERACT?.45:at==TM_GUARD?.9:.65;
        return {std::hypot(x-o.self_x,z-o.self_z)>radius?uint32_t(TM_MOVE):at,x,z};
    }
};
}
