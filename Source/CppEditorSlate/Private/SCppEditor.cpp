#include "SCppEditor.h"

#include "Brushes/SlateColorBrush.h"
#include "CliceClient.h"
#include "CppEditorDocument.h"
#include "CppSyntaxMarshaller.h"
#include "SCppEditorFilePicker.h"
#include "SCppEditorViewport.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Text/SlateTextLayout.h"
#include "Framework/Text/TextHitPoint.h"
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
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "CppEditorSlate"

namespace
{
constexpr double ChangeDelaySeconds = 0.15;
constexpr double CompletionDelaySeconds = 0.15;
constexpr float PollPeriodSeconds = 0.05f;
constexpr int32 NavigationLimit = 128;
constexpr float CompletionRowHeight = 25.f;
constexpr float CompletionMaxHeight = 200.f;
constexpr float CompletionMaxWidth = 480.f;

DECLARE_DELEGATE_OneParam(FOnCodeTyped, TCHAR);
DECLARE_DELEGATE_RetVal_TwoParams(FReply, FOnCodeControlClick, const FGeometry&, const FPointerEvent&);

class SCppCodeText final : public SMultiLineEditableText
{
public:
    FOnCodeTyped OnTyped;
    FOnCodeControlClick OnControlClick;

    FReply OnKeyChar(const FGeometry& Geometry, const FCharacterEvent& Event) override
    {
        const FReply Reply = SMultiLineEditableText::OnKeyChar(Geometry, Event);
        const TCHAR Character = Event.GetCharacter();
        if (Reply.IsEventHandled() && !Event.IsControlDown() && !Event.IsAltDown()
            && (Character >= TEXT(' ') || Character == TEXT('\b')))
        {
            OnTyped.ExecuteIfBound(Character);
        }
        return Reply;
    }

    FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override
    {
        if (Event.IsControlDown() && Event.GetEffectingButton() == EKeys::LeftMouseButton && OnControlClick.IsBound())
        {
            FReply Reply = OnControlClick.Execute(Geometry, Event);
            if (Reply.IsEventHandled())
            {
                return Reply;
            }
        }
        return SMultiLineEditableText::OnMouseButtonDown(Geometry, Event);
    }
};

struct FNavigationPoint
{
    FString Path;
    FTextLocation Location;
};

struct FRetainedDocument
{
    FCppEditorDocument Document;
    FTextLocation Location;
};

struct FAutomaticCompletion
{
    FTextLocation Location;
    double Due = 0;
    FString TriggerCharacter;
};

FString ReadPath(const FString& Value)
{
    FString Path = Value.TrimStartAndEnd();
    if (Path.Len() >= 2 && Path[0] == TEXT('"') && Path[Path.Len() - 1] == TEXT('"'))
    {
        Path = Path.Mid(1, Path.Len() - 2);
    }
    return Path;
}

FString DocumentKey(const FString& Path)
{
#if PLATFORM_WINDOWS
    return Path.ToLower();
#else
    return Path;
#endif
}

bool FindLine(const FString& Text, int32 Line, FStringView& Result)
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
    Result = FStringView(Text).Mid(Start, End - Start);
    return true;
}

bool IsValidPosition(const FString& Text, int32 Line, int32 Column)
{
    FStringView LineText;
    return Column >= 0 && FindLine(Text, Line, LineText) && Column <= LineText.Len();
}

bool IsInRange(const FTextLocation& Location, const FCliceRange& Range)
{
    const int32 Line = Location.GetLineIndex();
    const int32 Column = Location.GetOffset();
    return (Line > Range.Line || (Line == Range.Line && Column >= Range.Character))
        && (Line < Range.EndLine || (Line == Range.EndLine && Column < Range.EndCharacter));
}

bool IsIncludeLine(const FString& Text, int32 Line)
{
    FStringView LineText;
    if (!FindLine(Text, Line, LineText))
    {
        return false;
    }
    LineText = LineText.TrimStart();
    if (!LineText.StartsWith(TEXT("#")))
    {
        return false;
    }
    const FStringView Directive = LineText.Mid(1).TrimStart();
    return Directive.StartsWith(TEXT("include")) || Directive.StartsWith(TEXT("import"));
}

