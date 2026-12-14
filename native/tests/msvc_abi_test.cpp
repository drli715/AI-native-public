#include "native_agent/c_api.h"
#include "native_agent/adapter.h"
#include "native_agent/lifecycle.h"
#include <windows.h>
#include <stdio.h>
#include <stddef.h>
static_assert(sizeof(na_action)==1896 && offsetof(na_action,parameters)==168,"MSVC action layout");
static_assert(sizeof(na_capability)==920 && sizeof(na_observation)==1840 && sizeof(na_validation_context)==600,"MSVC layouts");
static_assert(sizeof(na_adapter_manifest)==15768 && sizeof(na_adapter_report)==5392 && sizeof(na_command_packet)==2000 && sizeof(na_command_reply)==1848,"MSVC adapter layouts");
static_assert(sizeof(na_host_config)==16824 && sizeof(na_host_info)==80 && sizeof(na_host_event_data)==64 && sizeof(na_agent_info)==112 && sizeof(na_dispatch)==2056,"MSVC lifecycle layouts");
int main(int argc, char** argv) {
    if (argc!=2) return 2;
    auto library=LoadLibraryA(argv[1]); if (!library) return 1;
    auto create=reinterpret_cast<decltype(&na_runtime_create)>(GetProcAddress(library,"na_runtime_create"));
    auto reserve=reinterpret_cast<decltype(&na_agent_reserve)>(GetProcAddress(library,"na_agent_reserve"));
    auto destroy=reinterpret_cast<decltype(&na_runtime_destroy)>(GetProcAddress(library,"na_runtime_destroy"));
    auto validate=reinterpret_cast<decltype(&na_validate_protocol)>(GetProcAddress(library,"na_validate_protocol"));
    if (!create || !reserve || !destroy || !validate) return 1;
    na_runtime_config config{sizeof(config),1,0,1}; na_handle runtime=0,agent=0;
    if (create(&config,&runtime)!=NA_OK || reserve(runtime,&agent)!=NA_OK || !agent || destroy(runtime)!=NA_OK) return 1;
    if (reserve(runtime,&agent)!=NA_INVALID_HANDLE) return 1;
    na_protocol_version version{1,0,0,0};
    if (validate(&version)!=NA_OK) return 1;
    auto preflight=reinterpret_cast<decltype(&na_adapter_preflight)>(GetProcAddress(library,"na_adapter_preflight"));
    na_adapter_manifest manifest{}; manifest.struct_size=sizeof(manifest); manifest.schema_major=1;
    na_adapter_report report{}; report.struct_size=sizeof(report);
    if (!preflight || preflight(&manifest,1,&report)!=NA_INVALID_ARGUMENT) return 1;
    if (!FreeLibrary(library)) return 1;
    puts("MSVC x64 consumer of the same GCC DLL: C ABI and POD layouts passed");
    return 0;
}
