using UnrealBuildTool;

public class UECppEditorApp : ModuleRules
{
    public UECppEditorApp(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        // RequiredProgramMainCPPInclude supplies the launch loop for a Program.
        PrivateIncludePathModuleNames.Add("Launch");
        PrivateDependencyModuleNames.AddRange(new[]
        {
            "ApplicationCore", "BuildSettings", "Core", "CoreUObject", "Projects", "TraceLog",
            "Slate", "SlateCore", "StandaloneRenderer", "CppEditorSlate"
        });

        RuntimeDependencies.Add("$(EngineDir)/Config/...*.ini", StagedFileType.NonUFS);
        RuntimeDependencies.Add("$(EngineDir)/Content/Internationalization/...", StagedFileType.NonUFS);
    }
}