void PushNavigationPoint(TArray<FNavigationPoint>& History, FNavigationPoint Point)
{
    if (History.Num() == NavigationLimit)
    {
        History.RemoveAt(0);
    }
    History.Add(MoveTemp(Point));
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

FLinearColor SeverityColor(int32 Severity)
{
    switch (Severity)
    {
    case 1: return FLinearColor(FColor(0xFFE06C75));
    case 2: return FLinearColor(FColor(0xFFE5C07B));
    case 3: return FLinearColor(FColor(0xFF61AFEF));
    default: return FLinearColor(FColor(0xFFABB2BF));
    }
}
}

struct SCppEditor::FState
{
    FCppEditorDocument Document;
    TMap<FString, FRetainedDocument> RetainedDocuments;
    FCliceClient Client;
    TSharedPtr<FCppSyntaxMarshaller> SyntaxMarshaller;
    TSharedPtr<FCppEditorViewportLayout> ViewLayout;
    TSharedPtr<SCppEditorViewport> Viewport;
    TArray<TSharedPtr<FCliceDiagnostic>> Diagnostics;
    TArray<TSharedPtr<FCliceCompletion>> Completions;
    TOptional<FTextLocation> CompletionLocation;
    TOptional<FAutomaticCompletion> AutomaticCompletion;
    TOptional<FTextLocation> NavigationLocation;
    TArray<FNavigationPoint> BackHistory;
    TArray<FNavigationPoint> ForwardHistory;
    TOptional<double> PendingChangeTime;
    TSharedPtr<FActiveTimerHandle> ServerTimer;
    FText DocumentMessage;
    FText ServerMessage = LOCTEXT("ServerDisconnected", "clice disconnected");
    int32 SelectedCompletion = 0;
    bool bShowProblems = false;
    bool bWaitingForDocumentLink = false;
    bool bUpdatingText = false;
};

SCppEditor::SCppEditor() : State(MakeUnique<FState>()) {}

SCppEditor::~SCppEditor()
{
    State->Client.OnStatus.Unbind();
    State->Client.OnDiagnostics.Unbind();
    State->Client.OnCompletions.Unbind();
    State->Client.OnSemanticTokens.Unbind();
    State->Client.OnDefinitions.Unbind();
    State->Client.OnDocumentLinks.Unbind();
    State->Client.Stop();
}

