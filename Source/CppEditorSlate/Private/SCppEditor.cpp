#include "SCppEditor.h"

#include "CliceClient.h"
#include "CppEditorDocument.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Text/TextLayout.h"
#include "HAL/PlatformTime.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "InputCoreTypes.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Styling/CoreStyle.h"
#include "Templates/UnrealTemplate.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "CppEditorSlate"

namespace
{
constexpr double ChangeDelaySeconds = 0.15;
constexpr float PollPeriodSeconds = 0.05f;

FString ReadPath(const FString& Value)
{
    FString Path = Value.TrimStartAndEnd();
    if (Path.Len() >= 2 && Path[0] == TEXT('"') && Path[Path.Len() - 1] == TEXT('"'))
    {
        Path = Path.Mid(1, Path.Len() - 2);
    }
    return Path;
}

bool FindLineLength(const FString& Text, int32 Line, int32& Length)
{
    int32 CurrentLine = 0;
    int32 Start = 0;
    for (int32 Index = 0; Index < Text.Len() && CurrentLine < Line; ++Index)
    {
        if (Text[Index] == TEXT('\n'))
        {
            ++CurrentLine;
            Start = Index + 1;
        }
    }
    if (CurrentLine != Line)
    {
        return false;
    }

    int32 End = Start;
    while (End < Text.Len() && Text[End] != TEXT('\n'))
    {
        ++End;
    }
    Length = End - Start;
    return true;
}

bool IsValidPosition(const FString& Text, int32 Line, int32 Column)
{
    int32 Length = 0;
    return Column >= 0 && FindLineLength(Text, Line, Length) && Column <= Length;
}

FText SeverityText(int32 Severity)
{
    switch (Severity)
    {
    case 1: return LOCTEXT("Error", "Error");
    case 2: return LOCTEXT("Warning", "Warning");
    case 3: return LOCTEXT("Information", "Info");
    case 4: return LOCTEXT("Hint", "Hint");
    default: return LOCTEXT("Diagnostic", "Diagnostic");
    }
}
}

struct SCppEditor::FState
{
    FCppEditorDocument Document;
    FCliceClient Client;
    TArray<TSharedPtr<FCliceDiagnostic>> Diagnostics;
    TArray<TSharedPtr<FCliceCompletion>> Completions;
    TOptional<FTextLocation> CompletionLocation;
    TOptional<double> PendingChangeTime;
    TSharedPtr<FActiveTimerHandle> ServerTimer;
    FText DocumentMessage;
    FText ServerMessage = LOCTEXT("ServerDisconnected", "clice disconnected");
    bool bUpdatingText = false;
};

SCppEditor::SCppEditor() : State(MakeUnique<FState>()) {}

SCppEditor::~SCppEditor()
{
    State->Client.OnStatus.Unbind();
    State->Client.OnDiagnostics.Unbind();
    State->Client.OnCompletions.Unbind();
    State->Client.Stop();
}

