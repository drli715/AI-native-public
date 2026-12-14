using UnrealBuildTool;
using System.IO;
public class NativeAgentRuntime : ModuleRules
{
    public NativeAgentRuntime(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.AddRange(new [] { "Core", "CoreUObject", "Engine", "AIModule" });
        PrivateDependencyModuleNames.Add("Projects");
        PublicSystemIncludePaths.Add(Path.Combine(PluginDirectory, "Source", "ThirdParty", "include"));
        RuntimeDependencies.Add(Path.Combine(PluginDirectory, "Binaries", "ThirdParty", "NativeAgent", "Win64", "libnative_agent.dll"), StagedFileType.NonUFS);
    }
}
