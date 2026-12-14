#pragma once
#include <cstddef>
#include <cstdint>

// Application-only ABI. No seed, server truth, engine pointer or core handle.
struct VgView {
    std::uint32_t size, version, family, flags;
    std::uint64_t sequence, uid, target_uid;
    std::int64_t slot;
    std::uint32_t item_count, reserved;
    double position[3], home[3], goal[3], target[3];
    double health, target_health;
};
struct VgMemory {
    std::uint32_t phase, seen;
    std::uint64_t decisions;
    double last_position[3];
    std::uint32_t stalls, turns;
    double reserved[4];
};
struct VgCommand {
    std::uint32_t size, kind; // 0 stop, 1 move, 2 primary, 3 pickup, 4 drop
    double direction[3];
    std::uint64_t argument;
    std::uint32_t finish_proposal, phase;
};
static_assert(sizeof(VgView) == 168 && offsetof(VgView, position) == 56);
static_assert(sizeof(VgMemory) == 80 && sizeof(VgCommand) == 48);
#ifdef _WIN32
#define VG_EXPORT extern "C" __declspec(dllexport)
#else
#define VG_EXPORT extern "C"
#endif
VG_EXPORT std::uint32_t vg_choose(std::uint32_t policy, const VgView* view,
                                  VgMemory* memory, VgCommand* command) noexcept;
VG_EXPORT std::uint64_t vg_abi() noexcept;
VG_EXPORT std::uint32_t vg_aim(const VgView* view, std::uint64_t target_uid,
                               double* direction) noexcept;