void SCppEditor::Construct(const FArguments& InArgs)
{
    State->Client.OnStatus.BindSP(this, &SCppEditor::OnServerStatus);
    State->Client.OnDiagnostics.BindSP(this, &SCppEditor::OnDiagnostics);
    State->Client.OnCompletions.BindSP(this, &SCppEditor::OnCompletions);

    ChildSlot
    [
        SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight()
        [
            BuildToolbar(InArgs)
        ]
        + SVerticalBox::Slot().FillHeight(1.f).Padding(6.f, 0.f)
        [
            SAssignNew(CodeArea, SBox)
            [
                BuildCodeArea()
            ]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(6.f, 2.f)
        [
            BuildCompletions()
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(6.f, 2.f)
        [
            BuildDiagnostics()
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(6.f, 3.f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1.f)
            [
                SNew(STextBlock).Text(this, &SCppEditor::GetDocumentStatus)
            ]
            + SHorizontalBox::Slot().AutoWidth().Padding(8.f, 0.f, 0.f, 0.f)
            [
                SNew(STextBlock).Text(this, &SCppEditor::GetServerStatus)
            ]
        ]
    ];

    if (!InArgs._InitialFile.IsEmpty())
    {
        OpenFile(InArgs._InitialFile);
    }
    if (!InArgs._CliceExecutable.IsEmpty())
    {
        OnConnectClicked();
    }
}

TSharedRef<SWidget> SCppEditor::BuildToolbar(const FArguments& InArgs)
{
    const FString Workspace = InArgs._WorkspaceRoot.IsEmpty()
        ? FPaths::ConvertRelativePathToFull(FPaths::ProjectDir())
        : InArgs._WorkspaceRoot;

    return SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(6.f, 6.f, 6.f, 3.f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1.f)
            [
                SAssignNew(FileInput, SEditableTextBox)
                .Text(FText::AsCultureInvariant(InArgs._InitialFile))
                .HintText(LOCTEXT("FileHint", "Source file path"))
                .ToolTipText(LOCTEXT("FileTip", "A full path or a path relative to the workspace"))
                .OnTextCommitted(this, &SCppEditor::OnFileCommitted)
            ]
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
            [
                SNew(SButton).Text(LOCTEXT("Open", "Open")).OnClicked(this, &SCppEditor::OnOpenClicked)
            ]
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
            [
                SNew(SButton).Text(LOCTEXT("Save", "Save"))
                .IsFocusable(false)
                .IsEnabled(this, &SCppEditor::HasUnsavedChanges)
                .ToolTipText(LOCTEXT("SaveTip", "Save the current file (Ctrl+S)"))
                .OnClicked(this, &SCppEditor::OnSaveClicked)
            ]
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
            [
                SNew(SButton).Text(LOCTEXT("Reload", "Reload"))
                .IsEnabled(this, &SCppEditor::HasDocument)
                .ToolTipText(LOCTEXT("ReloadTip", "Reload the current file from disk"))
                .OnClicked(this, &SCppEditor::OnReloadClicked)
            ]
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
            [
                SNew(SButton).Text(LOCTEXT("Complete", "Complete"))
                .IsFocusable(false)
                .IsEnabled(this, &SCppEditor::CanRequestCompletion)
                .ToolTipText(LOCTEXT("CompleteTip", "Request C++ completions (Ctrl+Space)"))
                .OnClicked(this, &SCppEditor::OnCompletionClicked)
            ]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(6.f, 0.f, 6.f, 5.f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1.f)
            [
                SAssignNew(WorkspaceInput, SEditableTextBox)
                .Text(FText::AsCultureInvariant(Workspace))
                .HintText(LOCTEXT("WorkspaceHint", "Workspace directory"))
                .ToolTipText(LOCTEXT("WorkspaceTip", "Directory containing compile_commands.json or clice.toml"))
            ]
            + SHorizontalBox::Slot().FillWidth(1.f).Padding(4.f, 0.f, 0.f, 0.f)
            [
                SAssignNew(ExecutableInput, SEditableTextBox)
                .Text(FText::AsCultureInvariant(InArgs._CliceExecutable))
                .HintText(LOCTEXT("ExecutableHint", "clice executable path"))
                .ToolTipText(LOCTEXT("ExecutableTip", "Executable supplied by the clice release"))
            ]
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
            [
                SNew(SButton).Text(LOCTEXT("Connect", "Connect"))
                .OnClicked(this, &SCppEditor::OnConnectClicked)
            ]
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
            [
                SNew(SButton).Text(LOCTEXT("Disconnect", "Disconnect"))
                .OnClicked(this, &SCppEditor::OnDisconnectClicked)
            ]
        ];
}

TSharedRef<SWidget> SCppEditor::BuildCodeArea()
{
    const TSharedRef<SScrollBar> HorizontalBar = SNew(SScrollBar).Orientation(Orient_Horizontal);
    const TSharedRef<SScrollBar> VerticalBar = SNew(SScrollBar).Orientation(Orient_Vertical);

    return SNew(SBorder)
        .Padding(3.f)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot().FillHeight(1.f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.f)
                [
                    SAssignNew(CodeText, SMultiLineEditableText)
                    .TextStyle(&FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("MonospacedText"))
                    .HintText(LOCTEXT("SourceHint", "Open a source file to edit"))
                    .IsReadOnly_Lambda([this] { return !HasDocument(); })
                    .HScrollBar(HorizontalBar)
                    .VScrollBar(VerticalBar)
                    .Margin(FMargin(4.f))
                    .ClearKeyboardFocusOnCommit(false)
                    .OnTextChanged(this, &SCppEditor::OnCodeChanged)
                    .OnCursorMoved(this, &SCppEditor::OnCursorMoved)
                    .OnKeyDownHandler(this, &SCppEditor::OnCodeKeyDown)
                ]
                + SHorizontalBox::Slot().AutoWidth()
                [
                    VerticalBar
                ]
            ]
            + SVerticalBox::Slot().AutoHeight()
            [
                HorizontalBar
            ]
        ];
}

