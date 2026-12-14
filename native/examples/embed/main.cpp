#include <native_agent/runtime.hpp>
#include <iostream>
int main() {
    native_agent::Runtime runtime({1});
    auto slot = runtime.reserve_agent_slot();
    if (!runtime.is_agent_slot_active(slot)) return 1;
    runtime.release_agent_slot(slot);
    std::cout << "embedded core " << native_agent::version() << " passed\n";
    return 0;
}
