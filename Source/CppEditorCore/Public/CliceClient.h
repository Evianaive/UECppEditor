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

struct FCliceCompletion
{
    FString Label;
    FString InsertText;
    FString Detail;
    TOptional<FCliceRange> Replacement;
};

DECLARE_DELEGATE_OneParam(FCliceStatusHandler, const FString&);
DECLARE_DELEGATE_OneParam(FCliceDiagnosticsHandler, const TArray<FCliceDiagnostic>&);
DECLARE_DELEGATE_OneParam(FCliceCompletionsHandler, const TArray<FCliceCompletion>&);

// Call all methods on the same thread. Delegates are delivered on that thread.
class CPPEDITORCORE_API FCliceClient
{
public:
    FCliceClient();
    ~FCliceClient();

    FCliceClient(const FCliceClient&) = delete;
    FCliceClient& operator=(const FCliceClient&) = delete;

    bool Start(const FString& Executable, const FString& WorkspaceRoot);
    void Stop();
    void Tick();
    bool IsRunning() const;
    bool IsReady() const;

    void OpenDocument(const FString& AbsolutePath, const FString& Text);
    void ChangeDocument(const FString& Text);
    void CloseDocument();
    void DocumentSaved();
    bool RequestCompletion(int32 Line, int32 Utf16Character);

    FCliceStatusHandler OnStatus;
    FCliceDiagnosticsHandler OnDiagnostics;
    FCliceCompletionsHandler OnCompletions;

private:
    class FImpl;
    TUniquePtr<FImpl> Impl;
};
