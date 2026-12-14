// V07 application policy0.3.6. Preserve the frozen V04 implementation and ABI.
#include "gamer.h"
#undef VG_EXPORT
#define VG_EXPORT static
#define vg_choose v04_choose
#define vg_aim v04_aim
#define vg_abi v04_abi
#include "gamer.cpp"
#undef vg_choose
#undef vg_aim
#undef vg_abi
#undef VG_EXPORT
#ifdef _WIN32
#define VG_EXPORT extern "C" __declspec(dllexport)
#else
#define VG_EXPORT extern "C"
#endif

VG_EXPORT std::uint64_t vg_abi() noexcept { return v04_abi(); }
VG_EXPORT std::uint32_t vg_aim(const VgView* view,std::uint64_t uid,double* aim) noexcept {
    return v04_aim(view,uid,aim);
}
VG_EXPORT std::uint32_t vg_choose(std::uint32_t policy,const VgView* view,
    VgMemory* memory,VgCommand* command) noexcept {
    if (!view || !memory || !command) return 1;
    if (memory->phase>2) return 1;
    if ((view->flags&32) && view->family!=2) return 1;
    VgView authorized=*view;
    authorized.flags&=~32u; // Confirmed native life channel; no pose admission.
    VgMemory next=*memory;
    if (view->size==sizeof(VgView) && view->version==1 && view->family==2) {
        // A hit followed by missing pixels is never evidence of death.
        authorized.flags&=~16u;
        const bool dead=(view->flags&32) || ((view->flags&8)
            && std::isfinite(view->target_health) && view->target_health<=0);
        next.phase=dead ? 1u : 0u;
    }
    const auto status=v04_choose(policy,&authorized,&next,command);
    if (status==0 && policy==0 && view->family==1 && next.phase==0
        && view->item_count==0 && !(view->flags&8)) {
        const double distance_to_brief=std::hypot(view->position[0]-view->goal[0],view->position[1]-view->goal[1]);
        if (distance_to_brief<=2.5 || next.reserved[0]==1.0) {
            if (next.reserved[0]!=1.0 || std::hypot(view->position[0]-next.reserved[1],view->position[1]-next.reserved[2])<0.6) {
                constexpr double directions[4][2]{{1,0},{0,-1},{-1,0},{0,1}};
                const auto turn=next.turns++%4;
                next.reserved[0]=1.0;
                next.reserved[1]=view->goal[0]+directions[turn][0]*1.5;
                next.reserved[2]=view->goal[1]+directions[turn][1]*1.5;
            }
            VgCommand inspect{};inspect.size=sizeof(inspect);inspect.phase=next.phase;
            const double vantage[3]{next.reserved[1],next.reserved[2],view->goal[2]};
            move(*view,next,inspect,vantage,true);
            *command=inspect;
        }
    } else if (status==0 && view->family==1) {
        next.reserved[0]=0.0;
    }
    if (status==0) *memory=next;
    return status;
}
