#include "Modules/ModuleManager.h"

#include "CppEditorHost.h"
#include "Features/IModularFeatures.h"
#include "SCppEditor.h"

class FCppFragmentProvider final : public IHostedCppFragmentProvider
{
public:
    TSharedRef<IHostedCppEditor> CreateFragment(const FString& Workspace, const FString& LanguageServer,
        TSharedRef<FCppEditorHost> Host, TSharedRef<FCppEditorFragment> Fragment) override
    {
        return SNew(SCppEditor).WorkspaceRoot(Workspace).CliceExecutable(LanguageServer).Host(Host).Fragment(Fragment);
    }
};

class FCppEditorSlateModule final : public IModuleInterface, public IHostedCppEditorProvider
{
    FCppFragmentProvider Fragments;
public:
    void StartupModule() override
    {
        IModularFeatures::Get().RegisterModularFeature(FeatureName(), this);
        IModularFeatures::Get().RegisterModularFeature(Fragments.FeatureName(), &Fragments);
    }

    void ShutdownModule() override
    {
        IModularFeatures::Get().UnregisterModularFeature(Fragments.FeatureName(), &Fragments);
        IModularFeatures::Get().UnregisterModularFeature(FeatureName(), this);
    }

    TSharedRef<IHostedCppEditor> CreateEditor(const FString& Workspace, const FString& LanguageServer,
                                             TSharedRef<FCppEditorHost> Host) override
    {
        return SNew(SCppEditor).WorkspaceRoot(Workspace).CliceExecutable(LanguageServer).Host(Host);
    }
};

IMPLEMENT_MODULE(FCppEditorSlateModule, CppEditorSlate)
