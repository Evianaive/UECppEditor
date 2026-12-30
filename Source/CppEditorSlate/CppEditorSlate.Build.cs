using UnrealBuildTool;

public class CppEditorSlate : ModuleRules
{
    public CppEditorSlate(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.AddRange(new[] { "Core", "Slate", "SlateCore" });
        // Copying Slate row brushes references CoreUObject's incremental GC barriers.
        PrivateDependencyModuleNames.AddRange(new[] { "AppFramework", "CoreUObject", "CppEditorCore", "InputCore", "Projects" });
    }
}
