using UnrealBuildTool;

public class CppEditorSlate : ModuleRules
{
    public CppEditorSlate(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.AddRange(new[] { "Core", "Slate", "SlateCore" });
        PrivateDependencyModuleNames.AddRange(new[] { "CppEditorCore", "InputCore", "Projects" });
    }
}