void SCppEditor::Construct(const FArguments& InArgs)
{
    State->Client.OnStatus.BindSP(this, &SCppEditor::OnServerStatus);
    State->Client.OnDiagnostics.BindSP(this, &SCppEditor::OnDiagnostics);
    State->Client.OnCompletions.BindSP(this, &SCppEditor::OnCompletions);
    State->Client.OnSemanticTokens.BindSP(this, &SCppEditor::OnSemanticTokens);
    State->Client.OnDefinitions.BindSP(this, &SCppEditor::OnDefinitions);
    State->Client.OnDocumentLinks.BindSP(this, &SCppEditor::OnDocumentLinks);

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
                SNew(SButton).Text(this, &SCppEditor::GetProblemsText)
                .IsFocusable(false)
                .OnClicked(this, &SCppEditor::ToggleProblems)
                .ToolTipText(LOCTEXT("ProblemsTip", "Show or hide the list of diagnostics"))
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
                SNew(SButton).Text(LOCTEXT("Open", "Open"))
                .ToolTipText(LOCTEXT("OpenTip", "Open this path. Use Ctrl+P to find a workspace file."))
                .OnClicked(this, &SCppEditor::OnOpenClicked)
            ]
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
            [
                SNew(SButton).Text(LOCTEXT("Save", "Save"))
                .IsFocusable(false)
                .IsEnabled(this, &SCppEditor::IsCurrentDocumentDirty)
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
    static const FSlateColorBrush CodeBackground(FLinearColor::FromSRGBColor(FColor(0xFF282C34)));
    const TSharedRef<SScrollBar> HorizontalBar = SNew(SScrollBar).Orientation(Orient_Horizontal);
    const TSharedRef<SScrollBar> VerticalBar = SNew(SScrollBar).Orientation(Orient_Vertical);
    const TSharedRef<FCppSyntaxMarshaller> Marshaller = MakeShared<FCppSyntaxMarshaller>();
    const TSharedRef<FCppEditorViewportLayout> ViewLayout = MakeShared<FCppEditorViewportLayout>();
    State->SyntaxMarshaller = Marshaller;
    State->ViewLayout = ViewLayout;

    TSharedRef<SCppCodeText> Text = SNew(SCppCodeText)
        .TextStyle(&FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("MonospacedText"))
        .Marshaller(Marshaller)
        .CreateSlateTextLayout(ViewLayout->CreateFactory())
        .Justification(ETextJustify::InvariantLeft)
        .HintText(LOCTEXT("SourceHint", "Open a source file to edit"))
        .IsReadOnly_Lambda([this] { return !HasDocument(); })
        .HScrollBar(HorizontalBar)
        .VScrollBar(VerticalBar)
        .Margin(FMargin(4.f))
        .ClearKeyboardFocusOnCommit(false)
        .OnTextChanged(this, &SCppEditor::OnCodeChanged)
        .OnCursorMoved(this, &SCppEditor::OnCursorMoved)
        .OnKeyDownHandler(this, &SCppEditor::OnCodeKeyDown);
    Text->OnTyped.BindSP(this, &SCppEditor::OnCharacterTyped);
    Text->OnControlClick.BindSP(this, &SCppEditor::OnCodeControlClick);
    CodeText = Text;
    TSharedPtr<SOverlay> Overlay;

    TSharedRef<SWidget> Area = SNew(SBorder)
        .BorderImage(&CodeBackground)
        .Padding(3.f)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot().FillHeight(1.f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.f)
                [
                    SAssignNew(Overlay, SOverlay)
                    + SOverlay::Slot()
                    [
                        SAssignNew(State->Viewport, SCppEditorViewport)
                        .LayoutCapture(ViewLayout)
                        .CodeText(Text)
                    ]
                    + SOverlay::Slot()
                    [
                        SNew(SConstraintCanvas)
                        .Visibility(EVisibility::SelfHitTestInvisible)
                        + SConstraintCanvas::Slot()
                        .Alignment(FVector2D::ZeroVector)
                        .Offset(TAttribute<FMargin>::CreateSP(this, &SCppEditor::GetCompletionPlacement))
                        [
                            BuildCompletions()
                        ]
                    ]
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
    CodeOverlay = Overlay;
    return Area;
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
    return SNew(SBorder)
        .BorderImage(FCoreStyle::Get().GetBrush("ToolPanel.GroupBorder"))
        .Padding(2.f)
        .Visibility(this, &SCppEditor::GetCompletionVisibility)
        [
            SAssignNew(CompletionList, SListView<TSharedPtr<FCliceCompletion>>)
            .ListItemsSource(&State->Completions)
            .SelectionMode(ESelectionMode::Single)
            .IsFocusable(false)
            .OnGenerateRow(this, &SCppEditor::GenerateCompletionRow)
        ];
}

FMargin SCppEditor::GetCompletionPlacement() const
{
    const TSharedPtr<FSlateTextLayout> Layout = State->ViewLayout->Get();
    if (!Layout || !State->CompletionLocation.IsSet() || !CodeOverlay)
    {
        return FMargin();
    }

    const FTextLocation Location = State->CompletionLocation.GetValue();
    const int32 ViewIndex = Layout->GetLineViewIndexForTextLocation(Location, true);
    if (!Layout->GetLineViews().IsValidIndex(ViewIndex))
    {
        return FMargin();
    }
    const FTextLayout::FLineView& Line = Layout->GetLineViews()[ViewIndex];
    const FGeometry& OverlayGeometry = CodeOverlay->GetCachedGeometry();
    const FVector2D Bounds = OverlayGeometry.GetLocalSize();
    const float Scale = Layout->GetScale();
    const FVector2D Caret = Location.GetOffset() > 0
        ? FVector2D(Layout->GetLocationAt(Location, true)) / Scale
        : FVector2D(Layout->GetMargin().Left - Layout->GetScaledScrollOffset().X / Scale,
            (Line.OffsetY + Layout->GetVerticalDisplayOffset()) / Scale);
    const FVector2D Anchor = OverlayGeometry.AbsoluteToLocal(CodeText->GetCachedGeometry().LocalToAbsolute(Caret));
    const float LineHeight = Line.Size.Y / Scale;
    if (Anchor.Y + LineHeight < 0 || Anchor.Y > Bounds.Y)
    {
        return FMargin();
    }
    const float Width = FMath::Min(CompletionMaxWidth, static_cast<float>(Bounds.X));
    const float Height = FMath::Min3(CompletionMaxHeight, static_cast<float>(Bounds.Y),
        CompletionRowHeight * State->Completions.Num() + 4.f);
    const float Below = Anchor.Y + LineHeight;
    return FMargin(FMath::Clamp<float>(Anchor.X, 0.f, Bounds.X - Width),
        FMath::Clamp(Below + Height <= Bounds.Y ? Below : static_cast<float>(Anchor.Y) - Height,
            0.f, static_cast<float>(Bounds.Y) - Height), Width, Height);
}

bool SCppEditor::OpenFile(const FString& Path)
{
    return NavigateTo(Path, INDEX_NONE, 0);
}

bool SCppEditor::NavigateTo(const FString& Path, int32 Line, int32 Column, bool bRecordHistory)
{
    const FString CleanPath = ReadPath(Path);
    if (CleanPath.IsEmpty())
    {
        State->DocumentMessage = LOCTEXT("NoPath", "Enter a source file path.");
        return false;
    }

    FString AbsolutePath = FPaths::ConvertRelativePathToFull(GetWorkspacePath(), CleanPath);
    FPaths::NormalizeFilename(AbsolutePath);
    const FNavigationPoint Previous{ State->Document.GetPath(), CodeText->GetCursorLocation() };
    const bool bDifferentFile = !FPaths::IsSamePath(Previous.Path, AbsolutePath);
    if (bDifferentFile)
    {
        const FString Key = DocumentKey(AbsolutePath);
        FRetainedDocument Next;
        if (!State->RetainedDocuments.RemoveAndCopyValue(Key, Next))
        {
            FString Error;
            if (!Next.Document.Load(AbsolutePath, Error))
            {
                State->DocumentMessage = FText::AsCultureInvariant(Error);
                return false;
            }
        }
        if (IsCurrentDocumentDirty())
        {
            State->RetainedDocuments.Add(DocumentKey(Previous.Path),
                FRetainedDocument{ MoveTemp(State->Document), Previous.Location });
        }
        State->Document = MoveTemp(Next.Document);
        if (Line == INDEX_NONE)
        {
            Line = Next.Location.GetLineIndex();
            Column = Next.Location.GetOffset();
        }
        ShowDocument();
    }

    FStringView LineText;
    if (Line != INDEX_NONE)
    {
        const FTextLocation Location = FindLine(State->Document.GetText(), Line, LineText)
            ? FTextLocation(Line, FMath::Clamp(Column, 0, LineText.Len()))
            : FTextLocation();
        CodeText->GoTo(Location);
        CodeText->ScrollTo(Location);
    }
    if (bRecordHistory && !Previous.Path.IsEmpty()
        && (bDifferentFile || !(Previous.Location == CodeText->GetCursorLocation())))
    {
        PushNavigationPoint(State->BackHistory, Previous);
        State->ForwardHistory.Reset();
    }
    return true;
}

void SCppEditor::NavigateHistory(bool bForward)
{
    TArray<FNavigationPoint>& From = bForward ? State->ForwardHistory : State->BackHistory;
    TArray<FNavigationPoint>& To = bForward ? State->BackHistory : State->ForwardHistory;
    const FNavigationPoint Previous{ State->Document.GetPath(), CodeText->GetCursorLocation() };
    while (!From.IsEmpty())
    {
        const FNavigationPoint Destination = From.Pop(EAllowShrinking::No);
        if (NavigateTo(Destination.Path, Destination.Location.GetLineIndex(), Destination.Location.GetOffset(), false))
        {
            State->DocumentMessage = FText::GetEmpty();
            PushNavigationPoint(To, Previous);
            FocusCode();
            return;
        }
    }
}

void SCppEditor::FocusCode()
{
    if (FSlateApplication::IsInitialized())
    {
        FSlateApplication::Get().SetKeyboardFocus(CodeText);
    }
}

void SCppEditor::ShowFilePicker()
{
    ClearCompletions();
    OpenCppEditorFilePicker(SharedThis(this), GetWorkspacePath(),
        [WeakEditor = TWeakPtr<SCppEditor>(SharedThis(this))](const FString& Path)
        {
            if (const TSharedPtr<SCppEditor> Editor = WeakEditor.Pin())
            {
                Editor->OpenFile(Path);
                Editor->FocusCode();
            }
        });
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
    return IsCurrentDocumentDirty() || !State->RetainedDocuments.IsEmpty();
}

bool SCppEditor::IsCurrentDocumentDirty() const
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
        LOCTEXT("SaveBeforeClose", "Save all edited files before closing?"));
    if (Choice != EAppReturnType::Yes)
    {
        return Choice == EAppReturnType::No;
    }
    if (IsCurrentDocumentDirty() && !SaveDocument())
    {
        return false;
    }
    for (auto It = State->RetainedDocuments.CreateIterator(); It; ++It)
    {
        FString Error;
        if (!It.Value().Document.Save(Error))
        {
            State->DocumentMessage = FText::AsCultureInvariant(Error);
            return false;
        }
        It.RemoveCurrent();
    }
    return true;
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
    State->NavigationLocation.Reset();
    State->DocumentMessage = FText::GetEmpty();
    FileInput->SetText(FText::AsCultureInvariant(State->Document.GetPath()));
    {
        TGuardValue<bool> Guard(State->bUpdatingText, true);
        const bool bHadCodeFocus = CodeText->HasKeyboardFocus();
        // A new text widget keeps undo entries from one source file out of the next file.
        CodeArea->SetContent(BuildCodeArea());
        CodeText->SetText(FText::AsCultureInvariant(State->Document.GetText()));
        CodeText->GoTo(FTextLocation());
        if (bHadCodeFocus)
        {
            FocusCode();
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
    State->NavigationLocation.Reset();
    ClearCompletions();
    ClearDiagnostics();
    State->PendingChangeTime = FPlatformTime::Seconds() + ChangeDelaySeconds;
    OnSemanticTokens({});
}

void SCppEditor::OnCursorMoved(const FTextLocation& Location)
{
    if (State->CompletionLocation.IsSet() && !(State->CompletionLocation.GetValue() == Location))
    {
        ClearCompletions();
    }
    if (State->AutomaticCompletion.IsSet() && !(State->AutomaticCompletion->Location == Location))
    {
        State->AutomaticCompletion.Reset();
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
    const double Now = FPlatformTime::Seconds();
    if (State->PendingChangeTime.IsSet() && Now >= State->PendingChangeTime.GetValue())
    {
        FlushChanges();
    }
    State->Client.Tick();
    if (State->Client.IsRunning())
    {
        if (State->AutomaticCompletion.IsSet() && Now >= State->AutomaticCompletion->Due)
        {
            const FAutomaticCompletion Pending = MoveTemp(State->AutomaticCompletion.GetValue());
            State->AutomaticCompletion.Reset();
            if (CodeText->HasKeyboardFocus() && CodeText->GetCursorLocation() == Pending.Location)
            {
                const ECliceCompletionTrigger Trigger = Pending.TriggerCharacter.IsEmpty()
                    ? ECliceCompletionTrigger::Invoked : ECliceCompletionTrigger::TriggerCharacter;
                RequestCompletion(Trigger, Pending.TriggerCharacter);
            }
        }
        return EActiveTimerReturnType::Continue;
    }

    ClearCompletions();
    ClearDiagnostics();
    State->NavigationLocation.Reset();
    OnSemanticTokens({});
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
    State->NavigationLocation.Reset();
    OnSemanticTokens({});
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
    State->NavigationLocation.Reset();
    OnSemanticTokens({});
    FlushChanges();
    State->Client.Stop();
    State->ServerMessage = LOCTEXT("ServerDisconnected", "clice disconnected");
    return FReply::Handled();
}

FReply SCppEditor::OnOpenClicked()
{
    if (OpenFile(FileInput->GetText().ToString()))
    {
        FocusCode();
    }
    return FReply::Handled();
}

FReply SCppEditor::OnSaveClicked()
{
    SaveDocument();
    return FReply::Handled();
}

FReply SCppEditor::OnReloadClicked()
{
    if (IsCurrentDocumentDirty()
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

FReply SCppEditor::OnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& Event)
{
    const FKey Key = Event.GetKey();
    if (Event.IsControlDown() && !Event.IsAltDown() && !Event.IsRepeat() && Key == EKeys::P)
    {
        ShowFilePicker();
        return FReply::Handled();
    }
    if (Event.IsAltDown() && (Key == EKeys::Left || Key == EKeys::Right))
    {
        NavigateHistory(Key == EKeys::Right);
        return FReply::Handled();
    }
    return SCompoundWidget::OnPreviewKeyDown(Geometry, Event);
}

FReply SCppEditor::OnCodeKeyDown(const FGeometry&, const FKeyEvent& Event)
{
    const FKey Key = Event.GetKey();
    if (Event.IsControlDown() && Key == EKeys::S)
    {
        return OnSaveClicked();
    }
    if (Event.IsControlDown() && Key == EKeys::SpaceBar)
    {
        RequestCompletion(ECliceCompletionTrigger::Invoked, FString());
        return FReply::Handled();
    }
    if (Key == EKeys::F12)
    {
        RequestDefinition(CodeText->GetCursorLocation());
        return FReply::Handled();
    }
    if (Key == EKeys::Escape && (State->CompletionLocation.IsSet() || State->AutomaticCompletion.IsSet()))
    {
        ClearCompletions();
        return FReply::Handled();
    }
    if (!State->Completions.IsEmpty())
    {
        if (Key == EKeys::Up || Key == EKeys::Down)
        {
            State->SelectedCompletion = FMath::Clamp(State->SelectedCompletion + (Key == EKeys::Up ? -1 : 1),
                0, State->Completions.Num() - 1);
            const TSharedPtr<FCliceCompletion>& Item = State->Completions[State->SelectedCompletion];
            CompletionList->SetSelection(Item, ESelectInfo::Direct);
            CompletionList->RequestScrollIntoView(Item);
            return FReply::Handled();
        }
        if ((Key == EKeys::Enter || Key == EKeys::Tab) && !Event.IsShiftDown() && !Event.IsControlDown())
        {
            return ApplyCompletion(State->Completions[State->SelectedCompletion]);
        }
    }
    return FReply::Unhandled();
}

FReply SCppEditor::OnCodeControlClick(const FGeometry& Geometry, const FPointerEvent& Event)
{
    if (!HasDocument() || !State->Client.IsReady())
    {
        return FReply::Unhandled();
    }
    const TSharedPtr<FSlateTextLayout> Layout = State->ViewLayout->Get();
    if (!Layout || Layout->GetLineViews().IsEmpty())
    {
        return FReply::Unhandled();
    }
    ETextHitPoint HitPoint;
    const FVector2D Local = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition());
    const FTextLocation Location = Layout->GetTextLocationAt(Local * Layout->GetScale(), &HitPoint);
    if (HitPoint != ETextHitPoint::WithinText)
    {
        return FReply::Unhandled();
    }
    RequestDefinition(Location);
    return FReply::Handled();
}

void SCppEditor::RequestDefinition(const FTextLocation& Location)
{
    ClearCompletions();
    State->NavigationLocation.Reset();
    State->bWaitingForDocumentLink = false;
    if (!HasDocument() || !State->Client.IsReady())
    {
        State->DocumentMessage = LOCTEXT("DefinitionUnavailable", "Connect clice to go to a definition.");
        return;
    }
    FlushChanges();
    if (State->Client.RequestDefinition(Location.GetLineIndex(), Location.GetOffset()))
    {
        State->NavigationLocation = Location;
        State->DocumentMessage = LOCTEXT("DefinitionPending", "Finding definition…");
    }
}

void SCppEditor::OnDefinitions(const TArray<FCliceLocation>& Definitions)
{
    if (!State->NavigationLocation.IsSet() || State->bWaitingForDocumentLink)
    {
        return;
    }
    const FTextLocation Location = State->NavigationLocation.GetValue();
    for (const FCliceLocation& Definition : Definitions)
    {
        if (NavigateTo(Definition.Path, Definition.Range.Line, Definition.Range.Character))
        {
            State->NavigationLocation.Reset();
            State->DocumentMessage = FText::GetEmpty();
            FocusCode();
            return;
        }
    }
    if (IsIncludeLine(State->Document.GetText(), Location.GetLineIndex()) && State->Client.RequestDocumentLinks())
    {
        State->bWaitingForDocumentLink = true;
        return;
    }
    State->NavigationLocation.Reset();
    State->DocumentMessage = LOCTEXT("DefinitionMissing", "No definition found at this position.");
}

void SCppEditor::OnDocumentLinks(const TArray<FCliceDocumentLink>& Links)
{
    if (!State->NavigationLocation.IsSet() || !State->bWaitingForDocumentLink)
    {
        return;
    }
    const FTextLocation Location = State->NavigationLocation.GetValue();
    State->NavigationLocation.Reset();
    State->bWaitingForDocumentLink = false;
    for (const FCliceDocumentLink& Link : Links)
    {
        if (IsInRange(Location, Link.Source) && NavigateTo(Link.Target.Path, Link.Target.Range.Line, Link.Target.Range.Character))
        {
            State->DocumentMessage = FText::GetEmpty();
            FocusCode();
            return;
        }
    }
    State->DocumentMessage = LOCTEXT("IncludeMissing", "No include target found at this position.");
}

void SCppEditor::OnFileCommitted(const FText& Text, ETextCommit::Type CommitType)
{
    if (CommitType == ETextCommit::OnEnter && OpenFile(Text.ToString()))
    {
        FocusCode();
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
    State->Viewport->SetDiagnostics(Diagnostics);
    DiagnosticList->RequestListRefresh();
}

void SCppEditor::ClearDiagnostics()
{
    if (!State->Diagnostics.IsEmpty())
    {
        State->Diagnostics.Reset();
        State->Viewport->SetDiagnostics({});
        DiagnosticList->RequestListRefresh();
    }
}

void SCppEditor::OnSemanticTokens(const TArray<FCliceSemanticToken>& Tokens)
{
    if ((!Tokens.IsEmpty() && State->PendingChangeTime.IsSet()) || !State->SyntaxMarshaller)
    {
        return;
    }
    if (State->SyntaxMarshaller->SetSemanticTokens(Tokens, State->Document.GetText()))
    {
        // Slate refreshes a dirty marshaller from the active buffer, preserving caret and selection.
        static_cast<ISlateEditableTextWidget&>(*CodeText).EnsureActiveTick();
    }
}

bool SCppEditor::CanRequestCompletion() const
{
    return HasDocument() && State->Client.IsReady();
}

void SCppEditor::OnCharacterTyped(TCHAR Character)
{
    if (!State->PendingChangeTime.IsSet() || !CanRequestCompletion() || State->bUpdatingText)
    {
        return;
    }
    FString TriggerCharacter = FString::Chr(Character);
    if (Character == TEXT('\b'))
    {
        const FTextLocation Location = CodeText->GetCursorLocation();
        FStringView Line;
        if (!FindLine(State->Document.GetText(), Location.GetLineIndex(), Line)
            || Location.GetOffset() <= 0 || Location.GetOffset() > Line.Len())
        {
            return;
        }
        const TCHAR Previous = Line[Location.GetOffset() - 1];
        if (!FChar::IsAlnum(Previous) && Previous != TEXT('_'))
        {
            return;
        }
        TriggerCharacter.Reset();
    }
    else if (!State->Client.IsCompletionTriggerCharacter(TriggerCharacter))
    {
        if (!FChar::IsAlnum(Character) && Character != TEXT('_'))
        {
            return;
        }
        TriggerCharacter.Reset();
    }
    else if (Character == TEXT(' '))
    {
        if (!IsIncludeLine(State->Document.GetText(), CodeText->GetCursorLocation().GetLineIndex()))
        {
            return;
        }
    }
    State->AutomaticCompletion = FAutomaticCompletion{ CodeText->GetCursorLocation(),
        FPlatformTime::Seconds() + CompletionDelaySeconds, MoveTemp(TriggerCharacter) };
}

void SCppEditor::RequestCompletion(ECliceCompletionTrigger Trigger, const FString& TriggerCharacter)
{
    if (!CanRequestCompletion())
    {
        return;
    }
    ClearCompletions();
    FlushChanges();
    const FTextLocation Location = CodeText->GetCursorLocation();
    if (State->Client.RequestCompletion(Location.GetLineIndex(), Location.GetOffset(), Trigger, TriggerCharacter))
    {
        State->CompletionLocation = Location;
    }
}

void SCppEditor::OnCompletions(const TArray<FCliceCompletion>& Completions)
{
    if (!State->CompletionLocation.IsSet() || !CodeText->HasKeyboardFocus()
        || !(CodeText->GetCursorLocation() == State->CompletionLocation.GetValue()))
    {
        return;
    }

    State->Completions.Reset(Completions.Num());
    for (const FCliceCompletion& Completion : Completions)
    {
        State->Completions.Add(MakeShared<FCliceCompletion>(Completion));
    }
    State->SelectedCompletion = 0;
    CompletionList->RequestListRefresh();
    if (!State->Completions.IsEmpty())
    {
        CompletionList->SetSelection(State->Completions[0], ESelectInfo::Direct);
        CompletionList->RequestScrollIntoView(State->Completions[0]);
    }
    else
    {
        State->CompletionLocation.Reset();
    }
}

void SCppEditor::ClearCompletions()
{
    State->AutomaticCompletion.Reset();
    State->CompletionLocation.Reset();
    if (!State->Completions.IsEmpty())
    {
        CompletionList->ClearSelection();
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
    if (Diagnostic.IsValid() && NavigateTo(State->Document.GetPath(), Diagnostic->Line, Diagnostic->Character))
    {
        return FReply::Handled().SetUserFocus(CodeText.ToSharedRef());
    }
    return FReply::Handled();
}

EVisibility SCppEditor::GetDiagnosticVisibility() const
{
    return State->bShowProblems && !State->Diagnostics.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed;
}

FReply SCppEditor::ToggleProblems()
{
    State->bShowProblems = !State->bShowProblems;
    return FReply::Handled();
}

EVisibility SCppEditor::GetCompletionVisibility() const
{
    return State->Completions.IsEmpty() || !CodeText->HasKeyboardFocus() ? EVisibility::Collapsed : EVisibility::Visible;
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
        IsCurrentDocumentDirty() ? LOCTEXT("DirtyMarker", "*") : FText::GetEmpty(),
        FText::AsNumber(Location.GetLineIndex() + 1),
        FText::AsNumber(Location.GetOffset() + 1),
        State->DocumentMessage);
}

FText SCppEditor::GetServerStatus() const
{
    return State->ServerMessage;
}

FText SCppEditor::GetProblemsText() const
{
    return FText::Format(LOCTEXT("ProblemsCount", "Problems ({0})"), FText::AsNumber(State->Diagnostics.Num()));
}

TSharedRef<ITableRow> SCppEditor::GenerateDiagnosticRow(TSharedPtr<FCliceDiagnostic> Item, const TSharedRef<STableViewBase>& Owner)
{
    const FText Label = FText::Format(LOCTEXT("DiagnosticLabel", "{0}  {1}:{2}  {3}"),
        SeverityText(Item->Severity), FText::AsNumber(Item->Line + 1), FText::AsNumber(Item->Character + 1),
        FText::AsCultureInvariant(Item->Message));
    return SNew(STableRow<TSharedPtr<FCliceDiagnostic>>, Owner)
        [
            SNew(SButton).ToolTipText(Label).HAlign(HAlign_Left).IsFocusable(false)
            .OnClicked(this, &SCppEditor::JumpToDiagnostic, Item)
            [
                SNew(STextBlock).Text(Label).ColorAndOpacity(SeverityColor(Item->Severity))
            ]
        ];
}

TSharedRef<ITableRow> SCppEditor::GenerateCompletionRow(TSharedPtr<FCliceCompletion> Item, const TSharedRef<STableViewBase>& Owner)
{
    return SNew(STableRow<TSharedPtr<FCliceCompletion>>, Owner)
        [
            SNew(SBox).HeightOverride(CompletionRowHeight)
            [
                SNew(SButton).ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
                .ToolTipText(FText::AsCultureInvariant(Item->Detail))
                .HAlign(HAlign_Left).IsFocusable(false)
                .OnClicked(this, &SCppEditor::ApplyCompletion, Item)
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        SNew(STextBlock).Text(FText::AsCultureInvariant(Item->Label))
                    ]
                    + SHorizontalBox::Slot().FillWidth(1.f).Padding(12.f, 0.f, 0.f, 0.f)
                    [
                        SNew(STextBlock).Text(FText::AsCultureInvariant(Item->Detail))
                        .ColorAndOpacity(FLinearColor(FColor(0xFFABB2BF)))
                        .OverflowPolicy(ETextOverflowPolicy::Ellipsis)
                    ]
                ]
            ]
        ];
}

#undef LOCTEXT_NAMESPACE
