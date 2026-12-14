#pragma once
#include "export.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace native_agent {
enum class ErrorCode : std::uint32_t {
    ok = 0, invalid_argument = 1, unsupported_version = 2, invalid_handle = 3,
    capacity_exceeded = 4, unknown_capability = 5, stale_world = 6,
    permission_denied = 7, deadline_exceeded = 8, unsupported = 9,
    buffer_too_small = 10, internal_error = 11, stale_observation = 12,
    wrong_thread = 13, paused = 14, disconnected = 15, conflict = 16, busy = 17,
    io_error = 18, corrupt_data = 19, not_found = 20, backpressure = 21, persistence_late = 22, cancelled = 23
};
class Error : public std::runtime_error {
public:
    Error(ErrorCode code, const char* message) : std::runtime_error(message), code_(code) {}
    ErrorCode code() const noexcept { return code_; }
private:
    ErrorCode code_;
};
using AgentSlot = std::uint64_t;
struct RuntimeConfig { std::uint32_t max_agents = 64; };
// Slot reservations are core resources, not authoritative game entities/sessions.
class NA_API Runtime final {
public:
    explicit Runtime(RuntimeConfig config = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    AgentSlot reserve_agent_slot();
    void release_agent_slot(AgentSlot handle);
    bool is_agent_slot_active(AgentSlot handle) const;
    std::uint32_t capacity() const noexcept;
    std::size_t reserved_storage_bytes() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
NA_API const char* version() noexcept;
NA_API std::uint64_t monotonic_time_ns() noexcept;
}
