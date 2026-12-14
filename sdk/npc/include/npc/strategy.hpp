#pragma once
#include "kit.h"
#include <cmath>
namespace npc {
struct Choice {uint32_t kind=0;double x=0,z=0;};
class Strategy {public:virtual ~Strategy()=default;virtual Choice choose(const npc_profile&,double,double,uint64_t,bool) const=0;};
class VillageStrategy final:public Strategy {
public:Choice choose(const npc_profile& p,double x,double z,uint64_t tick,bool danger) const override {
    double tx=p.home_x,tz=p.home_z;
    if(p.role==NPC_GUARD||p.role==NPC_VISITOR)tx+=((tick/120)%2)?1.5:0;
    if(p.role==NPC_MEDIC&&danger)tz+=2;
    if(std::hypot(tx-x,tz-z)>.05)return {NPC_MOVE,tx,tz};
    if(p.role==NPC_MERCHANT&&tick%120==0)return {NPC_TRADE,tx,tz};
    if(p.role==NPC_MEDIC&&danger&&tick%120==0)return {NPC_HEAL,tx,tz};
    return {};
}};
}
