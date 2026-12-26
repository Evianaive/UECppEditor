#include "Modules/ModuleManager.h"
#include "CppLanguageServiceProvider.h"
#include "Features/IModularFeatures.h"

class FCppEditorCoreModule final : public IModuleInterface
{
    FCppLanguageServiceProvider Provider;
public:
    virtual void StartupModule() override
    {
        IModularFeatures::Get().RegisterModularFeature(Provider.FeatureName(), &Provider);
    }
    virtual void ShutdownModule() override
    {
        IModularFeatures::Get().UnregisterModularFeature(Provider.FeatureName(), &Provider);
    }
};

IMPLEMENT_MODULE(FCppEditorCoreModule, CppEditorCore)
