#include "native_agent/runtime.hpp"
#include "handles.hpp"
#include <algorithm>
#include <chrono>
#include <mutex>
#include <vector>

namespace native_agent {
struct Runtime::Impl {
    explicit Impl(std::uint32_t capacity) : slots(capacity, 0) {}
    mutable std::mutex mutex;
    std::vector<AgentSlot> slots;
};
Runtime::Runtime(RuntimeConfig config) {
    if (config.max_agents == 0 || config.max_agents > 65536)
        throw Error(ErrorCode::invalid_argument, "max_agents must be in [1,65536]");
    impl_ = std::make_unique<Impl>(config.max_agents);
}
Runtime::~Runtime() = default;
AgentSlot Runtime::reserve_agent_slot() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = std::find(impl_->slots.begin(), impl_->slots.end(), 0);
    if (it == impl_->slots.end()) throw Error(ErrorCode::capacity_exceeded, "agent slots full");
    return *it = detail::new_handle(detail::HandleKind::resource);
}
void Runtime::release_agent_slot(AgentSlot handle) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = std::find(impl_->slots.begin(), impl_->slots.end(), handle);
    if (handle == 0 || it == impl_->slots.end()) throw Error(ErrorCode::invalid_handle, "inactive agent slot");
    *it = 0;
}
bool Runtime::is_agent_slot_active(AgentSlot handle) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return handle != 0 && std::find(impl_->slots.begin(), impl_->slots.end(), handle) != impl_->slots.end();
}
std::uint32_t Runtime::capacity() const noexcept { return static_cast<std::uint32_t>(impl_->slots.size()); }
std::size_t Runtime::reserved_storage_bytes() const noexcept { return sizeof(Impl) + impl_->slots.capacity() * sizeof(AgentSlot); }
const char* version() noexcept { return "0.17.0"; }
std::uint64_t monotonic_time_ns() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
}
