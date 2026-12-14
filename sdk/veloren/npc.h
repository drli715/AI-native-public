#pragma once
#include <cstdint>
#include <cstddef>
// V06 application ABI 1. Copied authorized client fields only. Roles 1..4:
// guard, merchant, medic, visitor. Flags: alive=1, peer visible=2, recent damage/distress=4,
// native Saturation/Potion=8, native action busy=16. Danger peers are observed attackers.
struct VnView {
    std::uint64_t size,version,role,flags,world,character,uid,tick,now_ns,sampled_ns,peer_uid,food,potions;
    double position[3],home[3],peer[3],health;
    std::uint64_t roster[4];
};
struct VnEvent {
    // 1 patrol, 2 merchant food offer, 3 medical supply, 4 native consume,
    // 5 interrupt/stop, 6 own public knowledge, 7 directed relationship,
    // 8 visitor trade consent, 9 authenticated native-party distress to guard. Source identity is bound by the native adapter.
    std::uint64_t size,kind,id,world,character,source_role,source_character,recipient_role,value,deadline;
};
// All words are initialized, versioned integers; no padding or pointers on disk.
// 0..19 identity/budget/private/relations; 32..159 bounded 64-event replay ring.
struct VnMemory { std::uint64_t w[160]; };
// Kinds: 0 stop, 1 move, 2 guard primary, 3 food trade, 4 medical supply,
// 5 own consume (peer0=potion, peer1=cheese), 6 receiver consent, 7 roll. Only native receipts may end an exchange.
struct VnCommand { std::uint64_t size,kind,id,peer; double direction[3]; };
static_assert(sizeof(VnView)==216 && sizeof(VnEvent)==80 && sizeof(VnMemory)==1280 && sizeof(VnCommand)==56);
#define VN_EXPORT extern "C" __declspec(dllexport)
VN_EXPORT std::uint64_t vn_abi() noexcept;
VN_EXPORT std::uint32_t vn_init(const VnView*,VnMemory*) noexcept;
VN_EXPORT std::uint32_t vn_validate(const VnView*,const VnMemory*) noexcept;
VN_EXPORT std::uint32_t vn_apply(const VnView*,const VnEvent*,VnMemory*) noexcept;
VN_EXPORT std::uint32_t vn_choose(const VnView*,VnMemory*,VnCommand*) noexcept;
VN_EXPORT std::uint32_t vn_result(VnMemory*,std::uint64_t,std::uint32_t) noexcept;
VN_EXPORT std::uint32_t vn_read(const VnView*,const VnMemory*,std::uint64_t requester_role,std::uint64_t requester_character,std::uint64_t scope,std::uint64_t subject,std::uint64_t*) noexcept;
