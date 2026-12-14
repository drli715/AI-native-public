#pragma once
#include <cstddef>
#include <cstdint>

// Application ABI only. Values must come from the authorized game client.
// Flags: alive=1, leader online=2, native party verified=4, leader visible=8,
// target visible=16. Only the low eight bits of blocked are defined.
struct VtView {
    std::uint32_t size, version, flags, blocked;
    std::uint64_t world, uid, leader_uid, target_uid, tick, now_ns, sampled_ns;
    double position[3], leader[3], target[3];
    double health, target_health;
};
// kind: 1 follow, 2 assist, 3 support, 4 move, 5 stop,
// 6 leader disconnected, 7 take over, 8 return control.
struct VtEvent {
    std::uint32_t size, kind;
    std::uint64_t id, world, uid, actor_uid, deadline_tick;
    double goal[3];
};
struct VtMemory {
    std::uint64_t world, uid, leader_uid, event_id, action_id, pending;
    VtEvent last_event;
    double last_position[3];
    std::uint32_t mode, owner, online, unknown, actions, stalls, turns, initialized;
};
struct VtCommand {
    std::uint32_t size, kind; // 0 stop, 1 move, 2 primary
    std::uint64_t id, order_id, target_uid;
    double direction[3];
    std::uint32_t jump, owner;
};
static_assert(sizeof(VtView)==160 && offsetof(VtView,position)==72);
static_assert(sizeof(VtEvent)==72 && sizeof(VtMemory)==176);
static_assert(sizeof(VtCommand)==64 && offsetof(VtCommand,direction)==32);
#ifdef _WIN32
#define VT_EXPORT extern "C" __declspec(dllexport)
#else
#define VT_EXPORT extern "C"
#endif
// 0 accepted, 1 invalid, 2 identical duplicate, 3 id conflict,
// 4 stale, 5 permission/identity, 6 budget, 7 busy/unknown.
VT_EXPORT std::uint64_t vt_abi() noexcept;
VT_EXPORT std::uint32_t vt_init(const VtView*, VtMemory*) noexcept;
VT_EXPORT std::uint32_t vt_apply(const VtView*, const VtEvent*, VtMemory*) noexcept;
VT_EXPORT std::uint32_t vt_choose(std::uint32_t policy, const VtView*, VtMemory*, VtCommand*) noexcept;
// Native effect/cancellation receipt only: 0 known failure, 1 known success,
// 2 unknown. Unknown keeps the pending action and blocks all new dispatch.
VT_EXPORT std::uint32_t vt_result(VtMemory*, std::uint64_t action_id, std::uint32_t result) noexcept;
