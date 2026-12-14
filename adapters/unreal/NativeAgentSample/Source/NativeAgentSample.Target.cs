using UnrealBuildTool;
public class NativeAgentSampleTarget : TargetRules
{
    public NativeAgentSampleTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Game;
        DefaultBuildSettings = BuildSettingsVersion.Latest;
        IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
        ExtraModuleNames.Add("NativeAgentSample");
    }
}
