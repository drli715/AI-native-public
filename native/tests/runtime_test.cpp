#include "native_agent/runtime.hpp"
#include <iostream>
#include <stdexcept>
using namespace native_agent;
void require(bool condition) { if (!condition) throw std::runtime_error("check failed"); }
template<class F> void rejects(F action, ErrorCode code) {
    try { action(); } catch (const Error& error) { require(error.code() == code); return; }
    throw std::runtime_error("expected rejection");
}
int main() {
    try {
        rejects([] { Runtime invalid({0}); }, ErrorCode::invalid_argument);
        rejects([] { Runtime invalid({65537}); }, ErrorCode::invalid_argument);
        for (int i = 0; i < 1000; ++i) {
            Runtime first({2}), second({1});
            auto a = first.reserve_agent_slot(), b = first.reserve_agent_slot();
            require(a != b && first.is_agent_slot_active(a));
            require(!second.is_agent_slot_active(a));
            rejects([&] { first.reserve_agent_slot(); }, ErrorCode::capacity_exceeded);
            rejects([&] { second.release_agent_slot(a); }, ErrorCode::invalid_handle);
            first.release_agent_slot(a);
            auto c = first.reserve_agent_slot();
            require(c != a && !first.is_agent_slot_active(a));
            rejects([&] { first.release_agent_slot(a); }, ErrorCode::invalid_handle);
            rejects([&] { first.release_agent_slot(0); }, ErrorCode::invalid_handle);
        }
        auto before = monotonic_time_ns();
        require(monotonic_time_ns() >= before);
        std::cout << "1000 lifecycle rounds; capacity, invalid/stale/cross-runtime handles and monotonic time passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
