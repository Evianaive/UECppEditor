#include "Modules/ModuleManager.h"

#include "CppEditorHost.h"
#include "Features/IModularFeatures.h"
#include "SCppEditor.h"

class FCppEditorSlateModule final : public IModuleInterface, public IHostedCppEditorProvider
{
public:
    void StartupModule() override
    {
        IModularFeatures::Get().RegisterModularFeature(FeatureName(), this);
    }

    void ShutdownModule() override
    {
        IModularFeatures::Get().UnregisterModularFeature(FeatureName(), this);
    }

    TSharedRef<IHostedCppEditor> CreateEditor(const FString& Workspace, const FString& LanguageServer,
                                             TSharedRef<FCppEditorHost> Host) override
    {
        return SNew(SCppEditor).WorkspaceRoot(Workspace).CliceExecutable(LanguageServer).Host(Host);
    }
};

IMPLEMENT_MODULE(FCppEditorSlateModule, CppEditorSlate)
