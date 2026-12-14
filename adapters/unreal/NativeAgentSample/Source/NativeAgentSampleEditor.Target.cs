using UnrealBuildTool;
public class NativeAgentSampleEditorTarget : TargetRules
{
    public NativeAgentSampleEditorTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Editor;
        DefaultBuildSettings = BuildSettingsVersion.Latest;
        IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
        ExtraModuleNames.AddRange(new [] {"NativeAgentSample", "NativeAgentSampleEditor"});
    }
}
