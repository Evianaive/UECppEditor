#include "CppLanguageServiceProvider.h"

#include "CliceClient.h"
#include "HAL/PlatformMisc.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"

FString FCliceClient::ResolveExecutable(const FString& Explicit)
{
    if (!Explicit.IsEmpty()) return Explicit;
    FString Override;
    if (FParse::Value(FCommandLine::Get(), TEXT("Clice="), Override)) return Override;
    const FString Configured = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_CLICE"));
    if (!Configured.IsEmpty())
        return !FPaths::IsRelative(Configured) && FPaths::FileExists(Configured) ? Configured : FString();
    const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("UECppEditor"));
    const FString Root = Plugin ? Plugin->GetBaseDir() : FPaths::ProjectPluginsDir() / TEXT("UECppEditor");
    const FString Installed = FPaths::ConvertRelativePathToFull(Root / TEXT("Binaries/ThirdParty/clice/bin/clice.exe"));
    return FPaths::FileExists(Installed) ? Installed : FString();
}

namespace
{
class FCppLanguageSession final : public ICppLanguageSession
{
    uint64 Version = 0;
    TArray<FCppLanguageCompletion> Items;
    FCppLanguageSignature Hint;
    FCliceClient Client;

    static FCppLanguageRange Range(const FCliceRange& Source)
    {
        return {Source.Line, Source.Character, Source.EndLine, Source.EndCharacter};
    }

public:
    bool Start(const FString& Executable, const FString& Workspace)
    {
        Client.OnCompletions.BindLambda([this](const TArray<FCliceCompletion>& Results)
        {
            Items.Reset(Results.Num());
            for (const auto& Result : Results)
            {
                auto& Item = Items.AddDefaulted_GetRef();
                Item.Label = Result.Label;
                Item.InsertText = Result.InsertText;
                Item.Detail = Result.Detail;
                Item.Parameters = Result.Parameters;
                Item.Description = Result.Description;
                if (Result.Replacement) Item.Replacement = Range(*Result.Replacement);
                for (const auto& Edit : Result.AdditionalEdits)
                    Item.AdditionalEdits.Add(FCppLanguageEdit{Range(Edit), Edit.Text});
            }
            ++Version;
        });
        Client.OnSignatureHelp.BindLambda([this](const FCliceSignatureHelp& Result)
        {
            Hint = {Result.Label, Result.Start, Result.End};
            ++Version;
        });
        return Client.Start(Executable, Workspace);
    }

    virtual void Tick() override { Client.Tick(); }
    virtual bool IsRunning() const override { return Client.IsRunning(); }
    virtual bool IsReady() const override { return Client.IsReady(); }
    virtual uint64 ResultVersion() const override { return Version; }
    virtual const TArray<FCppLanguageCompletion>& Completions() const override { return Items; }
    virtual const FCppLanguageSignature& Signature() const override { return Hint; }

    virtual void Request(const FString& AbsolutePath, const FString& Text, int32 Line, int32 Character,
        bool bComplete, bool bSignature) override
    {
        // Changing the document cancels outstanding request IDs before dispatch.
        Client.OpenDocument(AbsolutePath, Text);
        Items.Reset();
        Hint = {};
        ++Version;
        if (bComplete) Client.RequestCompletion(Line, Character);
        if (bSignature) Client.RequestSignatureHelp(Line, Character);
    }
};
}

bool FCppLanguageServiceProvider::IsAvailable() const
{
    const FString Executable = FCliceClient::ResolveExecutable();
    return !Executable.IsEmpty() && FPaths::FileExists(Executable);
}

TUniquePtr<ICppLanguageSession> FCppLanguageServiceProvider::CreateSession(const FString& Workspace)
{
    const FString Executable = FCliceClient::ResolveExecutable();
    if (Executable.IsEmpty()) return nullptr;
    auto Session = MakeUnique<FCppLanguageSession>();
    if (!Session->Start(Executable, Workspace)) return nullptr;
    return Session;
}
