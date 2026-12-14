#include "NativeAgentRuntimeModule.h"
#include "Interfaces/IPluginManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"
DEFINE_LOG_CATEGORY_STATIC(LogNativeAgentRuntime, Log, All);
IMPLEMENT_MODULE(FNativeAgentRuntimeModule, NativeAgentRuntime)
FNativeAgentRuntimeModule& FNativeAgentRuntimeModule::Get()
{
    return FModuleManager::LoadModuleChecked<FNativeAgentRuntimeModule>(TEXT("NativeAgentRuntime"));
}
void FNativeAgentRuntimeModule::StartupModule()
{
    const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("NativeAgentRuntime"));
    if (!Plugin) return;
    const FString Path = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("Binaries/ThirdParty/NativeAgent/Win64/libnative_agent.dll"));
    Dll = FPlatformProcess::GetDllHandle(*Path);
    if (!Dll) { UE_LOG(LogNativeAgentRuntime, Error, TEXT("Missing Native Agent core: %s"), *Path); return; }
    bool Complete = true;
#define NA_UE_LOAD(Name) Functions.Name = reinterpret_cast<decltype(Functions.Name)>(FPlatformProcess::GetDllExport(Dll, TEXT(#Name))); Complete = Complete && Functions.Name != nullptr;
    NATIVE_AGENT_UE_FUNCTIONS(NA_UE_LOAD)
#undef NA_UE_LOAD
    uint32 Major = 0, Minor = 0;
    if (!Complete || Functions.na_abi_version(&Major, &Minor) != NA_OK || Major != 1 || Minor != 15)
    {
        UE_LOG(LogNativeAgentRuntime, Error, TEXT("Native Agent core ABI mismatch or missing symbols"));
        FPlatformProcess::FreeDllHandle(Dll); Dll = nullptr; Functions = {}; return;
    }
    UE_LOG(LogNativeAgentRuntime, Display, TEXT("Shared Native Agent core loaded; ABI %u.%u"), Major, Minor);
}
void FNativeAgentRuntimeModule::ShutdownModule()
{
    // UE components drain at EndPlay/OnUnregister. Never unload code with a live runtime.
    if (LiveRuntimes != 0)
    {
        UE_LOG(LogNativeAgentRuntime, Error, TEXT("Refusing core unload: %d live runtimes"), LiveRuntimes);
        return;
    }
    if (Dll) FPlatformProcess::FreeDllHandle(Dll);
    Dll = nullptr; Functions = {};
}