TSharedRef<SWidget> SCppEditor::BuildDiagnostics()
{
    return SNew(SBox).MaxDesiredHeight(135.f).Visibility(this, &SCppEditor::GetDiagnosticVisibility)
        [
            SAssignNew(DiagnosticList, SListView<TSharedPtr<FCliceDiagnostic>>)
            .ListItemsSource(&State->Diagnostics)
            .SelectionMode(ESelectionMode::None)
            .OnGenerateRow(this, &SCppEditor::GenerateDiagnosticRow)
        ];
}

TSharedRef<SWidget> SCppEditor::BuildCompletions()
{
    return SNew(SBox).MaxDesiredHeight(135.f).Visibility(this, &SCppEditor::GetCompletionVisibility)
        [
            SAssignNew(CompletionList, SListView<TSharedPtr<FCliceCompletion>>)
            .ListItemsSource(&State->Completions)
            .SelectionMode(ESelectionMode::None)
            .OnGenerateRow(this, &SCppEditor::GenerateCompletionRow)
        ];
}

bool SCppEditor::OpenFile(const FString& Path)
{
    const FString CleanPath = ReadPath(Path);
    if (CleanPath.IsEmpty())
    {
        State->DocumentMessage = LOCTEXT("NoPath", "Enter a source file path.");
        return false;
    }

    if (HasUnsavedChanges())
    {
        State->DocumentMessage = LOCTEXT("OpenDirty", "Save or reload the edited file before opening another file.");
        return false;
    }

    FString Error;
    const FString AbsolutePath = FPaths::ConvertRelativePathToFull(GetWorkspacePath(), CleanPath);
    if (!State->Document.Load(AbsolutePath, Error))
    {
        State->DocumentMessage = FText::AsCultureInvariant(Error);
        return false;
    }
    ShowDocument();
    return true;
}

bool SCppEditor::SaveDocument()
{
    FString Error;
    if (!State->Document.Save(Error))
    {
        State->DocumentMessage = FText::AsCultureInvariant(Error);
        return false;
    }

    FlushChanges();
    State->Client.DocumentSaved();
    State->DocumentMessage = LOCTEXT("Saved", "Saved");
    return true;
}

bool SCppEditor::HasUnsavedChanges() const
{
    return State->Document.IsDirty();
}

bool SCppEditor::ConfirmClose()
{
    if (!HasUnsavedChanges())
    {
        return true;
    }

    const EAppReturnType::Type Choice = FMessageDialog::Open(
        EAppMsgType::YesNoCancel, EAppReturnType::Cancel,
        LOCTEXT("SaveBeforeClose", "Save the current file before closing?"));
    return Choice == EAppReturnType::No || (Choice == EAppReturnType::Yes && SaveDocument());
}

bool SCppEditor::HasDocument() const
{
    return !State->Document.GetPath().IsEmpty();
}

FString SCppEditor::GetWorkspacePath() const
{
    const FString Workspace = ReadPath(WorkspaceInput->GetText().ToString());
    return FPaths::ConvertRelativePathToFull(Workspace.IsEmpty() ? FPaths::ProjectDir() : Workspace);
}

