using UnrealBuildTool;

[SupportedPlatforms("Win64")]
public class UECppEditorAppTarget : TargetRules
{
    public UECppEditorAppTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        LinkType = TargetLinkType.Monolithic;
        BuildEnvironment = TargetBuildEnvironment.Unique;
        LaunchModuleName = "UECppEditorApp";

        DefaultBuildSettings = BuildSettingsVersion.V8;
        IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_9;
        bCompileAgainstEngine = false;
        bCompileAgainstEditor = false;
        bCompileAgainstApplicationCore = true;
        bBuildWithEditorOnlyData = false;
        bBuildDeveloperTools = false;
        bIsBuildingConsoleApplication = false;
        bUsesSlate = true;
    }
}
