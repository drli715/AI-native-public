#pragma once
#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "native_agent/action.h"
#include "native_agent/policy.h"
#include "native_agent/debug.h"

#define NATIVE_AGENT_UE_FUNCTIONS(X) \
 X(na_abi_version) X(na_get_version) X(na_monotonic_ns) \
 X(na_runtime_create) X(na_runtime_destroy) X(na_adapter_preflight) \
 X(na_host_attach) X(na_host_detach) X(na_host_event) X(na_host_get_info) \
 X(na_session_create) X(na_session_destroy) X(na_agent_bind) X(na_agent_unbind) \
 X(na_agent_get_info) X(na_agent_observe) \
 X(na_action_submit) X(na_action_get) X(na_action_prepare) X(na_action_complete) \
 X(na_action_cancel) X(na_action_release) \
 X(na_policy_load) X(na_policy_tick) X(na_policy_get) X(na_policy_resolve) \
 X(na_policy_interrupt) X(na_policy_clear) \
 X(na_debug_open) X(na_debug_close) X(na_debug_agent) X(na_trace_read) X(na_trace_get_stats)

struct FNativeAgentApi
{
#define NA_UE_FIELD(Name) decltype(&Name) Name = nullptr;
    NATIVE_AGENT_UE_FUNCTIONS(NA_UE_FIELD)
#undef NA_UE_FIELD
};

class NATIVEAGENTRUNTIME_API FNativeAgentRuntimeModule : public IModuleInterface
{
public:
    static FNativeAgentRuntimeModule& Get();
    virtual void StartupModule() override;
    virtual void ShutdownModule() override;
    virtual bool SupportsDynamicReloading() override { return false; }
    const FNativeAgentApi* Api() const { return Dll ? &Functions : nullptr; }
    void Retain() { check(IsInGameThread()); ++LiveRuntimes; }
    void Release() { check(IsInGameThread() && LiveRuntimes > 0); --LiveRuntimes; }
    int32 RuntimeCount() const { return LiveRuntimes; }
private:
    void* Dll = nullptr;
    FNativeAgentApi Functions;
    int32 LiveRuntimes = 0;
};
