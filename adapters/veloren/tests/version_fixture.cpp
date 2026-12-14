// Deliberately incomplete/version-incompatible DLLs for loader rejection tests.
// These are never used as the functional Native Agent core.
#include <cstdint>
#include <cstring>
#ifndef FIXTURE_ABI_MAJOR
#define FIXTURE_ABI_MAJOR 1
#endif
#ifndef FIXTURE_CORE
#ifdef FIXTURE_BAD_CORE
#define FIXTURE_CORE "9.9.9"
#else
#define FIXTURE_CORE "0.17.0"
#endif
#endif
extern "C" __declspec(dllexport) uint32_t __cdecl na_abi_version(uint32_t* major, uint32_t* minor) {
    *major = FIXTURE_ABI_MAJOR; *minor = 15; return 0;
}
extern "C" __declspec(dllexport) uint32_t __cdecl na_get_version(char* data, uint32_t capacity, uint32_t* required) {
    *required = sizeof(FIXTURE_CORE);
    if (capacity < *required) return 10;
    std::memcpy(data, FIXTURE_CORE, *required); return 0;
}
