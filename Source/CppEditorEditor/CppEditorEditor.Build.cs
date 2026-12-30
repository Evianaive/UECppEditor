using UnrealBuildTool;

public class CppEditorEditor : ModuleRules
{
    public CppEditorEditor(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PrivateDependencyModuleNames.AddRange(new[]
        {
            "Core",
            "CoreUObject",
            "CppEditorSlate",
            "Settings",
            "Slate",
            "SlateCore",
            "ToolMenus"
        });
    }
}
