using UnrealBuildTool;
public class NativeAgentSample : ModuleRules
{
    public NativeAgentSample(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicIncludePaths.Add(ModuleDirectory);
        PublicDependencyModuleNames.AddRange(new [] {"Core", "CoreUObject", "Engine", "AIModule", "NativeAgentRuntime"});
        PrivateDependencyModuleNames.AddRange(new [] {"Json", "JsonUtilities"});
    }
}