void SCppEditor::ShowDocument()
{
    ClearCompletions();
    ClearDiagnostics();
    State->PendingChangeTime.Reset();
    State->DocumentMessage = FText::GetEmpty();
    FileInput->SetText(FText::AsCultureInvariant(State->Document.GetPath()));
    {
        TGuardValue<bool> Guard(State->bUpdatingText, true);
        const bool bHadCodeFocus = CodeText->HasKeyboardFocus();
        // A new text widget keeps undo entries from one source file out of the next file.
        CodeArea->SetContent(BuildCodeArea());
        CodeText->SetText(FText::AsCultureInvariant(State->Document.GetText()));
        CodeText->GoTo(FTextLocation());
        if (bHadCodeFocus && FSlateApplication::IsInitialized())
        {
            FSlateApplication::Get().SetKeyboardFocus(CodeText);
        }
    }
    State->Client.OpenDocument(State->Document.GetPath(), State->Document.GetText());
}

void SCppEditor::OnCodeChanged(const FText& Text)
{
    if (State->bUpdatingText || !HasDocument())
    {
        return;
    }

    State->Document.SetText(Text.ToString());
    State->DocumentMessage = FText::GetEmpty();
    ClearCompletions();
    ClearDiagnostics();
    State->PendingChangeTime = FPlatformTime::Seconds() + ChangeDelaySeconds;
}

void SCppEditor::OnCursorMoved(const FTextLocation& Location)
{
    if (State->CompletionLocation.IsSet() && !(State->CompletionLocation.GetValue() == Location))
    {
        ClearCompletions();
    }
}

void SCppEditor::FlushChanges()
{
    if (State->PendingChangeTime.IsSet())
    {
        State->PendingChangeTime.Reset();
        State->Client.ChangeDocument(State->Document.GetText());
    }
}

EActiveTimerReturnType SCppEditor::TickLanguageServer(double, float)
{
    if (State->PendingChangeTime.IsSet() && FPlatformTime::Seconds() >= State->PendingChangeTime.GetValue())
    {
        FlushChanges();
    }
    State->Client.Tick();
    if (State->Client.IsRunning())
    {
        return EActiveTimerReturnType::Continue;
    }

    ClearCompletions();
    ClearDiagnostics();
    State->ServerTimer.Reset();
    return EActiveTimerReturnType::Stop;
}

FReply SCppEditor::OnConnectClicked()
{
    const FString Executable = ReadPath(ExecutableInput->GetText().ToString());
    if (Executable.IsEmpty())
    {
        State->ServerMessage = LOCTEXT("MissingConnectionPaths", "Enter the workspace and clice executable paths.");
        return FReply::Handled();
    }

    const FString Workspace = GetWorkspacePath();
    ClearCompletions();
    ClearDiagnostics();
    FlushChanges();
    if (State->Client.Start(FPaths::ConvertRelativePathToFull(Workspace, Executable), Workspace)
        && !State->ServerTimer.IsValid())
    {
        State->ServerTimer = RegisterActiveTimer(PollPeriodSeconds,
            FWidgetActiveTimerDelegate::CreateSP(this, &SCppEditor::TickLanguageServer));
    }
    return FReply::Handled();
}

FReply SCppEditor::OnDisconnectClicked()
{
    ClearCompletions();
    ClearDiagnostics();
    FlushChanges();
    State->Client.Stop();
    State->ServerMessage = LOCTEXT("ServerDisconnected", "clice disconnected");
    return FReply::Handled();
}

FReply SCppEditor::OnOpenClicked()
{
    OpenFile(FileInput->GetText().ToString());
    return FReply::Handled();
}

FReply SCppEditor::OnSaveClicked()
{
    SaveDocument();
    return FReply::Handled();
}

FReply SCppEditor::OnReloadClicked()
{
    if (HasUnsavedChanges()
        && FMessageDialog::Open(EAppMsgType::YesNo, EAppReturnType::No,
            LOCTEXT("ReloadDirty", "Discard unsaved edits and reload this file from disk?")) != EAppReturnType::Yes)
    {
        return FReply::Handled();
    }

    FCppEditorDocument Reloaded;
    FString Error;
    if (Reloaded.Load(State->Document.GetPath(), Error))
    {
        State->Document = MoveTemp(Reloaded);
        ShowDocument();
    }
    else
    {
        State->DocumentMessage = FText::AsCultureInvariant(Error);
    }
    return FReply::Handled();
}

