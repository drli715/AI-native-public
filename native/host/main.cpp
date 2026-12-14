#include "native_agent/runtime.hpp"
#include "commands.hpp"
#ifdef NA_WITH_DIAGNOSTICS
#include "native_agent/diagnostics.hpp"
#endif
#include <cstring>
#include <iostream>
int main(int argc, char** argv) {
    try {
        if (argc != 2 || (std::strcmp(argv[1], "--self-test") != 0 && std::strcmp(argv[1], "--version") != 0)) {
            return command_cli(argc, argv);
        }
        if (std::strcmp(argv[1], "--version") == 0) {
            std::cout << native_agent::version() << '\n';
            return 0;
        }
        native_agent::Runtime runtime;
        auto before = native_agent::monotonic_time_ns();
        auto slot = runtime.reserve_agent_slot();
        if (!runtime.is_agent_slot_active(slot)) return 1;
        runtime.release_agent_slot(slot);
        if (runtime.is_agent_slot_active(slot) || native_agent::monotonic_time_ns() < before) return 1;
#ifdef NA_WITH_DIAGNOSTICS
        native_agent::Diagnostics events(2);
        events.push(1); events.push(2); events.push(3);
        if (events.latest() != 3 || events.overwritten() != 1) return 1;
        const char* diagnostics = "true";
#else
        const char* diagnostics = "false";
#endif
        std::cout << "{\"version\":\"" << native_agent::version() << "\",\"self_test\":\"passed\",\"capacity\":" << runtime.capacity()
                  << ",\"reserved_storage_bytes\":" << runtime.reserved_storage_bytes() << ",\"diagnostics\":" << diagnostics << "}\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
