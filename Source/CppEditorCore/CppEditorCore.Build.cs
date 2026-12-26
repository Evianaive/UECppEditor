using UnrealBuildTool;

public class CppEditorCore : ModuleRules
{
    public CppEditorCore(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.Add("Core");
        PrivateDependencyModuleNames.AddRange(new[] { "Json", "Projects" });
    }
}
