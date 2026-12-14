using UnrealBuildTool;
public class NativeAgentSampleEditor : ModuleRules
{
    public NativeAgentSampleEditor(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PrivateDependencyModuleNames.AddRange(new [] {"Core","CoreUObject","Engine","UnrealEd","NativeAgentSample","NativeAgentRuntime"});
    }
}
