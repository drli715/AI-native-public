#include "native_agent.hpp"
#include <iostream>
int main() {
    native_agent_c::Runtime first(1);
    auto slot = first.reserve();
    if (!first.active(slot) || first.info().capacity != 1) return 1;
    native_agent_c::Runtime moved(std::move(first));
    if (first.handle() || !moved.active(slot)) return 1;
    moved.release(slot); moved.close();
    try { moved.reserve(); return 1; } catch (const native_agent_c::StatusError& error) { if (error.status() != NA_INVALID_HANDLE) return 1; }
    std::cout << "C++ RAII over C ABI passed\n";
    return 0;
}
