#include "native_agent/diagnostics.hpp"
#include <mutex>
#include <stdexcept>
#include <vector>
namespace native_agent {
struct Diagnostics::Impl {
    explicit Impl(std::uint32_t capacity) : events(capacity, 0) {}
    mutable std::mutex mutex;
    std::vector<std::uint64_t> events;
    std::uint64_t count = 0;
    std::size_t next = 0;
};
Diagnostics::Diagnostics(std::uint32_t capacity) {
    if (capacity == 0 || capacity > 65536) throw std::invalid_argument("diagnostic capacity outside [1,65536]");
    impl_ = std::make_unique<Impl>(capacity);
}
Diagnostics::~Diagnostics() = default;
void Diagnostics::push(std::uint64_t event) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->events[impl_->next] = event;
    impl_->next = (impl_->next + 1) % impl_->events.size();
    ++impl_->count;
}
std::uint64_t Diagnostics::latest() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->count == 0 ? 0 : impl_->events[(impl_->next + impl_->events.size() - 1) % impl_->events.size()];
}
std::uint64_t Diagnostics::overwritten() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->count > impl_->events.size() ? impl_->count - impl_->events.size() : 0;
}
}