FReply SCppEditor::OnCompletionClicked()
{
    RequestCompletion();
    return FReply::Handled();
}

FReply SCppEditor::OnCodeKeyDown(const FGeometry&, const FKeyEvent& Event)
{
    if (Event.IsControlDown() && Event.GetKey() == EKeys::S)
    {
        return OnSaveClicked();
    }
    if (Event.IsControlDown() && Event.GetKey() == EKeys::SpaceBar)
    {
        return OnCompletionClicked();
    }
    if (Event.GetKey() == EKeys::Escape && State->CompletionLocation.IsSet())
    {
        ClearCompletions();
        return FReply::Handled();
    }
    return FReply::Unhandled();
}

void SCppEditor::OnFileCommitted(const FText& Text, ETextCommit::Type CommitType)
{
    if (CommitType == ETextCommit::OnEnter)
    {
        OpenFile(Text.ToString());
    }
}

void SCppEditor::OnServerStatus(const FString& Status)
{
    State->ServerMessage = FText::AsCultureInvariant(Status);
}

void SCppEditor::OnDiagnostics(const TArray<FCliceDiagnostic>& Diagnostics)
{
    if (State->PendingChangeTime.IsSet())
    {
        return;
    }
    State->Diagnostics.Reset(Diagnostics.Num());
    for (const FCliceDiagnostic& Diagnostic : Diagnostics)
    {
        State->Diagnostics.Add(MakeShared<FCliceDiagnostic>(Diagnostic));
    }
    DiagnosticList->RequestListRefresh();
}

void SCppEditor::ClearDiagnostics()
{
    if (!State->Diagnostics.IsEmpty())
    {
        State->Diagnostics.Reset();
        DiagnosticList->RequestListRefresh();
    }
}

bool SCppEditor::CanRequestCompletion() const
{
    return HasDocument() && State->Client.IsReady();
}

void SCppEditor::RequestCompletion()
{
    if (!CanRequestCompletion())
    {
        return;
    }
    ClearCompletions();
    FlushChanges();
    const FTextLocation Location = CodeText->GetCursorLocation();
    if (State->Client.RequestCompletion(Location.GetLineIndex(), Location.GetOffset()))
    {
        State->CompletionLocation = Location;
        State->DocumentMessage = LOCTEXT("CompletionPending", "Requesting completions");
    }
}

void SCppEditor::OnCompletions(const TArray<FCliceCompletion>& Completions)
{
    if (!State->CompletionLocation.IsSet())
    {
        return;
    }

    State->Completions.Reset(Completions.Num());
    for (const FCliceCompletion& Completion : Completions)
    {
        State->Completions.Add(MakeShared<FCliceCompletion>(Completion));
    }
    CompletionList->RequestListRefresh();
    State->DocumentMessage = Completions.IsEmpty()
        ? LOCTEXT("CompletionEmpty", "No completions at the cursor")
        : LOCTEXT("CompletionReady", "Click a completion to insert it");
}

void SCppEditor::ClearCompletions()
{
    if (State->CompletionLocation.IsSet())
    {
        State->DocumentMessage = FText::GetEmpty();
    }
    State->CompletionLocation.Reset();
    if (!State->Completions.IsEmpty())
    {
        State->Completions.Reset();
        CompletionList->RequestListRefresh();
    }
}

