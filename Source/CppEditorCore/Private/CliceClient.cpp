#include "CliceClient.h"
#include "CliceSemanticTokens.h"
#include "CompilationDatabase.h"

#include "Containers/Queue.h"
#include "Containers/StringConv.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "HAL/UnrealMemory.h"
#include "Logging/LogMacros.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogCppEditorClice, Log, All);

namespace
{
constexpr int32 MaximumHeaderBytes = 8192;
constexpr int32 MaximumMessageBytes = 32 * 1024 * 1024;
constexpr double InitializeTimeoutSeconds = 20.0;
constexpr double ShutdownTimeoutSeconds = 1.5;
constexpr double DiagnosticDelaySeconds = 0.25;

FString ToFileUri(const FString& Path)
{
    const bool bUnc = Path.StartsWith(TEXT("//"));
    FString Uri = bUnc ? TEXT("file://") : TEXT("file:///");
    const FTCHARToUTF8 Utf8(*Path, Path.Len());
    for (int32 Index = bUnc ? 2 : 0; Index < Utf8.Length(); ++Index)
    {
        const uint8 Byte = static_cast<uint8>(Utf8.Get()[Index]);
        const bool bUnreserved = (Byte >= 'a' && Byte <= 'z') || (Byte >= 'A' && Byte <= 'Z')
            || (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '.' || Byte == '_' || Byte == '~';
        if (bUnreserved || Byte == '/' || (Byte == ':' && Index == 1))
        {
            Uri.AppendChar(static_cast<TCHAR>(Byte));
        }
        else
        {
            Uri += FString::Printf(TEXT("%%%02X"), static_cast<uint32>(Byte));
        }
    }
    return Uri;
}

int32 HexDigit(uint8 Byte)
{
    if (Byte >= '0' && Byte <= '9')
    {
        return Byte - '0';
    }
    if (Byte >= 'A' && Byte <= 'F')
    {
        return Byte - 'A' + 10;
    }
    if (Byte >= 'a' && Byte <= 'f')
    {
        return Byte - 'a' + 10;
    }
    return INDEX_NONE;
}

FString FromFileUri(const FString& Uri)
{
    if (!Uri.StartsWith(TEXT("file://"), ESearchCase::IgnoreCase))
    {
        return {};
    }
    int32 PathEnd = Uri.Len();
    int32 Separator = INDEX_NONE;
    if (Uri.FindChar('?', Separator))
    {
        PathEnd = Separator;
    }
    if (Uri.FindChar('#', Separator))
    {
        PathEnd = FMath::Min(PathEnd, Separator);
    }
    FString PathPart = Uri.Mid(7, PathEnd - 7);
    if (PathPart.StartsWith(TEXT("localhost/"), ESearchCase::IgnoreCase))
    {
        PathPart.RightChopInline(9, EAllowShrinking::No);
    }
    const FTCHARToUTF8 Utf8(*PathPart, PathPart.Len());
    TArray<uint8> Bytes;
    Bytes.Reserve(Utf8.Length());
    for (int32 Index = 0; Index < Utf8.Length(); ++Index)
    {
        const uint8 Byte = static_cast<uint8>(Utf8.Get()[Index]);
        if (Byte == '%' && Index + 2 < Utf8.Length())
        {
            const int32 High = HexDigit(static_cast<uint8>(Utf8.Get()[Index + 1]));
            const int32 Low = HexDigit(static_cast<uint8>(Utf8.Get()[Index + 2]));
            if (High != INDEX_NONE && Low != INDEX_NONE)
            {
                Bytes.Add(static_cast<uint8>((High << 4) | Low));
                Index += 2;
                continue;
            }
        }
        Bytes.Add(Byte);
    }
    if (Bytes.IsEmpty() || Bytes.Contains(uint8(0)))
    {
        return {};
    }
    const FUTF8ToTCHAR Decoded(reinterpret_cast<const UTF8CHAR*>(Bytes.GetData()), Bytes.Num());
    FString Path(Decoded.Length(), Decoded.Get());
    if (Path.Len() > 2 && Path[0] == '/' && Path[2] == ':')
    {
        Path.RightChopInline(1, EAllowShrinking::No);
    }
    else if (!Path.StartsWith(TEXT("/")))
    {
        Path = TEXT("//") + Path;
    }
    FPaths::NormalizeFilename(Path);
    return Path;
}

TSharedPtr<FJsonObject> ObjectField(const FJsonObject& Object, const TCHAR* Field)
{
    const TSharedPtr<FJsonObject>* Value = nullptr;
    return Object.TryGetObjectField(Field, Value) ? *Value : nullptr;
}

bool HasProvider(const FJsonObject& Capabilities, const TCHAR* Field)
{
    const TSharedPtr<FJsonValue> Provider = Capabilities.TryGetField(Field);
    bool bEnabled = false;
    return Provider && (Provider->Type == EJson::Object
        || (Provider->Type == EJson::Boolean && Provider->TryGetBool(bEnabled) && bEnabled));
}

TSharedRef<FJsonObject> Position(int32 Line, int32 Character)
{
    const TSharedRef<FJsonObject> Value = MakeShared<FJsonObject>();
    Value->SetNumberField(TEXT("line"), Line);
    Value->SetNumberField(TEXT("character"), Character);
    return Value;
}

FString NormalizeDocumentPath(const FString& Path)
{
    FString Normalized = FPaths::ConvertRelativePathToFull(Path);
    FPaths::NormalizeFilename(Normalized);
    FPaths::CollapseRelativeDirectories(Normalized);
    return Normalized;
}

struct FDocumentSnapshot
{
    FString Path;
    FString Uri;
    FString Text;
    int32 Version = 0;
    bool bAnnounced = false;

    TSharedRef<FJsonObject> Identifier() const
    {
        const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
        Result->SetStringField(TEXT("uri"), Uri);
        return Result;
    }
};

TSharedRef<FJsonObject> EntireTextRange(const FString& Text)
{
    int32 Line = 0;
    int32 Character = 0;
    for (int32 Index = 0; Index < Text.Len(); ++Index)
    {
        if (Text[Index] == TEXT('\r') || Text[Index] == TEXT('\n'))
        {
            if (Text[Index] == TEXT('\r') && Index + 1 < Text.Len() && Text[Index + 1] == TEXT('\n'))
            {
                ++Index;
            }
            ++Line;
            Character = 0;
        }
        else
        {
            ++Character;
        }
    }
    const TSharedRef<FJsonObject> Range = MakeShared<FJsonObject>();
    Range->SetObjectField(TEXT("start"), Position(0, 0));
    Range->SetObjectField(TEXT("end"), Position(Line, Character));
    return Range;
}

bool TryReadRange(const FJsonObject& Range, FCliceRange& Result)
{
    const TSharedPtr<FJsonObject> Start = ObjectField(Range, TEXT("start"));
    const TSharedPtr<FJsonObject> End = ObjectField(Range, TEXT("end"));
    return Start && End
        && Start->TryGetNumberField(TEXT("line"), Result.Line)
        && Start->TryGetNumberField(TEXT("character"), Result.Character)
        && End->TryGetNumberField(TEXT("line"), Result.EndLine)
        && End->TryGetNumberField(TEXT("character"), Result.EndCharacter)
        && Result.Line >= 0 && Result.Character >= 0 && Result.EndCharacter >= 0
        && (Result.EndLine > Result.Line || (Result.EndLine == Result.Line && Result.EndCharacter >= Result.Character));
}

bool TryReadLocation(const FJsonObject& Object, FCliceLocation& Location)
{
    FString Uri;
    if (Object.TryGetStringField(TEXT("targetUri"), Uri))
    {
        // LocationLink can describe a large target range and a more precise identifier range.
        const TSharedPtr<FJsonObject> Selection = ObjectField(Object, TEXT("targetSelectionRange"));
        if (!Selection || !TryReadRange(*Selection, Location.Range))
        {
            const TSharedPtr<FJsonObject> TargetRange = ObjectField(Object, TEXT("targetRange"));
            if (!TargetRange || !TryReadRange(*TargetRange, Location.Range))
            {
                return false;
            }
        }
    }
    else
    {
        const TSharedPtr<FJsonObject> Range = ObjectField(Object, TEXT("range"));
        if (!Object.TryGetStringField(TEXT("uri"), Uri) || !Range || !TryReadRange(*Range, Location.Range))
        {
            return false;
        }
    }
    Location.Path = FromFileUri(Uri);
    return !Location.Path.IsEmpty() && !FPaths::IsRelative(Location.Path);
}

FCliceCompletion ReadCompletion(const FJsonObject& Item, const TSharedPtr<FJsonObject>& Defaults)
{
    FCliceCompletion Completion;
    Item.TryGetStringField(TEXT("label"), Completion.Label);
    Item.TryGetStringField(TEXT("detail"), Completion.Detail);
    Item.TryGetNumberField(TEXT("kind"), Completion.Kind);
    if (const auto Label = ObjectField(Item, TEXT("labelDetails")))
    {
        Label->TryGetStringField(TEXT("detail"), Completion.Parameters);
        Label->TryGetStringField(TEXT("description"), Completion.Description);
    }
    const TSharedPtr<FJsonObject> TextEdit = ObjectField(Item, TEXT("textEdit"));
    TSharedPtr<FJsonObject> Replacement;
    if (TextEdit)
    {
        if (!TextEdit->TryGetStringField(TEXT("newText"), Completion.InsertText))
        {
            return {};
        }
        Replacement = ObjectField(*TextEdit, TEXT("range"));
        if (!Replacement)
        {
            Replacement = ObjectField(*TextEdit, TEXT("insert"));
        }
    }
    else
    {
        if (Defaults)
        {
            Replacement = ObjectField(*Defaults, TEXT("editRange"));
            if (Replacement)
            {
                const TSharedPtr<FJsonObject> Insert = ObjectField(*Replacement, TEXT("insert"));
                Replacement = Insert ? Insert : Replacement;
            }
        }
        if (!Item.TryGetStringField(TEXT("textEditText"), Completion.InsertText)
            && !Item.TryGetStringField(TEXT("insertText"), Completion.InsertText))
        {
            Completion.InsertText = Completion.Label;
        }
    }
    FCliceRange Range;
    if (Replacement)
    {
        if (!TryReadRange(*Replacement, Range))
        {
            return {};
        }
        Completion.Replacement = Range;
    }
    const TArray<TSharedPtr<FJsonValue>>* AdditionalEdits = nullptr;
    if (Item.TryGetArrayField(TEXT("additionalTextEdits"), AdditionalEdits))
    {
        for (const TSharedPtr<FJsonValue>& Value : *AdditionalEdits)
        {
            const TSharedPtr<FJsonObject>* Edit = nullptr;
            if (!Value || !Value->TryGetObject(Edit) || !*Edit)
            {
                return {};
            }
            FCliceTextEdit Parsed;
            const TSharedPtr<FJsonObject> EditRange = ObjectField(**Edit, TEXT("range"));
            if (!EditRange || !TryReadRange(*EditRange, Parsed) || !(*Edit)->TryGetStringField(TEXT("newText"), Parsed.Text))
            {
                return {};
            }
            const FString Preview = Parsed.Text.TrimStartAndEnd();
            if (Preview.StartsWith(TEXT("#include ")) && !Preview.Contains(TEXT("\n")))
            {
                if (!Completion.Detail.IsEmpty())
                {
                    Completion.Detail += TEXT("  ");
                }
                Completion.Detail += Preview;
            }
            Completion.AdditionalEdits.Add(MoveTemp(Parsed));
        }
    }
    return Completion;
}

// Native-event calls go through the public function. Keep clice's ordering
// except when Tab would call its paired implementation on an object directly.
void PreferEventEntry(TArray<FCliceCompletion>& Items, const FString& Text, int32 Line, int32 Column)
{
    constexpr TCHAR Suffix[] = TEXT("_Implementation");
    if (Items.Num() < 2 || (Items[0].Kind != 2 && Items[0].Kind != 3) ||
        !Items[0].Label.EndsWith(Suffix, ESearchCase::CaseSensitive)) return;
    const FString Entry = Items[0].Label.LeftChop(UE_ARRAY_COUNT(Suffix) - 1);
    if (Entry.IsEmpty() || Line < 0 || Column < 0) return;

    int32 Start = 0;
    for (int32 Row = 0; Row < Line; ++Row)
    {
        const int32 Break = Text.Find(TEXT("\n"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Start);
        if (Break == INDEX_NONE) return;
        Start = Break + 1;
    }
    if (Column > Text.Len() - Start) return;
    const int32 End = Start + Column;
    int32 At = End;
    while (At > Start && (FChar::IsAlnum(Text[At - 1]) || Text[At - 1] == TEXT('_'))) --At;
    if (At != End && !Entry.StartsWith(Text.Mid(At, End - At), ESearchCase::IgnoreCase)) return;
    while (At > Start && FChar::IsWhitespace(Text[At - 1])) --At;
    if (!(At > Start && Text[At - 1] == TEXT('.')) &&
        !(At >= Start + 2 && Text[At - 2] == TEXT('-') && Text[At - 1] == TEXT('>'))) return;

    const int32 EntryIndex = Items.IndexOfByPredicate([&](const FCliceCompletion& Candidate)
    {
        return Candidate.Label.Equals(Entry, ESearchCase::CaseSensitive) &&
            (Candidate.Kind == 2 || Candidate.Kind == 3); // LSP Method or Function
    });
    if (EntryIndex != INDEX_NONE) Items.Swap(0, EntryIndex);
}

class FClicePipeWriter final : public FRunnable
{
public:
    explicit FClicePipeWriter(void* InPipe) : Pipe(InPipe) {}

    bool Send(TArray<uint8>&& Frame)
    {
        const int32 FrameBytes = Frame.Num();
        if (bFailed || PendingBytes + FrameBytes > MaximumMessageBytes)
        {
            return false;
        }
        PendingBytes += FrameBytes;
        Queue.Enqueue(MoveTemp(Frame));
        Wake->Trigger();
        return true;
    }

    bool HasFailed() const { return bFailed; }

    virtual uint32 Run() override
    {
        TArray<uint8> Frame;
        while (!bStopping)
        {
            Wake->Wait();
            while (!bStopping && Queue.Dequeue(Frame))
            {
                int32 Offset = 0;
                while (Offset < Frame.Num() && !bStopping)
                {
                    int32 Written = 0;
                    if (!FPlatformProcess::WritePipe(Pipe, Frame.GetData() + Offset, Frame.Num() - Offset, &Written) || Written <= 0)
                    {
                        bFailed = true;
                        return 1;
                    }
                    Offset += Written;
                }
                PendingBytes -= Frame.Num();
                Frame.Reset();
            }
        }
        return 0;
    }

    virtual void Stop() override
    {
        bStopping = true;
        Wake->Trigger();
    }

private:
    void* Pipe;
    FEventRef Wake;
    TQueue<TArray<uint8>, EQueueMode::Spsc> Queue;
    std::atomic<bool> bStopping{false};
    std::atomic<bool> bFailed{false};
    std::atomic<int32> PendingBytes{0};
};
}

class FCliceClient::FImpl
{
public:
    explicit FImpl(FCliceClient& InOwner) : Owner(InOwner) {}
    ~FImpl() { ReleaseProcess(true); }

    bool Start(const FString& Executable, const FString& WorkspaceRoot);
    void Stop();
    void Tick();

    bool IsRunning() const { return State != EState::Stopped || bWaitingForDatabase || bRestartServer; }
    bool IsReady() const { return State == EState::Ready; }
    void OpenDocument(const FString& AbsolutePath, const FString& Text, bool bKeepPreviousOpen);
    void ChangeDocument(const FString& Text);
    void CloseDocument();
    void CloseDocument(const FString& AbsolutePath);
    void DocumentSaved(const FString& AbsolutePath);
    bool IsCompletionTriggerCharacter(const FString& Character) const;
    bool RequestCompletion(int32 Line, int32 Character, ECliceCompletionTrigger Trigger, const FString& TriggerCharacter);
    bool RequestSignatureHelp(int32 Line, int32 Character);
    bool RequestDefinition(int32 Line, int32 Character);
    bool SupportsDocumentLinks() const { return IsReady() && bSupportsDocumentLinks; }
    bool RequestDocumentLinks();

private:
    enum class EState
    {
        Stopped,
        Initializing,
        Ready,
        ShuttingDown,
        Exiting
    };

    bool StartServer();
    void StopServer();
    void TickServer();
    void ReleaseProcess(bool bTerminate);
    void Fail(const FString& Message);
    void Status(const FString& Message) { Owner.OnStatus.ExecuteIfBound(Message); }
    void ClearResults();
    void CancelRequest(int32& Id);
    void CancelDocumentRequests();
    void ScheduleAnalysis();
    void RequestDueAnalysis();
    bool AnnounceDocument(FDocumentSnapshot& Snapshot);
    void NotifyDocumentClosed(const FDocumentSnapshot& Snapshot);
    bool Send(const TSharedRef<FJsonObject>& Message);
    bool Notify(const TCHAR* Method, const TSharedPtr<FJsonObject>& Params = nullptr);
    bool Request(const TCHAR* Method, int32 Id, const TSharedPtr<FJsonObject>& Params = nullptr);
    TSharedRef<FJsonObject> Document() const { return ActiveDocument.Identifier(); }
    TArray<TSharedPtr<FJsonValue>> Folders() const;
    void ConsumeMessages();
    bool ReadHeader();
    void Receive(const FJsonObject& Message);
    void Initialized(const FJsonObject& Response);
    void PushDiagnostics(const FJsonObject& Params);
    void DeliverDiagnostics(const FJsonObject& Report, const TCHAR* Field);
    void Completions(const FJsonObject& Response);
    void SignatureHelp(const FJsonObject& Response);
    void Definitions(const FJsonObject& Response);
    void DocumentLinks(const FJsonObject& Response);
    void SemanticTokens(const FJsonObject& Response);
    void ReadErrorPipe();

    FCliceClient& Owner;
    EState State = EState::Stopped;
    FProcHandle Process;
    void* StdIn = nullptr;
    void* StdOut = nullptr;
    void* StdErr = nullptr;
    TUniquePtr<FClicePipeWriter> PipeWriter;
    TUniquePtr<FRunnableThread> WriterThread;
    TArray<uint8> ReceivedBytes;
    TArray<uint8> ErrorBytes;
    FString LastServerLog;
    FString RootPath;
    FString ExecutablePath;
    FString DatabaseGeneration;
    TUniquePtr<FCompilationDatabase> Database;
    FDocumentSnapshot ActiveDocument;
    TMap<FString, FDocumentSnapshot> RetainedDocuments;
    TArray<FString> CompletionTriggerCharacters;
    FCliceSemanticTokensLegend SemanticLegend;
    int32 NextDocumentVersion = 0;
    int32 ExpectedBodyBytes = INDEX_NONE;
    int32 SyncKind = 0;
    int32 RequestId = 0;
    int32 InitializeId = 0;
    int32 ShutdownId = 0;
    int32 CompletionId = 0;
    int32 CompletionLine = 0;
    int32 CompletionColumn = 0;
    int32 SignatureId = 0;
    bool bSupportsSignatureHelp = false;
    int32 DiagnosticsId = 0;
    int32 SemanticTokensId = 0;
    int32 SemanticTokensVersion = 0;
    int32 DefinitionId = 0;
    int32 DefinitionVersion = 0;
    int32 DocumentLinksId = 0;
    int32 DocumentLinksVersion = 0;
    bool bOpenClose = false;
    bool bPullDiagnostics = false;
    bool bSupportsDefinition = false;
    bool bSupportsDocumentLinks = false;
    bool bSendSave = false;
    bool bSendSaveText = false;
    bool bWaitingForDatabase = false;
    bool bRestartServer = false;
    double Deadline = 0.0;
    bool bSemanticTokensPending = false;
    double DiagnosticsAt = 0.0;
};

bool FCliceClient::FImpl::Start(const FString& Executable, const FString& WorkspaceRoot)
{
    Database.Reset();
    DatabaseGeneration.Reset();
    bWaitingForDatabase = false;
    bRestartServer = false;
    ReleaseProcess(true);
    ClearResults();

#if PLATFORM_WINDOWS
    ExecutablePath = FPaths::ConvertRelativePathToFull(Executable);
    if (Executable.IsEmpty() || !FPaths::FileExists(ExecutablePath)
        || FPaths::GetCleanFilename(ExecutablePath).StartsWith(TEXT("ToDesk"), ESearchCase::IgnoreCase))
    {
        Status(TEXT("Select the path to clice.exe."));
        return false;
    }
    RootPath = FPaths::ConvertRelativePathToFull(WorkspaceRoot);
    FPaths::NormalizeDirectoryName(RootPath);
    FPaths::CollapseRelativeDirectories(RootPath);
    if (RootPath.Len() == 2 && RootPath[1] == ':')
    {
        RootPath.AppendChar('/');
    }
    if (WorkspaceRoot.IsEmpty() || !FPaths::DirectoryExists(RootPath))
    {
        Status(TEXT("Select an existing clice workspace directory."));
        return false;
    }

    if (FParse::Param(FCommandLine::Get(), TEXT("CppEditorManualDatabase")))
    {
        return StartServer();
    }
    Database = MakeUnique<FCompilationDatabase>(RootPath);
    bWaitingForDatabase = true;
    Status(TEXT("Checking the compilation database…"));
    return true;
#else
    Status(TEXT("The clice transport is currently supported on Win64."));
    return false;
#endif
}

bool FCliceClient::FImpl::StartServer()
{
#if PLATFORM_WINDOWS
    void* ChildIn = nullptr;
    void* ChildOut = nullptr;
    void* ChildErr = nullptr;
    const bool bHavePipes = FPlatformProcess::CreatePipe(ChildIn, StdIn, true)
        && FPlatformProcess::CreatePipe(StdOut, ChildOut)
        && FPlatformProcess::CreatePipe(StdErr, ChildErr);
    if (bHavePipes)
    {
        // The root goes through initialize. The CLI --workspace option skips that handshake.
        Process = FPlatformProcess::CreateProc(*ExecutablePath, TEXT("serve --mode pipe"),
            false, true, true, nullptr, 0, *RootPath, ChildOut, ChildIn, ChildErr);
    }
    FPlatformProcess::ClosePipe(ChildIn, ChildOut);
    FPlatformProcess::ClosePipe(nullptr, ChildErr);
    if (!Process.IsValid())
    {
        Fail(TEXT("Could not launch the clice language server."));
        return false;
    }

    PipeWriter = MakeUnique<FClicePipeWriter>(StdIn);
    WriterThread.Reset(FRunnableThread::Create(PipeWriter.Get(), TEXT("CppEditorCliceStdin")));
    if (!WriterThread)
    {
        Fail(TEXT("Could not start the clice transport."));
        return false;
    }

    const TSharedRef<FJsonObject> General = MakeShared<FJsonObject>();
    General->SetArrayField(TEXT("positionEncodings"), {MakeShared<FJsonValueString>(TEXT("utf-16"))});
    const TSharedRef<FJsonObject> PublishDiagnostics = MakeShared<FJsonObject>();
    PublishDiagnostics->SetBoolField(TEXT("versionSupport"), true);
    const TSharedRef<FJsonObject> Diagnostic = MakeShared<FJsonObject>();
    Diagnostic->SetBoolField(TEXT("relatedDocumentSupport"), false);
    const TSharedRef<FJsonObject> CompletionItem = MakeShared<FJsonObject>();
    CompletionItem->SetBoolField(TEXT("snippetSupport"), false);
    CompletionItem->SetBoolField(TEXT("labelDetailsSupport"), true);
    const TSharedRef<FJsonObject> Completion = MakeShared<FJsonObject>();
    Completion->SetObjectField(TEXT("completionItem"), CompletionItem);
    Completion->SetBoolField(TEXT("contextSupport"), true);
    const TSharedRef<FJsonObject> Definition = MakeShared<FJsonObject>();
    Definition->SetBoolField(TEXT("linkSupport"), true);
    const TSharedRef<FJsonObject> DocumentLink = MakeShared<FJsonObject>();
    DocumentLink->SetBoolField(TEXT("tooltipSupport"), true);
    const TSharedRef<FJsonObject> TextDocument = MakeShared<FJsonObject>();
    TextDocument->SetObjectField(TEXT("publishDiagnostics"), PublishDiagnostics);
    TextDocument->SetObjectField(TEXT("diagnostic"), Diagnostic);
    TextDocument->SetObjectField(TEXT("completion"), Completion);
    const auto ParameterInfo = MakeShared<FJsonObject>();
    ParameterInfo->SetBoolField(TEXT("labelOffsetSupport"), true);
    const auto SignatureInfo = MakeShared<FJsonObject>();
    SignatureInfo->SetObjectField(TEXT("parameterInformation"), ParameterInfo);
    SignatureInfo->SetBoolField(TEXT("activeParameterSupport"), true);
    const auto Signature = MakeShared<FJsonObject>();
    Signature->SetObjectField(TEXT("signatureInformation"), SignatureInfo);
    TextDocument->SetObjectField(TEXT("signatureHelp"), Signature);
    TextDocument->SetObjectField(TEXT("definition"), Definition);
    TextDocument->SetObjectField(TEXT("documentLink"), DocumentLink);
    TextDocument->SetObjectField(TEXT("semanticTokens"), FCliceSemanticTokensLegend::CreateClientCapabilities());
    const TSharedRef<FJsonObject> Capabilities = MakeShared<FJsonObject>();
    Capabilities->SetObjectField(TEXT("general"), General);
    Capabilities->SetObjectField(TEXT("textDocument"), TextDocument);

    const TSharedRef<FJsonObject> Workers = MakeShared<FJsonObject>();
    Workers->SetNumberField(TEXT("foreground"), 1);
    Workers->SetNumberField(TEXT("background"), 1);
    Workers->SetNumberField(TEXT("max"), 2);
    const TSharedRef<FJsonObject> Options = MakeShared<FJsonObject>();
    Options->SetObjectField(TEXT("workers"), Workers);

    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetNumberField(TEXT("processId"), FPlatformProcess::GetCurrentProcessId());
    Params->SetStringField(TEXT("rootUri"), ToFileUri(RootPath));
    Params->SetArrayField(TEXT("workspaceFolders"), Folders());
    Params->SetObjectField(TEXT("capabilities"), Capabilities);
    Params->SetObjectField(TEXT("initializationOptions"), Options);

    State = EState::Initializing;
    Deadline = FPlatformTime::Seconds() + InitializeTimeoutSeconds;
    InitializeId = ++RequestId;
    if (!Request(TEXT("initialize"), InitializeId, Params))
    {
        Fail(TEXT("Could not send the clice initialize request."));
        return false;
    }
    Status(TEXT("Connecting to clice…"));
    return true;
#else
    return false;
#endif
}

void FCliceClient::FImpl::Stop()
{
    Database.Reset();
    bWaitingForDatabase = false;
    bRestartServer = false;
    StopServer();
}

void FCliceClient::FImpl::StopServer()
{
    if (State == EState::Ready)
    {
        CancelDocumentRequests();
        ShutdownId = ++RequestId;
        State = EState::ShuttingDown;
        Deadline = FPlatformTime::Seconds() + ShutdownTimeoutSeconds;
        if (Request(TEXT("shutdown"), ShutdownId))
        {
            Owner.OnSemanticTokens.ExecuteIfBound(TArray<FCliceSemanticToken>());
            Status(TEXT("Disconnecting from clice…"));
            return;
        }
    }
    else if (State == EState::ShuttingDown || State == EState::Exiting)
    {
        return;
    }

    ReleaseProcess(true);
    ClearResults();
    Status(TEXT("clice disconnected."));
}

void FCliceClient::FImpl::Tick()
{
    TickServer();
    if (!IsRunning())
    {
        Database.Reset();
        return;
    }
    if (Database)
    {
        if (TOptional<FCompilationDatabase::FResult> Result = Database->Tick())
        {
            if (!Result->Message.IsEmpty())
            {
                Status(Result->Message);
            }
            if (bWaitingForDatabase)
            {
                bWaitingForDatabase = false;
                DatabaseGeneration = MoveTemp(Result->Generation);
                StartServer();
            }
            else if (!Result->Generation.IsEmpty() && Result->Generation != DatabaseGeneration)
            {
                DatabaseGeneration = MoveTemp(Result->Generation);
                UE_LOG(LogCppEditorClice, Display, TEXT("Reconnecting clice for compilation database %s"), *DatabaseGeneration);
                bRestartServer = true;
                StopServer();
            }
        }
    }
    if (bRestartServer && State == EState::Stopped)
    {
        bRestartServer = false;
        StartServer();
    }
}

void FCliceClient::FImpl::TickServer()
{
    if (State == EState::Stopped)
    {
        return;
    }
    ReadErrorPipe();
    TArray<uint8> Bytes;
    if (FPlatformProcess::ReadPipeToArray(StdOut, Bytes))
    {
        ReceivedBytes.Append(Bytes);
    }
    if (ReceivedBytes.Num() > MaximumMessageBytes + MaximumHeaderBytes)
    {
        Fail(TEXT("clice sent an oversized response."));
        return;
    }
    ConsumeMessages();

    if (State == EState::Stopped)
    {
        return;
    }
    int32 ExitCode = 0;
    const bool bExited = FPlatformProcess::GetProcReturnCode(Process, &ExitCode);
    if (State == EState::Exiting || State == EState::ShuttingDown)
    {
        if (bExited || FPlatformTime::Seconds() >= Deadline || PipeWriter->HasFailed())
        {
            ReleaseProcess(!bExited);
            ClearResults();
            Status(TEXT("clice disconnected."));
        }
        return;
    }
    if (bExited)
    {
        FString Reason = FString::Printf(TEXT("clice exited (%d)."), ExitCode);
        if (!LastServerLog.IsEmpty())
        {
            Reason += TEXT(" ") + LastServerLog;
        }
        Fail(Reason);
    }
    else if (PipeWriter->HasFailed())
    {
        Fail(TEXT("The clice input pipe closed."));
    }
    else if (State == EState::Initializing && FPlatformTime::Seconds() >= Deadline)
    {
        Fail(TEXT("clice did not respond to initialize."));
    }
    else if (IsReady())
    {
        RequestDueAnalysis();
    }
}

void FCliceClient::FImpl::ReleaseProcess(bool bTerminate)
{
    if (PipeWriter)
    {
        PipeWriter->Stop();
    }
    if (Process.IsValid() && bTerminate && FPlatformProcess::IsProcRunning(Process))
    {
        // clice workers use their own pipes and exit when their server closes those pipes.
        FPlatformProcess::TerminateProc(Process);
    }
    // Process termination releases its read handle if a write is blocked.
    if (WriterThread)
    {
        WriterThread->WaitForCompletion();
        WriterThread.Reset();
    }
    PipeWriter.Reset();
    FPlatformProcess::ClosePipe(StdOut, StdIn);
    FPlatformProcess::ClosePipe(StdErr, nullptr);
    StdIn = nullptr;
    StdOut = nullptr;
    StdErr = nullptr;
    if (Process.IsValid())
    {
        FPlatformProcess::CloseProc(Process);
    }
    State = EState::Stopped;
    ReceivedBytes.Reset();
    ErrorBytes.Reset();
    LastServerLog.Reset();
    ExpectedBodyBytes = INDEX_NONE;
    ActiveDocument.bAnnounced = false;
    for (auto& Pair : RetainedDocuments)
    {
        Pair.Value.bAnnounced = false;
    }
    RequestId = 0;
    CompletionId = 0;
    SignatureId = 0;
    bSupportsSignatureHelp = false;
    DiagnosticsId = 0;
    SemanticTokensId = 0;
    SemanticTokensVersion = 0;
    DefinitionId = 0;
    DefinitionVersion = 0;
    DocumentLinksId = 0;
    DocumentLinksVersion = 0;
    bSemanticTokensPending = false;
    DiagnosticsAt = 0.0;
    SemanticLegend = {};
    CompletionTriggerCharacters.Reset();
    SyncKind = 0;
    bOpenClose = false;
    bPullDiagnostics = false;
    bSupportsDefinition = false;
    bSupportsDocumentLinks = false;
    bSendSave = false;
    bSendSaveText = false;
}

void FCliceClient::FImpl::Fail(const FString& Message)
{
    ReleaseProcess(true);
    ClearResults();
    Status(Message);
}

void FCliceClient::FImpl::ClearResults()
{
    Owner.OnDiagnostics.ExecuteIfBound(TArray<FCliceDiagnostic>());
    Owner.OnCompletions.ExecuteIfBound(TArray<FCliceCompletion>());
    Owner.OnSemanticTokens.ExecuteIfBound(TArray<FCliceSemanticToken>());
}

void FCliceClient::FImpl::CancelRequest(int32& Id)
{
    if (Id != 0 && IsReady())
    {
        const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
        Params->SetNumberField(TEXT("id"), Id);
        Notify(TEXT("$/cancelRequest"), Params);
    }
    Id = 0;
}

void FCliceClient::FImpl::CancelDocumentRequests()
{
    bSemanticTokensPending = false;
    DiagnosticsAt = 0.0;
    CancelRequest(CompletionId);
    CancelRequest(SignatureId);
    CancelRequest(DiagnosticsId);
    CancelRequest(SemanticTokensId);
    CancelRequest(DefinitionId);
    CancelRequest(DocumentLinksId);
}

void FCliceClient::FImpl::ScheduleAnalysis()
{
    // Coalesce changes up to the next pump. Interactive requests (such as
    // completion) can still be queued first. Only diagnostics need a pause.
    const bool bReady = IsReady() && ActiveDocument.bAnnounced;
    bSemanticTokensPending = bReady && SemanticLegend.IsValid() && Owner.OnSemanticTokens.IsBound();
    DiagnosticsAt = bReady && bPullDiagnostics ? FPlatformTime::Seconds() + DiagnosticDelaySeconds : 0.0;
}

void FCliceClient::FImpl::RequestDueAnalysis()
{
    const bool bDiagnosticsDue = DiagnosticsAt > 0.0 && FPlatformTime::Seconds() >= DiagnosticsAt;
    if (!bSemanticTokensPending && !bDiagnosticsDue) return;

    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetObjectField(TEXT("textDocument"), Document());
    if (bSemanticTokensPending)
    {
        bSemanticTokensPending = false;
        SemanticTokensVersion = ActiveDocument.Version;
        SemanticTokensId = ++RequestId;
        if (!Request(TEXT("textDocument/semanticTokens/full"), SemanticTokensId, Params))
        {
            Fail(TEXT("Could not request semantic highlighting from clice."));
            return;
        }
    }
    if (bDiagnosticsDue)
    {
        DiagnosticsAt = 0.0;
        DiagnosticsId = ++RequestId;
        if (!Request(TEXT("textDocument/diagnostic"), DiagnosticsId, Params))
        {
            Fail(TEXT("Could not request diagnostics from clice."));
        }
    }
}

void FCliceClient::FImpl::OpenDocument(const FString& AbsolutePath, const FString& Text, bool bKeepPreviousOpen)
{
    if (AbsolutePath.IsEmpty())
    {
        CloseDocument();
        return;
    }
    FString Path = NormalizeDocumentPath(AbsolutePath);
    if (Path.Equals(ActiveDocument.Path, ESearchCase::IgnoreCase))
    {
        ChangeDocument(Text);
        return;
    }
    CancelDocumentRequests();
    if (bKeepPreviousOpen && !ActiveDocument.Path.IsEmpty())
    {
        const FString PreviousPath = ActiveDocument.Path;
        RetainedDocuments.Add(PreviousPath, MoveTemp(ActiveDocument));
    }
    else
    {
        NotifyDocumentClosed(ActiveDocument);
    }
    ActiveDocument = {};
    ClearResults();

    if (RetainedDocuments.RemoveAndCopyValue(Path, ActiveDocument))
    {
        ChangeDocument(Text);
    }
    else
    {
        ActiveDocument = {MoveTemp(Path), {}, Text, ++NextDocumentVersion};
        ActiveDocument.Uri = ToFileUri(ActiveDocument.Path);
    }
    if (AnnounceDocument(ActiveDocument))
    {
        ScheduleAnalysis();
    }
}

bool FCliceClient::FImpl::AnnounceDocument(FDocumentSnapshot& Snapshot)
{
    if (!IsReady() || Snapshot.Path.IsEmpty() || Snapshot.bAnnounced)
    {
        return IsReady();
    }
    if (bOpenClose)
    {
        const TSharedRef<FJsonObject> TextDocument = Snapshot.Identifier();
        TextDocument->SetStringField(TEXT("languageId"), TEXT("cpp"));
        TextDocument->SetStringField(TEXT("text"), Snapshot.Text);
        TextDocument->SetNumberField(TEXT("version"), Snapshot.Version);
        const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
        Params->SetObjectField(TEXT("textDocument"), TextDocument);
        if (!Notify(TEXT("textDocument/didOpen"), Params))
        {
            Fail(TEXT("Could not send the open document to clice."));
            return false;
        }
    }
    Snapshot.bAnnounced = true;
    return true;
}

void FCliceClient::FImpl::ChangeDocument(const FString& Text)
{
    if (ActiveDocument.Path.IsEmpty()) return;
    if (ActiveDocument.Text.Equals(Text, ESearchCase::CaseSensitive))
    {
        // An edit followed by an undo before the next sync can invalidate the
        // local coloring without changing the server version. Reuse any in-flight
        // response, otherwise refresh only the colors for this exact snapshot.
        if (IsReady() && ActiveDocument.bAnnounced && !SemanticTokensId &&
            SemanticLegend.IsValid() && Owner.OnSemanticTokens.IsBound())
            bSemanticTokensPending = true;
        return;
    }
    CancelDocumentRequests();
    ActiveDocument.Version = ++NextDocumentVersion;
    TSharedPtr<FJsonObject> Params;
    if (IsReady() && ActiveDocument.bAnnounced && SyncKind != 0)
    {
        const TSharedRef<FJsonObject> Changed = MakeShared<FJsonObject>();
        if (SyncKind == 2)
        {
            // A single range replaces the previous snapshot under incremental synchronization.
            Changed->SetObjectField(TEXT("range"), EntireTextRange(ActiveDocument.Text));
        }
        Changed->SetStringField(TEXT("text"), Text);
        const TSharedRef<FJsonObject> TextDocument = Document();
        TextDocument->SetNumberField(TEXT("version"), ActiveDocument.Version);
        Params = MakeShared<FJsonObject>();
        Params->SetObjectField(TEXT("textDocument"), TextDocument);
        Params->SetArrayField(TEXT("contentChanges"), {MakeShared<FJsonValueObject>(Changed)});
    }
    ActiveDocument.Text = Text;
    ClearResults();
    if (Params && !Notify(TEXT("textDocument/didChange"), Params))
    {
        Fail(TEXT("Could not synchronize the document to clice."));
        return;
    }
    ScheduleAnalysis();
}

void FCliceClient::FImpl::CloseDocument()
{
    CancelDocumentRequests();
    NotifyDocumentClosed(ActiveDocument);
    ActiveDocument = {};
    ClearResults();
}

void FCliceClient::FImpl::CloseDocument(const FString& AbsolutePath)
{
    if (AbsolutePath.IsEmpty())
    {
        return;
    }
    const FString Path = NormalizeDocumentPath(AbsolutePath);
    if (Path.Equals(ActiveDocument.Path, ESearchCase::IgnoreCase))
    {
        CloseDocument();
        return;
    }
    FDocumentSnapshot Snapshot;
    if (RetainedDocuments.RemoveAndCopyValue(Path, Snapshot))
    {
        NotifyDocumentClosed(Snapshot);
    }
}

void FCliceClient::FImpl::NotifyDocumentClosed(const FDocumentSnapshot& Snapshot)
{
    if (!IsReady() || !Snapshot.bAnnounced || !bOpenClose)
    {
        return;
    }
    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetObjectField(TEXT("textDocument"), Snapshot.Identifier());
    if (!Notify(TEXT("textDocument/didClose"), Params))
    {
        Fail(TEXT("Could not close the document in clice."));
    }
}

void FCliceClient::FImpl::DocumentSaved(const FString& AbsolutePath)
{
    if (!IsReady() || !bSendSave)
    {
        return;
    }
    const FString Path = AbsolutePath.IsEmpty() ? ActiveDocument.Path : NormalizeDocumentPath(AbsolutePath);
    const FDocumentSnapshot* Snapshot = Path.Equals(ActiveDocument.Path, ESearchCase::IgnoreCase)
        ? &ActiveDocument : RetainedDocuments.Find(Path);
    if (!Snapshot || !Snapshot->bAnnounced)
    {
        return;
    }
    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetObjectField(TEXT("textDocument"), Snapshot->Identifier());
    if (bSendSaveText)
    {
        Params->SetStringField(TEXT("text"), Snapshot->Text);
    }
    if (!Notify(TEXT("textDocument/didSave"), Params))
    {
        Fail(TEXT("Could not send the save notification to clice."));
    }
}

bool FCliceClient::FImpl::IsCompletionTriggerCharacter(const FString& Character) const
{
    return IsReady() && CompletionTriggerCharacters.ContainsByPredicate([&Character](const FString& Candidate)
    {
        return Candidate.Equals(Character, ESearchCase::CaseSensitive);
    });
}

bool FCliceClient::FImpl::RequestCompletion(int32 Line, int32 Character,
    ECliceCompletionTrigger Trigger, const FString& TriggerCharacter)
{
    if (!IsReady() || !ActiveDocument.bAnnounced || Line < 0 || Character < 0
        || (Trigger == ECliceCompletionTrigger::TriggerCharacter && !IsCompletionTriggerCharacter(TriggerCharacter)))
    {
        return false;
    }
    CancelRequest(CompletionId);
    const TSharedRef<FJsonObject> Context = MakeShared<FJsonObject>();
    Context->SetNumberField(TEXT("triggerKind"), static_cast<uint8>(Trigger));
    if (Trigger == ECliceCompletionTrigger::TriggerCharacter)
    {
        Context->SetStringField(TEXT("triggerCharacter"), TriggerCharacter);
    }
    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetObjectField(TEXT("textDocument"), Document());
    Params->SetObjectField(TEXT("position"), Position(Line, Character));
    Params->SetObjectField(TEXT("context"), Context);
    CompletionId = ++RequestId;
    CompletionLine = Line;
    CompletionColumn = Character;
    if (!Request(TEXT("textDocument/completion"), CompletionId, Params))
    {
        Fail(TEXT("Could not request completion from clice."));
        return false;
    }
    return true;
}

bool FCliceClient::FImpl::RequestSignatureHelp(int32 Line, int32 Character)
{
    if (!IsReady() || !ActiveDocument.bAnnounced || !bSupportsSignatureHelp || Line < 0 || Character < 0)
        return false;
    CancelRequest(SignatureId);
    const auto Params = MakeShared<FJsonObject>();
    Params->SetObjectField(TEXT("textDocument"), Document());
    Params->SetObjectField(TEXT("position"), Position(Line, Character));
    SignatureId = ++RequestId;
    if (Request(TEXT("textDocument/signatureHelp"), SignatureId, Params)) return true;
    SignatureId = 0;
    return false;
}

bool FCliceClient::FImpl::RequestDefinition(int32 Line, int32 Character)
{
    if (!IsReady() || !ActiveDocument.bAnnounced || !bSupportsDefinition || Line < 0 || Character < 0)
    {
        return false;
    }
    CancelRequest(DefinitionId);
    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetObjectField(TEXT("textDocument"), Document());
    Params->SetObjectField(TEXT("position"), Position(Line, Character));
    DefinitionVersion = ActiveDocument.Version;
    DefinitionId = ++RequestId;
    if (!Request(TEXT("textDocument/definition"), DefinitionId, Params))
    {
        Fail(TEXT("Could not request a definition from clice."));
        return false;
    }
    return true;
}

bool FCliceClient::FImpl::RequestDocumentLinks()
{
    if (!SupportsDocumentLinks() || !ActiveDocument.bAnnounced)
    {
        return false;
    }
    CancelRequest(DocumentLinksId);
    const TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
    Params->SetObjectField(TEXT("textDocument"), Document());
    DocumentLinksVersion = ActiveDocument.Version;
    DocumentLinksId = ++RequestId;
    if (!Request(TEXT("textDocument/documentLink"), DocumentLinksId, Params))
    {
        Fail(TEXT("Could not request document links from clice."));
        return false;
    }
    return true;
}

TArray<TSharedPtr<FJsonValue>> FCliceClient::FImpl::Folders() const
{
    const TSharedRef<FJsonObject> Folder = MakeShared<FJsonObject>();
    Folder->SetStringField(TEXT("uri"), ToFileUri(RootPath));
    Folder->SetStringField(TEXT("name"), FPaths::GetCleanFilename(RootPath));
    return {MakeShared<FJsonValueObject>(Folder)};
}

bool FCliceClient::FImpl::Send(const TSharedRef<FJsonObject>& Message)
{
    FString Json;
    const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
        TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json);
    if (!PipeWriter || !FJsonSerializer::Serialize(Message, Writer))
    {
        return false;
    }
    const FTCHARToUTF8 Payload(*Json, Json.Len());
    if (Payload.Length() > MaximumMessageBytes)
    {
        return false;
    }
    const FString Header = FString::Printf(TEXT("Content-Length: %d\r\n\r\n"), Payload.Length());
    const FTCHARToUTF8 HeaderBytes(*Header, Header.Len());
    TArray<uint8> Frame;
    Frame.Reserve(HeaderBytes.Length() + Payload.Length());
    Frame.Append(reinterpret_cast<const uint8*>(HeaderBytes.Get()), HeaderBytes.Length());
    Frame.Append(reinterpret_cast<const uint8*>(Payload.Get()), Payload.Length());
    return PipeWriter->Send(MoveTemp(Frame));
}

bool FCliceClient::FImpl::Notify(const TCHAR* Method, const TSharedPtr<FJsonObject>& Params)
{
    const TSharedRef<FJsonObject> Message = MakeShared<FJsonObject>();
    Message->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
    Message->SetStringField(TEXT("method"), Method);
    if (Params)
    {
        Message->SetObjectField(TEXT("params"), Params);
    }
    return Send(Message);
}

bool FCliceClient::FImpl::Request(const TCHAR* Method, int32 Id, const TSharedPtr<FJsonObject>& Params)
{
    const TSharedRef<FJsonObject> Message = MakeShared<FJsonObject>();
    Message->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
    Message->SetStringField(TEXT("method"), Method);
    Message->SetNumberField(TEXT("id"), Id);
    if (Params)
    {
        Message->SetObjectField(TEXT("params"), Params);
    }
    else
    {
        Message->SetField(TEXT("params"), MakeShared<FJsonValueNull>());
    }
    return Send(Message);
}

bool FCliceClient::FImpl::ReadHeader()
{
    static constexpr uint8 EndOfHeader[] = {'\r', '\n', '\r', '\n'};
    static constexpr int32 DelimiterSize = UE_ARRAY_COUNT(EndOfHeader);
    int32 HeaderLength = INDEX_NONE;
    for (int32 Index = 0; Index <= ReceivedBytes.Num() - DelimiterSize && Index < MaximumHeaderBytes; ++Index)
    {
        if (FMemory::Memcmp(ReceivedBytes.GetData() + Index, EndOfHeader, DelimiterSize) == 0)
        {
            HeaderLength = Index;
            break;
        }
    }
    if (HeaderLength == INDEX_NONE)
    {
        if (ReceivedBytes.Num() >= MaximumHeaderBytes + DelimiterSize)
        {
            Fail(TEXT("Invalid clice response header."));
        }
        return false;
    }

    const FUTF8ToTCHAR Decoded(reinterpret_cast<const UTF8CHAR*>(ReceivedBytes.GetData()), HeaderLength);
    const FString Header(Decoded.Length(), Decoded.Get());
    TArray<FString> Lines;
    Header.ParseIntoArrayLines(Lines);
    for (const FString& Line : Lines)
    {
        FString Name;
        FString Value;
        if (Line.Split(TEXT(":"), &Name, &Value) && Name.TrimStartAndEnd().Equals(TEXT("Content-Length"), ESearchCase::IgnoreCase))
        {
            int32 Length = 0;
            if (ExpectedBodyBytes != INDEX_NONE || !LexTryParseString(Length, *Value.TrimStartAndEnd())
                || Length <= 0 || Length > MaximumMessageBytes)
            {
                Fail(TEXT("Invalid clice response length."));
                return false;
            }
            ExpectedBodyBytes = Length;
        }
    }
    if (ExpectedBodyBytes == INDEX_NONE)
    {
        Fail(TEXT("Missing Content-Length in clice response."));
        return false;
    }
    ReceivedBytes.RemoveAt(0, HeaderLength + DelimiterSize, EAllowShrinking::No);
    return true;
}

void FCliceClient::FImpl::ConsumeMessages()
{
    for (int32 Count = 0; Count < 16 && IsRunning(); ++Count)
    {
        if (ExpectedBodyBytes == INDEX_NONE && !ReadHeader())
        {
            return;
        }
        if (ReceivedBytes.Num() < ExpectedBodyBytes)
        {
            return;
        }
        const FUTF8ToTCHAR Decoded(reinterpret_cast<const UTF8CHAR*>(ReceivedBytes.GetData()), ExpectedBodyBytes);
        const FString Text(Decoded.Length(), Decoded.Get());
        ReceivedBytes.RemoveAt(0, ExpectedBodyBytes, EAllowShrinking::No);
        ExpectedBodyBytes = INDEX_NONE;

        TSharedPtr<FJsonObject> Message;
        if (!FJsonSerializer::Deserialize(TJsonReaderFactory<TCHAR>::Create(Text), Message) || !Message)
        {
            Fail(TEXT("Invalid JSON from clice."));
            return;
        }
        Receive(*Message);
    }
}

void FCliceClient::FImpl::Receive(const FJsonObject& Message)
{
    FString Method;
    if (Message.TryGetStringField(TEXT("method"), Method))
    {
        if (const TSharedPtr<FJsonValue> Id = Message.TryGetField(TEXT("id")))
        {
            const TSharedRef<FJsonObject> Response = MakeShared<FJsonObject>();
            Response->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
            Response->SetField(TEXT("id"), Id);
            if (Method == TEXT("workspace/workspaceFolders"))
            {
                Response->SetArrayField(TEXT("result"), Folders());
            }
            else if (Method == TEXT("window/workDoneProgress/create"))
            {
                Response->SetField(TEXT("result"), MakeShared<FJsonValueNull>());
            }
            else
            {
                const TSharedRef<FJsonObject> Error = MakeShared<FJsonObject>();
                Error->SetNumberField(TEXT("code"), -32601);
                Error->SetStringField(TEXT("message"), TEXT("Method not supported by this client"));
                Response->SetObjectField(TEXT("error"), Error);
            }
            if (!Send(Response))
            {
                Fail(TEXT("Could not send a response to clice."));
            }
        }
        else if (State == EState::Ready && !bPullDiagnostics && Method == TEXT("textDocument/publishDiagnostics"))
        {
            if (const TSharedPtr<FJsonObject> Params = ObjectField(Message, TEXT("params")))
            {
                PushDiagnostics(*Params);
            }
        }
        return;
    }

    int32 Id = 0;
    if (!Message.TryGetNumberField(TEXT("id"), Id) || Id == 0)
    {
        return;
    }
    if (State == EState::Initializing && Id == InitializeId)
    {
        Initialized(Message);
    }
    else if (State == EState::ShuttingDown && Id == ShutdownId)
    {
        State = EState::Exiting;
        Notify(TEXT("exit"));
    }
    else if (State == EState::Ready && Id == CompletionId)
    {
        CompletionId = 0;
        Completions(Message);
    }
    else if (State == EState::Ready && Id == SignatureId)
    {
        SignatureId = 0;
        SignatureHelp(Message);
    }
    else if (State == EState::Ready && Id == DiagnosticsId)
    {
        DiagnosticsId = 0;
        if (const TSharedPtr<FJsonObject> Result = ObjectField(Message, TEXT("result")))
        {
            DeliverDiagnostics(*Result, TEXT("items"));
        }
    }
    else if (State == EState::Ready && Id == SemanticTokensId)
    {
        SemanticTokensId = 0;
        SemanticTokens(Message);
    }
    else if (State == EState::Ready && Id == DefinitionId)
    {
        DefinitionId = 0;
        Definitions(Message);
    }
    else if (State == EState::Ready && Id == DocumentLinksId)
    {
        DocumentLinksId = 0;
        DocumentLinks(Message);
    }
}

void FCliceClient::FImpl::Initialized(const FJsonObject& Response)
{
    const TSharedPtr<FJsonObject> Result = ObjectField(Response, TEXT("result"));
    const TSharedPtr<FJsonObject> Capabilities = Result ? ObjectField(*Result, TEXT("capabilities")) : nullptr;
    if (!Capabilities)
    {
        FString Message = TEXT("clice rejected initialization.");
        if (const TSharedPtr<FJsonObject> Error = ObjectField(Response, TEXT("error")))
        {
            FString Detail;
            if (Error->TryGetStringField(TEXT("message"), Detail))
            {
                Message += TEXT(" ") + Detail;
            }
        }
        Fail(Message);
        return;
    }
    FString Encoding;
    if (Capabilities->TryGetStringField(TEXT("positionEncoding"), Encoding)
        && !Encoding.Equals(TEXT("utf-16"), ESearchCase::IgnoreCase))
    {
        Fail(TEXT("clice selected an unsupported document position encoding."));
        return;
    }

    if (const TSharedPtr<FJsonObject> Sync = ObjectField(*Capabilities, TEXT("textDocumentSync")))
    {
        Sync->TryGetBoolField(TEXT("openClose"), bOpenClose);
        Sync->TryGetNumberField(TEXT("change"), SyncKind);
        Sync->TryGetBoolField(TEXT("save"), bSendSave);
        if (const TSharedPtr<FJsonObject> Save = ObjectField(*Sync, TEXT("save")))
        {
            bSendSave = true;
            Save->TryGetBoolField(TEXT("includeText"), bSendSaveText);
        }
    }
    else if (Capabilities->TryGetNumberField(TEXT("textDocumentSync"), SyncKind))
    {
        bOpenClose = SyncKind != 0;
    }
    bPullDiagnostics = ObjectField(*Capabilities, TEXT("diagnosticProvider")).IsValid();
    bSupportsDefinition = HasProvider(*Capabilities, TEXT("definitionProvider"));
    bSupportsDocumentLinks = HasProvider(*Capabilities, TEXT("documentLinkProvider"));
    bSupportsSignatureHelp = HasProvider(*Capabilities, TEXT("signatureHelpProvider"));
    if (const TSharedPtr<FJsonObject> Completion = ObjectField(*Capabilities, TEXT("completionProvider")))
    {
        const TArray<TSharedPtr<FJsonValue>>* TriggerCharacters = nullptr;
        if (Completion->TryGetArrayField(TEXT("triggerCharacters"), TriggerCharacters))
        {
            for (const TSharedPtr<FJsonValue>& Value : *TriggerCharacters)
            {
                FString Character;
                if (Value && Value->Type == EJson::String && Value->TryGetString(Character) && !Character.IsEmpty())
                {
                    CompletionTriggerCharacters.Add(MoveTemp(Character));
                }
            }
        }
    }
    if (const TSharedPtr<FJsonObject> Provider = ObjectField(*Capabilities, TEXT("semanticTokensProvider")))
    {
        SemanticLegend.ReadProvider(*Provider);
    }

    if (!Notify(TEXT("initialized"), MakeShared<FJsonObject>()))
    {
        Fail(TEXT("Could not acknowledge clice initialization."));
        return;
    }
    State = EState::Ready;
    for (auto& Pair : RetainedDocuments)
    {
        if (!AnnounceDocument(Pair.Value))
        {
            return;
        }
    }
    if (AnnounceDocument(ActiveDocument))
    {
        ScheduleAnalysis();
        UE_LOG(LogCppEditorClice, Verbose, TEXT("clice initialized with %d retained documents and %d active document"),
            RetainedDocuments.Num(), ActiveDocument.Path.IsEmpty() ? 0 : 1);
        Status(TEXT("clice connected."));
    }
}

void FCliceClient::FImpl::PushDiagnostics(const FJsonObject& Params)
{
    FString Uri;
    int32 Version = 0;
    if (ActiveDocument.bAnnounced && Params.TryGetStringField(TEXT("uri"), Uri)
        && FromFileUri(Uri).Equals(ActiveDocument.Path, ESearchCase::IgnoreCase)
        && (!Params.TryGetNumberField(TEXT("version"), Version) || Version == ActiveDocument.Version))
    {
        DeliverDiagnostics(Params, TEXT("diagnostics"));
    }
}

void FCliceClient::FImpl::DeliverDiagnostics(const FJsonObject& Report, const TCHAR* Field)
{
    const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
    if (!Report.TryGetArrayField(Field, Items))
    {
        return;
    }
    TArray<FCliceDiagnostic> Results;
    for (const TSharedPtr<FJsonValue>& Item : *Items)
    {
        const TSharedPtr<FJsonObject>* Entry = nullptr;
        if (!Item || !Item->TryGetObject(Entry) || !*Entry)
        {
            continue;
        }
        const TSharedPtr<FJsonObject> Range = ObjectField(**Entry, TEXT("range"));
        FCliceDiagnostic Diagnostic;
        if (Range && TryReadRange(*Range, Diagnostic) && (*Entry)->TryGetStringField(TEXT("message"), Diagnostic.Message))
        {
            (*Entry)->TryGetNumberField(TEXT("severity"), Diagnostic.Severity);
            Results.Add(MoveTemp(Diagnostic));
        }
    }
    Owner.OnDiagnostics.ExecuteIfBound(Results);
}

void FCliceClient::FImpl::SignatureHelp(const FJsonObject& Response)
{
    FCliceSignatureHelp Help;
    const auto Result = ObjectField(Response, TEXT("result"));
    int32 Active = 0;
    const TArray<TSharedPtr<FJsonValue>>* Signatures = nullptr;
    if (Result && Result->TryGetArrayField(TEXT("signatures"), Signatures) && !Signatures->IsEmpty())
    {
        Result->TryGetNumberField(TEXT("activeSignature"), Active);
        const TSharedPtr<FJsonObject>* Selected = nullptr;
        const auto& Value = (*Signatures)[Signatures->IsValidIndex(Active) ? Active : 0];
        if (Value && Value->TryGetObject(Selected) && *Selected &&
            (*Selected)->TryGetStringField(TEXT("label"), Help.Label))
        {
            int32 Arg = 0;
            if (!(*Selected)->TryGetNumberField(TEXT("activeParameter"), Arg))
                Result->TryGetNumberField(TEXT("activeParameter"), Arg);
            const TArray<TSharedPtr<FJsonValue>>* Params = nullptr;
            const TSharedPtr<FJsonObject>* Param = nullptr;
            const TArray<TSharedPtr<FJsonValue>>* Range = nullptr;
            int32 Begin = 0, End = 0;
            if ((*Selected)->TryGetArrayField(TEXT("parameters"), Params) && Params->IsValidIndex(Arg) &&
                (*Params)[Arg] && (*Params)[Arg]->TryGetObject(Param) && *Param &&
                (*Param)->TryGetArrayField(TEXT("label"), Range) && Range->Num() == 2 &&
                (*Range)[0] && (*Range)[1] && (*Range)[0]->TryGetNumber(Begin) && (*Range)[1]->TryGetNumber(End) &&
                Begin >= 0 && End > Begin && End <= Help.Label.Len())
            {
                Help.Start = Begin;
                Help.End = End;
            }
        }
    }
    Owner.OnSignatureHelp.ExecuteIfBound(Help);
}

void FCliceClient::FImpl::Completions(const FJsonObject& Response)
{
    const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
    TSharedPtr<FJsonObject> Defaults;
    if (const TSharedPtr<FJsonObject> List = ObjectField(Response, TEXT("result")))
    {
        List->TryGetArrayField(TEXT("items"), Items);
        Defaults = ObjectField(*List, TEXT("itemDefaults"));
    }
    else
    {
        Response.TryGetArrayField(TEXT("result"), Items);
    }
    TArray<FCliceCompletion> Results;
    if (Items)
    {
        for (const TSharedPtr<FJsonValue>& Item : *Items)
        {
            const TSharedPtr<FJsonObject>* Entry = nullptr;
            if (Item && Item->TryGetObject(Entry) && *Entry)
            {
                int32 Format = 1;
                if (!(*Entry)->TryGetNumberField(TEXT("insertTextFormat"), Format) && Defaults)
                {
                    Defaults->TryGetNumberField(TEXT("insertTextFormat"), Format);
                }
                // The client advertises plain-text completion, with no snippet expansion.
                if (Format != 2)
                {
                    FCliceCompletion Completion = ReadCompletion(**Entry, Defaults);
                    if (!Completion.Label.IsEmpty())
                    {
                        Results.Add(MoveTemp(Completion));
                    }
                }
            }
        }
    }
    PreferEventEntry(Results, ActiveDocument.Text, CompletionLine, CompletionColumn);
    Owner.OnCompletions.ExecuteIfBound(Results);
}

void FCliceClient::FImpl::Definitions(const FJsonObject& Response)
{
    if (!ActiveDocument.bAnnounced || DefinitionVersion != ActiveDocument.Version)
    {
        return;
    }

    TArray<FCliceLocation> Locations;
    const auto AddLocation = [&Locations](const FJsonObject& Object)
    {
        FCliceLocation Location;
        if (TryReadLocation(Object, Location))
        {
            Locations.Add(MoveTemp(Location));
        }
    };

    if (const TSharedPtr<FJsonObject> Result = ObjectField(Response, TEXT("result")))
    {
        AddLocation(*Result);
    }
    else
    {
        const TArray<TSharedPtr<FJsonValue>>* ResultArray = nullptr;
        if (Response.TryGetArrayField(TEXT("result"), ResultArray))
        {
            for (const TSharedPtr<FJsonValue>& Value : *ResultArray)
            {
                const TSharedPtr<FJsonObject>* Location = nullptr;
                if (Value && Value->TryGetObject(Location) && *Location)
                {
                    AddLocation(**Location);
                }
            }
        }
    }
    Owner.OnDefinitions.ExecuteIfBound(Locations);
}

void FCliceClient::FImpl::DocumentLinks(const FJsonObject& Response)
{
    if (!ActiveDocument.bAnnounced || DocumentLinksVersion != ActiveDocument.Version)
    {
        return;
    }

    TArray<FCliceDocumentLink> Links;
    const TArray<TSharedPtr<FJsonValue>>* Result = nullptr;
    if (Response.TryGetArrayField(TEXT("result"), Result))
    {
        for (const TSharedPtr<FJsonValue>& Value : *Result)
        {
            const TSharedPtr<FJsonObject>* Entry = nullptr;
            FString Target;
            if (!Value || !Value->TryGetObject(Entry) || !*Entry
                || !(*Entry)->TryGetStringField(TEXT("target"), Target))
            {
                continue;
            }
            FCliceDocumentLink Link;
            Link.Target.Path = FromFileUri(Target);
            const TSharedPtr<FJsonObject> Range = ObjectField(**Entry, TEXT("range"));
            if (!Link.Target.Path.IsEmpty() && !FPaths::IsRelative(Link.Target.Path)
                && Range && TryReadRange(*Range, Link.Source))
            {
                (*Entry)->TryGetStringField(TEXT("tooltip"), Link.Tooltip);
                Links.Add(MoveTemp(Link));
            }
        }
    }
    Owner.OnDocumentLinks.ExecuteIfBound(Links);
}

void FCliceClient::FImpl::SemanticTokens(const FJsonObject& Response)
{
    if (!ActiveDocument.bAnnounced || SemanticTokensVersion != ActiveDocument.Version)
    {
        return;
    }

    if (const TSharedPtr<FJsonObject> Result = ObjectField(Response, TEXT("result")))
    {
        TArray<FCliceSemanticToken> Tokens;
        if (SemanticLegend.Decode(*Result, ActiveDocument.Text, Tokens))
        {
            Owner.OnSemanticTokens.ExecuteIfBound(Tokens);
        }
        else
        {
            UE_LOG(LogCppEditorClice, Verbose, TEXT("Ignored malformed semantic tokens for %s"), *ActiveDocument.Path);
        }
    }
}

void FCliceClient::FImpl::ReadErrorPipe()
{
    TArray<uint8> Bytes;
    if (!FPlatformProcess::ReadPipeToArray(StdErr, Bytes))
    {
        return;
    }
    ErrorBytes.Append(Bytes);
    int32 LineStart = 0;
    for (int32 Index = 0; Index < ErrorBytes.Num(); ++Index)
    {
        if (ErrorBytes[Index] == '\n')
        {
            const FUTF8ToTCHAR Line(reinterpret_cast<const UTF8CHAR*>(ErrorBytes.GetData() + LineStart), Index - LineStart);
            LastServerLog = FString(Line.Length(), Line.Get()).TrimStartAndEnd();
            UE_LOG(LogCppEditorClice, Verbose, TEXT("%s"), *LastServerLog);
            LineStart = Index + 1;
        }
    }
    ErrorBytes.RemoveAt(0, LineStart, EAllowShrinking::No);
    if (ErrorBytes.Num() > MaximumHeaderBytes)
    {
        ErrorBytes.Reset();
    }
}

FCliceClient::FCliceClient() : Impl(MakeUnique<FImpl>(*this)) {}
FCliceClient::~FCliceClient() = default;

bool FCliceClient::Start(const FString& Executable, const FString& WorkspaceRoot) { return Impl->Start(Executable, WorkspaceRoot); }
void FCliceClient::Stop() { Impl->Stop(); }
void FCliceClient::Tick() { Impl->Tick(); }
bool FCliceClient::IsRunning() const { return Impl->IsRunning(); }
bool FCliceClient::IsReady() const { return Impl->IsReady(); }
void FCliceClient::OpenDocument(const FString& AbsolutePath, const FString& Text, bool bKeepPreviousOpen)
{
    Impl->OpenDocument(AbsolutePath, Text, bKeepPreviousOpen);
}
void FCliceClient::ChangeDocument(const FString& Text) { Impl->ChangeDocument(Text); }
void FCliceClient::CloseDocument() { Impl->CloseDocument(); }
void FCliceClient::CloseDocument(const FString& AbsolutePath) { Impl->CloseDocument(AbsolutePath); }
void FCliceClient::DocumentSaved() { Impl->DocumentSaved({}); }
void FCliceClient::DocumentSaved(const FString& AbsolutePath) { Impl->DocumentSaved(AbsolutePath); }
bool FCliceClient::IsCompletionTriggerCharacter(const FString& Character) const
{
    return Impl->IsCompletionTriggerCharacter(Character);
}
bool FCliceClient::RequestCompletion(int32 Line, int32 Utf16Character,
    ECliceCompletionTrigger Trigger, const FString& TriggerCharacter)
{
    return Impl->RequestCompletion(Line, Utf16Character, Trigger, TriggerCharacter);
}
bool FCliceClient::RequestDefinition(int32 Line, int32 Utf16Character)
{
    return Impl->RequestDefinition(Line, Utf16Character);
}
bool FCliceClient::SupportsDocumentLinks() const { return Impl->SupportsDocumentLinks(); }
bool FCliceClient::RequestSignatureHelp(int32 Line, int32 Utf16Character)
{
    return Impl->RequestSignatureHelp(Line, Utf16Character);
}
bool FCliceClient::RequestDocumentLinks() { return Impl->RequestDocumentLinks(); }

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppEventCompletionTest, "UECppEditor.Core.EventCompletion",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppEventCompletionTest::RunTest(const FString&)
{
    const auto Method = [](FString Name)
    {
        FCliceCompletion Item;
        Item.Label = Name;
        Item.InsertText = Name + TEXT("()");
        Item.Kind = 2;
        return Item;
    };
    const auto Entry = Method(TEXT("GetAmmo"));
    const auto Body = Method(TEXT("GetAmmo_Implementation"));
    const auto Other = Method(TEXT("GetAmount"));
    auto Check = [&](const FString& Line, const FCliceCompletion& First, const FCliceCompletion& Second,
        const FCliceCompletion& Expected)
    {
        TArray<FCliceCompletion> Items{First, Other, Second};
        PreferEventEntry(Items, FString(TEXT("// before\r\n")) + Line + TEXT(";"), 1, Line.Len());
        TestTrue(*Line, Items.Num() == 3 && Items[0].InsertText == Expected.InsertText &&
            Items[1].Label == Other.Label && Items[2].Label == (Expected.Label == First.Label ? Second.Label : First.Label));
    };
    Check(TEXT("return Weapon->GetAm"), Body, Entry, Entry);
    Check(TEXT("Weapon. GetAmmo"), Body, Entry, Entry);
    Check(TEXT("this->"), Body, Entry, Entry);
    Check(TEXT("Weapon->GetAmmo_I"), Body, Entry, Body);
    Check(TEXT("Super::GetAm"), Body, Entry, Body);
    Check(TEXT("virtual int GetAm"), Body, Entry, Body);
    Check(TEXT("Weapon->GetAm"), Body, Method(TEXT("GetArmor")), Body);
    Check(TEXT("Weapon->GetAm"), Entry, Body, Entry);
    return !HasAnyErrors();
}
#endif
