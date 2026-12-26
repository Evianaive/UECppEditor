#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Misc/Optional.h"
#include "Templates/UniquePtr.h"

// LSP positions are zero-based and measured in UTF-16 code units.
struct FCliceRange
{
    int32 Line = 0;
    int32 Character = 0;
    int32 EndLine = 0;
    int32 EndCharacter = 0;
};

struct FCliceDiagnostic : FCliceRange
{
    int32 Severity = 0;
    FString Message;
};

struct FCliceTextEdit : FCliceRange
{
    FString Text;
};

struct FCliceCompletion
{
    FString Label;
    FString InsertText;
    FString Detail;
    TOptional<FCliceRange> Replacement;
    TArray<FCliceTextEdit> AdditionalEdits;
    // LSP labelDetails is display-only. In particular it is never inserted.
    FString Parameters;
    FString Description;
    int32 Kind = 0;
};

struct FCliceSignatureHelp
{
    FString Label;
    int32 Start = INDEX_NONE;
    int32 End = INDEX_NONE;
};

enum class ECliceCompletionTrigger : uint8
{
    Invoked = 1,
    TriggerCharacter = 2,
    TriggerForIncompleteCompletions = 3
};

struct FCliceLocation
{
    FString Path;
    FCliceRange Range;
};

struct FCliceDocumentLink
{
    FCliceRange Source;
    FCliceLocation Target;
    FString Tooltip;
};

// Character and Length use UTF-16 code units, and tokens stay within one line.
struct FCliceSemanticToken
{
    int32 Line = 0;
    int32 Character = 0;
    int32 Length = 0;
    FString Type;
    TArray<FString> Modifiers;
};

DECLARE_DELEGATE_OneParam(FCliceStatusHandler, const FString&);
DECLARE_DELEGATE_OneParam(FCliceDiagnosticsHandler, const TArray<FCliceDiagnostic>&);
DECLARE_DELEGATE_OneParam(FCliceCompletionsHandler, const TArray<FCliceCompletion>&);
DECLARE_DELEGATE_OneParam(FCliceSignatureHandler, const FCliceSignatureHelp&);
DECLARE_DELEGATE_OneParam(FCliceDefinitionsHandler, const TArray<FCliceLocation>&);
DECLARE_DELEGATE_OneParam(FCliceDocumentLinksHandler, const TArray<FCliceDocumentLink>&);
DECLARE_DELEGATE_OneParam(FCliceSemanticTokensHandler, const TArray<FCliceSemanticToken>&);

// Call all methods on the same thread. Delegates are delivered on that thread.
class CPPEDITORCORE_API FCliceClient
{
public:
    FCliceClient();
    ~FCliceClient();

    FCliceClient(const FCliceClient&) = delete;
    FCliceClient& operator=(const FCliceClient&) = delete;

    static FString ResolveExecutable(const FString& Explicit = {});
    bool Start(const FString& Executable, const FString& WorkspaceRoot);
    void Stop();
    void Tick();
    bool IsRunning() const;
    bool IsReady() const;

    // Keep a dirty file synchronized when the view switches to another file.
    void OpenDocument(const FString& AbsolutePath, const FString& Text, bool bKeepPreviousOpen = false);
    void ChangeDocument(const FString& Text);
    void CloseDocument();
    void CloseDocument(const FString& AbsolutePath);
    void DocumentSaved();
    void DocumentSaved(const FString& AbsolutePath);
    bool IsCompletionTriggerCharacter(const FString& Character) const;
    bool RequestCompletion(int32 Line, int32 Utf16Character,
        ECliceCompletionTrigger Trigger = ECliceCompletionTrigger::Invoked, const FString& TriggerCharacter = {});
    bool RequestDefinition(int32 Line, int32 Utf16Character);
    bool RequestSignatureHelp(int32 Line, int32 Utf16Character);
    bool SupportsDocumentLinks() const;
    bool RequestDocumentLinks();

    FCliceStatusHandler OnStatus;
    FCliceDiagnosticsHandler OnDiagnostics;
    FCliceCompletionsHandler OnCompletions;
    FCliceSignatureHandler OnSignatureHelp;
    // Each delegate reports a completed request. Document changes cancel outstanding navigation requests.
    FCliceDefinitionsHandler OnDefinitions;
    FCliceDocumentLinksHandler OnDocumentLinks;
    FCliceSemanticTokensHandler OnSemanticTokens;

private:
    class FImpl;
    TUniquePtr<FImpl> Impl;
};