FReply SCppEditor::ApplyCompletion(TSharedPtr<FCliceCompletion> Completion)
{
    if (!Completion.IsValid() || !State->CompletionLocation.IsSet())
    {
        return FReply::Handled();
    }

    FTextLocation Start = State->CompletionLocation.GetValue();
    FTextLocation End = Start;
    if (Completion->Replacement.IsSet())
    {
        const FCliceRange& Range = Completion->Replacement.GetValue();
        Start = FTextLocation(Range.Line, Range.Character);
        End = FTextLocation(Range.EndLine, Range.EndCharacter);
        const FString& Text = State->Document.GetText();
        if (Range.EndLine < Range.Line || (Range.EndLine == Range.Line && Range.EndCharacter < Range.Character)
            || !IsValidPosition(Text, Range.Line, Range.Character)
            || !IsValidPosition(Text, Range.EndLine, Range.EndCharacter))
        {
            ClearCompletions();
            State->DocumentMessage = LOCTEXT("InvalidCompletion", "The completion does not match the current text.");
            return FReply::Handled();
        }
    }
    else
    {
        FString LineText;
        CodeText->GetCurrentTextLine(LineText);
        int32 Offset = FMath::Min(Start.GetOffset(), LineText.Len());
        while (Offset > 0 && (FChar::IsAlnum(LineText[Offset - 1]) || LineText[Offset - 1] == TEXT('_')))
        {
            --Offset;
        }
        Start = FTextLocation(Start.GetLineIndex(), Offset);
    }

    ClearCompletions();
    if (Start == End)
    {
        CodeText->GoTo(Start);
    }
    else
    {
        CodeText->SelectText(Start, End);
    }
    CodeText->InsertTextAtCursor(Completion->InsertText);
    return FReply::Handled().SetUserFocus(CodeText.ToSharedRef());
}

FReply SCppEditor::JumpToDiagnostic(TSharedPtr<FCliceDiagnostic> Diagnostic)
{
    int32 Length = 0;
    if (Diagnostic.IsValid() && FindLineLength(State->Document.GetText(), Diagnostic->Line, Length))
    {
        const FTextLocation Location(Diagnostic->Line, FMath::Clamp(Diagnostic->Character, 0, Length));
        CodeText->GoTo(Location);
        CodeText->ScrollTo(Location);
        return FReply::Handled().SetUserFocus(CodeText.ToSharedRef());
    }
    return FReply::Handled();
}

EVisibility SCppEditor::GetDiagnosticVisibility() const
{
    return State->Diagnostics.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SCppEditor::GetCompletionVisibility() const
{
    return State->Completions.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

FText SCppEditor::GetDocumentStatus() const
{
    if (!HasDocument())
    {
        return State->DocumentMessage;
    }

    const FTextLocation Location = CodeText->GetCursorLocation();
    const FString FileName = FPaths::GetCleanFilename(State->Document.GetPath());
    return FText::Format(LOCTEXT("FileStatus", "{0}{1}  ·  Ln {2}, Col {3}  {4}"),
        FText::AsCultureInvariant(FileName),
        HasUnsavedChanges() ? LOCTEXT("DirtyMarker", "*") : FText::GetEmpty(),
        FText::AsNumber(Location.GetLineIndex() + 1),
        FText::AsNumber(Location.GetOffset() + 1),
        State->DocumentMessage);
}

FText SCppEditor::GetServerStatus() const
{
    return State->ServerMessage;
}

TSharedRef<ITableRow> SCppEditor::GenerateDiagnosticRow(TSharedPtr<FCliceDiagnostic> Item, const TSharedRef<STableViewBase>& Owner)
{
    const FText Label = FText::Format(LOCTEXT("DiagnosticLabel", "{0}  {1}:{2}  {3}"),
        SeverityText(Item->Severity), FText::AsNumber(Item->Line + 1), FText::AsNumber(Item->Character + 1),
        FText::AsCultureInvariant(Item->Message));
    return SNew(STableRow<TSharedPtr<FCliceDiagnostic>>, Owner)
        [
            SNew(SButton).Text(Label).ToolTipText(Label).HAlign(HAlign_Left).IsFocusable(false)
            .OnClicked(this, &SCppEditor::JumpToDiagnostic, Item)
        ];
}

TSharedRef<ITableRow> SCppEditor::GenerateCompletionRow(TSharedPtr<FCliceCompletion> Item, const TSharedRef<STableViewBase>& Owner)
{
    return SNew(STableRow<TSharedPtr<FCliceCompletion>>, Owner)
        [
            SNew(SButton).Text(FText::AsCultureInvariant(Item->Label))
            .ToolTipText(FText::AsCultureInvariant(Item->Detail))
            .HAlign(HAlign_Left).IsFocusable(false)
            .OnClicked(this, &SCppEditor::ApplyCompletion, Item)
        ];
}

#undef LOCTEXT_NAMESPACE
