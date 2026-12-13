#pragma once

#include "CoreMinimal.h"
#include "Types/SlateEnums.h"
#include "Widgets/SCompoundWidget.h"

class ITableRow;
class SBox;
class SEditableTextBox;
class SMultiLineEditableText;
class STableViewBase;
struct FCliceCompletion;
struct FCppEditorHost;
struct FCliceDiagnostic;
struct FCliceDocumentLink;
struct FCliceLocation;
struct FCliceSemanticToken;
enum class ECliceCompletionTrigger : uint8;
struct FTextLocation;
template <typename ItemType> class SListView;

/** A single-document C++ editor view for an Editor tab or a standalone Slate application. */
class CPPEDITORSLATE_API SCppEditor : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SCppEditor) {}
        SLATE_ARGUMENT(FString, WorkspaceRoot)
        SLATE_ARGUMENT(FString, CliceExecutable)
        SLATE_ARGUMENT(FString, InitialFile)
        SLATE_ARGUMENT(TSharedPtr<FCppEditorHost>, Host)
    SLATE_END_ARGS()

    SCppEditor();
    ~SCppEditor() override;

    void Construct(const FArguments& InArgs);

    bool OpenFile(const FString& Path);
    bool SaveDocument();
    bool HasUnsavedChanges() const;
    bool ConfirmClose();
    /** The host switches tabs and supplies the exact in-memory version, including new files. */
    void ShowHostBuffer(const FString& AbsolutePath, const FString& Draft, const FString& Saved);
    void NotifyHostSaved(const FString& AbsolutePath);
    /** Drop a discarded draft from both the active and retained language-server documents. */
    void ForgetHostBuffer(const FString& AbsolutePath);
    TSharedPtr<SMultiLineEditableText> GetTextWidget() const { return CodeText; }
    bool IsLanguageServerReady() const;
    FText GetServerStatus() const;
#if WITH_DEV_AUTOMATION_TESTS
    // Unattended hosts do not paint the tab or drive Slate's active timers.
    void TickLanguageServerForAutomation() { TickLanguageServer(0.0, 0.0f); }
#endif
    /** Same action as F12 for a host toolbar or command. Uses the current draft. */
    void GoToDefinition();
    FReply OnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override;

private:
#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
    friend class FCppEditorDraftRefreshScenario;
#endif
    struct FState;
    TUniquePtr<FState> State;

    TSharedPtr<SEditableTextBox> FileInput;
    TSharedPtr<SEditableTextBox> WorkspaceInput;
    TSharedPtr<SEditableTextBox> ExecutableInput;
    TSharedPtr<SBox> CodeArea;
    TSharedPtr<SWidget> CodeOverlay;
    TSharedPtr<SMultiLineEditableText> CodeText;
    TSharedPtr<SListView<TSharedPtr<FCliceDiagnostic>>> DiagnosticList;
    TSharedPtr<SListView<TSharedPtr<FCliceCompletion>>> CompletionList;

    TSharedRef<SWidget> BuildToolbar(const FArguments& InArgs);
    TSharedRef<SWidget> BuildCodeArea();
    TSharedRef<SWidget> BuildDiagnostics();
    TSharedRef<SWidget> BuildCompletions();
    FString GetWorkspacePath() const;
    void ShowDocument(bool bKeepPreviousOpen = false);
    bool NavigateTo(const FString& Path, int32 Line, int32 Column, bool bRecordHistory = true);
    void NavigateHistory(bool bForward);
    void FocusCode();
    void ShowFilePicker();
    void RequestDefinition(const FTextLocation& Location);
    FReply OnCodeControlClick(const FGeometry& Geometry, const FPointerEvent& Event);
    void OnDefinitions(const TArray<FCliceLocation>& Definitions);
    void OnDocumentLinks(const TArray<FCliceDocumentLink>& Links);
    void FlushChanges();
    void RequestCompletion(ECliceCompletionTrigger Trigger, const FString& TriggerCharacter);
    void ClearCompletions();
    void ClearDiagnostics();
    void OnCharacterTyped(TCHAR Character);
    void OnCodeChanged(const FText& Text);
    void OnCursorMoved(const FTextLocation& Location);
    void OnFileCommitted(const FText& Text, ETextCommit::Type CommitType);
    void OnServerStatus(const FString& Status);
    void OnDiagnostics(const TArray<FCliceDiagnostic>& Diagnostics);
    void OnCompletions(const TArray<FCliceCompletion>& Completions);
    void OnSemanticTokens(const TArray<FCliceSemanticToken>& Tokens);
    EActiveTimerReturnType TickLanguageServer(double CurrentTime, float DeltaTime);
    FReply OnCodeKeyDown(const FGeometry& Geometry, const FKeyEvent& Event);
    FReply OnOpenClicked();
    FReply OnSaveClicked();
    FReply OnReloadClicked();
    FReply OnConnectClicked();
    FReply OnDisconnectClicked();
    FReply ToggleProblems();
    FReply JumpToDiagnostic(TSharedPtr<FCliceDiagnostic> Diagnostic);
    FReply ApplyCompletion(TSharedPtr<FCliceCompletion> Completion);
    FText GetDocumentStatus() const;
    FText GetProblemsText() const;
    bool HasDocument() const;
    bool IsCurrentDocumentDirty() const;
    bool CanRequestCompletion() const;
    FMargin GetCompletionPlacement() const;
    EVisibility GetDiagnosticVisibility() const;
    EVisibility GetCompletionVisibility() const;
    TSharedRef<ITableRow> GenerateDiagnosticRow(TSharedPtr<FCliceDiagnostic> Item, const TSharedRef<STableViewBase>& Owner);
    TSharedRef<ITableRow> GenerateCompletionRow(TSharedPtr<FCliceCompletion> Item, const TSharedRef<STableViewBase>& Owner);
};
