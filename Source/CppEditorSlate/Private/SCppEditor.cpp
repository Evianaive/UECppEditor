#include "SCppEditor.h"

#include "Brushes/SlateColorBrush.h"
#include "CliceClient.h"
#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Widgets/SWindow.h"
#endif
#include "CppEditorDocument.h"
#include "CppEditCommands.h"
#include "CppEditHistory.h"
#include "CppEditorHost.h"
#include "CppCompletionPopup.h"
#include "CppCompletionRanking.h"
#include "CppEditorHighlighting.h"
#include "CppHighlightSettings.h"
#include "CppSyntaxMarshaller.h"
#include "SCppEditorFilePicker.h"
#include "SCppFindBar.h"
#include "SCppEditorViewport.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/MultiBoxExtender.h"
#include "Framework/Text/SlateTextLayout.h"
#include "Framework/Text/TextHitPoint.h"
#include "Framework/Text/TextLayout.h"
#include "HAL/PlatformTime.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "InputCoreTypes.h"

#include "Misc/CommandLine.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Styling/CoreStyle.h"
#include "Templates/UnrealTemplate.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "CppEditorSlate"
DEFINE_LOG_CATEGORY_STATIC(LogCppEditorNavigation, Log, All);

namespace
{
// Member access is an explicit boundary. Let it run on the next client
// tick, while still coalescing letters in a rapidly typed identifier.
constexpr double IdentifierDelaySeconds = 0.10;
constexpr float PollPeriodSeconds = 0.05f;
constexpr int32 NavigationLimit = 128;
constexpr int32 IndentWidth = FCppEditCommands::IndentWidth;

// UE's default string key comparison folds case. C++ identifiers and
// parameter types can differ only by case and must remain distinct.
struct FCompletionSpelling
{
    FStringView Name, Parameters;
    FCppCompletionEntry::EKind Kind;

    bool operator==(const FCompletionSpelling& Other) const
    {
        return Kind == Other.Kind && Name.Equals(Other.Name, ESearchCase::CaseSensitive) &&
            Parameters.Equals(Other.Parameters, ESearchCase::CaseSensitive);
    }

    friend uint32 GetTypeHash(const FCompletionSpelling& Key)
    {
        return HashCombineFast(GetTypeHash(Key.Name), GetTypeHash(Key.Parameters));
    }
};

// Only the old text-widget protocol encoded argument roles in the label.
FCppCompletionEntry ImportLegacyHint(const FCppCompletionHintsV1::FEntry& Hint)
{
    using EKind = FCppCompletionEntry::EKind;
    FCppCompletionEntry Entry{Hint.Name, Hint.Parameters.IsEmpty() ? EKind::Type : EKind::Macro,
        Hint.Parameters, Hint.Header};
    if (Hint.Parameters.StartsWith(TEXT("(")) && Hint.Parameters.EndsWith(TEXT(")")))
    {
        TArray<FString> Params;
        Hint.Parameters.Mid(1, Hint.Parameters.Len() - 2).ParseIntoArray(Params, TEXT(","), false);
        Entry.TypeArgument = Params.IndexOfByPredicate([](const FString& Value)
        {
            const FStringView Param = FStringView(Value).TrimStartAndEnd();
            for (TCHAR C : Param) if (!FChar::IsAlnum(C) && C != '_') return false;
            return Param.EndsWith(TEXT("Type"), ESearchCase::CaseSensitive);
        });
    }
    return Entry;
}

void CollectHostHints(TConstArrayView<FCppCompletionEntry> Entries, const SMultiLineEditableText& Input,
    const FCppSyntaxMarshaller& Syntax, FStringView Before, int32 Start,
    TArray<FCliceCompletion>& Out, bool& bTypeArgument)
{
    using EKind = FCppCompletionEntry::EKind;
    bTypeArgument = false;
    if (Entries.IsEmpty() || Start < 0 || Start > Before.Len()) return;
    const FStringView Prefix = Before.Mid(Start);
    const FStringView Left = Before.Left(Start).TrimStartAndEnd();
    if (Left.StartsWith(TEXT("#")) || Left.EndsWith(TEXT(".")) ||
        Left.EndsWith(TEXT("->")) || Left.EndsWith(TEXT("::"))) return;
    const bool bType = CppCompletion::IsTypeArgument(Left, Entries);
    if ((!bType && Prefix.Len() < 2) || !Syntax.IsCode(Input.GetCursorLocation().GetLineIndex(), Before)) return;
    bTypeArgument = bType;
    for (const auto& Hint : Entries)
    {
        const bool bCall = Hint.Kind == EKind::Macro || Hint.Kind == EKind::Function;
        if ((bType && Hint.Kind != EKind::Type) || (!bType && Hint.Kind == EKind::Type && Prefix.Len() < 3) ||
            !FStringView(Hint.Name).StartsWith(Prefix, ESearchCase::IgnoreCase)) continue;
        FCliceCompletion& Row = Out.AddDefaulted_GetRef();
        Row.Label = Hint.Name;
        Row.InsertText = bCall ? Hint.Name + TEXT("()") : Hint.Name;
        Row.Parameters = Hint.Parameters;
        Row.Description = Hint.Header;
        switch (Hint.Kind)
        {
        case EKind::Macro: Row.Kind = CppCompletion::HostMacroKind; break;
        case EKind::Function: Row.Kind = 3; break;
        case EKind::Type: Row.Kind = 7; break;
        case EKind::Identifier: Row.Kind = 6; break;
        }
    }
}

DECLARE_DELEGATE_OneParam(FOnCodeTyped, TCHAR);
DECLARE_DELEGATE_RetVal_TwoParams(FReply, FOnCodeControlClick, const FGeometry&, const FPointerEvent&);

class SCppCodeText final : public SMultiLineEditableText
{
public:
    FSimpleDelegate OnActivated;
    FSimpleDelegate OnDeactivated;
    bool bTyping = false;
    FCppEditCommands Commands;
    TWeakPtr<FSlateTextLayout> EditingLayout;
    TSharedPtr<FCppEditHistory> History;
    TSharedPtr<FCppSyntaxMarshaller> Syntax;

    void RefreshHighlighting()
    {
        // Run names stay the same when only the palette changes. Ask Slate to
        // rebuild those runs while preserving its selection and cursor.
        Syntax->MakeDirty();
        Refresh();
    }

    TSharedRef<ITextInputMethodContext> InputMethod() const { return SlateEditableTextLayout.GetTextInputMethodContext(); }
    bool CanEdit() const { return !IsTextReadOnly() && !InputMethod()->IsComposing(); }

    // Slate broadcasts provisional IME text as well as the commit, with
    // IsComposing still set on the final notification. Only defer history.
    TOptional<FString> Composition;
    FTextSelection CompositionSelection;

    void FlushComposition()
    {
        if (!Composition.IsSet()) return;
        if (History) History->Changed(MoveTemp(Composition.GetValue()), CompositionSelection);
        Composition.Reset();
    }

    EActiveTimerReturnType CheckComposition(double, float)
    {
        if (InputMethod()->IsComposing()) return EActiveTimerReturnType::Continue;
        FlushComposition();
        return EActiveTimerReturnType::Stop;
    }

    void RecordEdit(FString Text)
    {
        if (InputMethod()->IsComposing())
        {
            if (!Composition.IsSet())
                RegisterActiveTimer(0.f, FWidgetActiveTimerDelegate::CreateSP(this, &SCppCodeText::CheckComposition));
            Composition = MoveTemp(Text);
            CompositionSelection = GetSelection();
            return;
        }
        FlushComposition();
        History->Changed(MoveTemp(Text), GetSelection());
    }

    void BeforeEdit()
    {
        if (!History || InputMethod()->IsComposing()) return;
        FlushComposition();
        History->Before(GetSelection());
    }

    FReply OnKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override
    {
        BeforeEdit();
        return SMultiLineEditableText::OnKeyDown(Geometry, Event);
    }

    bool CanMoveHistory(bool bRedo) const
    {
        return CanEdit() && History && (Composition.IsSet() ? !bRedo : History->CanMove(bRedo));
    }

    // The default text menu owns cut/copy/paste. Override just its undo
    // section so keyboard and context menu always see the same history.
    void BindHistoryMenu()
    {
        const auto Actions = MakeShared<FUICommandList>();
        const auto& Generic = FGenericCommands::Get();
        Actions->MapAction(Generic.Undo, FExecuteAction::CreateSP(this, &SCppCodeText::MoveHistory, false),
            FCanExecuteAction::CreateSP(this, &SCppCodeText::CanMoveHistory, false));
        Actions->MapAction(Generic.Redo, FExecuteAction::CreateSP(this, &SCppCodeText::MoveHistory, true),
            FCanExecuteAction::CreateSP(this, &SCppCodeText::CanMoveHistory, true));
        MenuExtender->AddMenuExtension("EditText", EExtensionHook::Before, nullptr,
            FMenuExtensionDelegate::CreateLambda([Actions](FMenuBuilder& Menu){ Menu.PushCommandList(Actions); }));
        MenuExtender->AddMenuExtension("EditText", EExtensionHook::After, nullptr,
            FMenuExtensionDelegate::CreateLambda([](FMenuBuilder& Menu)
            {
                Menu.AddMenuEntry(FGenericCommands::Get().Redo);
                Menu.PopCommandList();
            }));
    }

    void MoveHistory(bool bRedo)
    {
        if (!CanEdit() || !History) return;
        FlushComposition();
        Commands.Reset();
        if (auto Layout = EditingLayout.Pin()) History->Move(SharedThis(this), *Layout, bRedo);
    }

    void OnFocusLost(const FFocusEvent& Event) override
    {
        OnDeactivated.ExecuteIfBound();
        SMultiLineEditableText::OnFocusLost(Event);
    }

    FOnCodeTyped OnTyped;

    FReply OnFocusReceived(const FGeometry& Geometry, const FFocusEvent& Event) override
    {
        OnActivated.ExecuteIfBound();
        return SMultiLineEditableText::OnFocusReceived(Geometry, Event);
    }

    FOnCodeControlClick OnControlClick;

    FReply OnKeyChar(const FGeometry& Geometry, const FCharacterEvent& Event) override
    {
        if (CppCompletionPopup::AdvanceClosing(*this, Event)) return FReply::Handled();
        const TCHAR Character = Event.GetCharacter();
        if (Character == TEXT('\t') && !Event.IsControlDown() && !Event.IsAltDown())
        {
            // The key-down handler has already processed the editor's Tab command.
            return FReply::Handled();
        }
        TGuardValue<bool> Typing(bTyping, true);
        BeforeEdit();
        const auto Layout = EditingLayout.Pin();
        const bool bEdited = Layout && Syntax && !Event.IsAltDown() && !Event.IsControlDown() && !Event.IsCommandDown() &&
            CanEdit() && Commands.Type(SharedThis(this), Character, *Layout, *Syntax);
        const FReply Reply = bEdited ? FReply::Handled() : SMultiLineEditableText::OnKeyChar(Geometry, Event);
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
    bool bExplicit = false;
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

bool FindLine(const FString& Text, int32 Line, FStringView& Result, int32* LineStart = nullptr)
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
    if (LineStart)
    {
        *LineStart = Start;
    }
    return true;
}

int32 SpacesToNextIndentStop(int32 Column)
{
    return IndentWidth - Column % IndentWidth;
}

struct FIndentationEdit
{
    int32 Offset = 0;
    int32 Delta = IndentWidth;
    bool bTab = false;
};

FIndentationEdit GetOutdentEdit(FStringView Line)
{
    int32 Column = 0;
    int32 Offset = 0;
    int32 PreviousStop = 0;
    while (Offset < Line.Len() && (Line[Offset] == TEXT(' ') || Line[Offset] == TEXT('\t')))
    {
        if (Column % IndentWidth == 0)
        {
            PreviousStop = Offset;
        }
        Column += Line[Offset] == TEXT('\t') ? SpacesToNextIndentStop(Column) : 1;
        ++Offset;
    }
    return { PreviousStop, PreviousStop - Offset };
}

void ChangeIndentation(const TSharedPtr<SMultiLineEditableText>& TextWidget, FSlateTextLayout& Layout, bool bOutdent)
{
    const FTextLocation Cursor = TextWidget->GetCursorLocation();
    const bool bHasSelection = TextWidget->AnyTextSelected();
    const FTextSelection Selection = bHasSelection ? TextWidget->GetSelection() : FTextSelection(Cursor, Cursor);
    const FTextLocation& Begin = Selection.GetBeginning();
    const FTextLocation& End = Selection.GetEnd();
    const int32 FirstLine = Begin.GetLineIndex();
    // An end point at column zero does not touch that line.
    const int32 LastLine = End.GetLineIndex() - (End.GetLineIndex() > FirstLine && End.GetOffset() == 0 ? 1 : 0);
    const TArray<FTextLayout::FLineModel>& Lines = Layout.GetLineModels();
    if (!Lines.IsValidIndex(FirstLine) || !Lines.IsValidIndex(LastLine))
    {
        return;
    }

    if (!bHasSelection && !bOutdent)
    {
        const FStringView Line(*Lines[FirstLine].Text);
        if (Line.StartsWith(TEXT("\t")) && Line.Left(Cursor.GetOffset()).TrimStart().IsEmpty())
        {
            TextWidget->InsertTextAtCursor(FString(TEXT("\t")));
            return;
        }
        int32 Column = 0;
        for (TCHAR Character : Line.Left(FMath::Min(Cursor.GetOffset(), Line.Len())))
        {
            Column += Character == TEXT('\t') ? SpacesToNextIndentStop(Column) : 1;
        }
        TextWidget->InsertTextAtCursor(FString::ChrN(SpacesToNextIndentStop(Column), TEXT(' ')));
        return;
    }

    TArray<FIndentationEdit, TInlineAllocator<16>> Edits;
    bool bChangeMade = false;
    for (int32 LineIndex = FirstLine; LineIndex <= LastLine; ++LineIndex)
    {
        const FStringView Line(*Lines[LineIndex].Text);
        FIndentationEdit Edit = bOutdent ? GetOutdentEdit(Line) : FIndentationEdit{};
        if (!bOutdent && Line.StartsWith(TEXT("\t"))) Edit = {0, 1, true};
        Edits.Add(Edit);
        bChangeMade |= Edit.Delta != 0;
    }
    if (!bChangeMade)
    {
        return;
    }

    const auto AdjustLocation = [FirstLine, &Edits](const FTextLocation& Original)
    {
        const int32 Index = Original.GetLineIndex() - FirstLine;
        if (!Edits.IsValidIndex(Index) || Original.GetOffset() <= Edits[Index].Offset)
        {
            return Original;
        }
        const FIndentationEdit& Edit = Edits[Index];
        return FTextLocation(Original.GetLineIndex(), FMath::Max(Edit.Offset, Original.GetOffset() + Edit.Delta));
    };

    // Edit only indentation, in one transaction that also records the original selection.
    const SMultiLineEditableText::FScopedEditableTextTransaction Transaction(TextWidget);
    const FString Indent = FString::ChrN(IndentWidth, TEXT(' '));
    for (int32 Index = 0; Index < Edits.Num(); ++Index)
    {
        const FIndentationEdit& Edit = Edits[Index];
        const FTextLocation Location(FirstLine + Index, Edit.Offset);
        if (Edit.Delta > 0)
        {
            Layout.InsertAt(Location, Edit.bTab ? FString(TEXT("\t")) : Indent);
        }
        else if (Edit.Delta < 0)
        {
            Layout.RemoveAt(Location, -Edit.Delta);
        }
    }
    Layout.UpdateIfNeeded();
    if (bHasSelection && !Layout.IsEmpty())
    {
        TextWidget->SelectText(AdjustLocation(Selection.LocationA), AdjustLocation(Selection.LocationB));
    }
    else
    {
        TextWidget->GoTo(AdjustLocation(Cursor));
    }
}

bool TryTextOffset(const FString& Text, const FTextLocation& Location, int32& Offset)
{
    FStringView LineText;
    int32 LineStart = 0;
    const int32 Column = Location.GetOffset();
    if (!FindLine(Text, Location.GetLineIndex(), LineText, &LineStart) || Column < 0 || Column > LineText.Len())
    {
        return false;
    }
    Offset = LineStart + Column;
    return true;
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

int32 FindGeneratedIncludeLine(const FString& Text, const FString& Path)
{
    const FString GeneratedName = FPaths::GetBaseFilename(Path) + TEXT(".generated.h");
    TArray<FTextRange> Lines;
    FTextRange::CalculateLineRangesFromString(Text, Lines);
    bool bInBlockComment = false;
    for (int32 Index = 0; Index < Lines.Num(); ++Index)
    {
        const FTextRange& Range = Lines[Index];
        FStringView Line = FStringView(Text).Mid(Range.BeginIndex, Range.Len()).TrimStart();
        while (bInBlockComment || Line.StartsWith(TEXT("/*")))
        {
            const int32 End = Line.Find(TEXT("*/"), bInBlockComment ? 0 : 2);
            bInBlockComment = End == INDEX_NONE;
            if (bInBlockComment)
            {
                break;
            }
            Line = Line.Mid(End + 2).TrimStart();
        }
        if (bInBlockComment || Line.IsEmpty() || Line.StartsWith(TEXT("//")))
        {
            continue;
        }
        if (!Line.StartsWith(TEXT("#")))
        {
            break;
        }
        const FStringView Directive = Line.Mid(1).TrimStart();
        if (Directive.StartsWith(TEXT("include")))
        {
            const FStringView Argument = Directive.Mid(7).TrimStart();
            int32 End = 0;
            if (Argument.Len() > 1 && (Argument[0] == TEXT('"') || Argument[0] == TEXT('<'))
                && Argument.Mid(1).FindChar(Argument[0] == TEXT('"') ? TEXT('"') : TEXT('>'), End)
                && FPaths::GetCleanFilename(FString(Argument.Mid(1, End))).Equals(GeneratedName, ESearchCase::IgnoreCase))
            {
                return Index;
            }
        }
    }
    return INDEX_NONE;
}

struct FCompletionEdit
{
    FTextLocation Start;
    FTextLocation End;
    FString Text;
    int32 BeginOffset = 0;
    int32 EndOffset = 0;
};

bool SetEditOffsets(const FString& Source, FCompletionEdit& Edit)
{
    Edit.Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
    Edit.Text.ReplaceInline(TEXT("\r"), TEXT("\n"));
    return TryTextOffset(Source, Edit.Start, Edit.BeginOffset)
        && TryTextOffset(Source, Edit.End, Edit.EndOffset) && Edit.BeginOffset <= Edit.EndOffset;
}

FTextLocation LocationFromOffset(const FString& Text, int32 Offset)
{
    int32 Line = 0;
    int32 Start = 0;
    for (int32 Index = 0; Index < Offset; ++Index)
    {
        if (Text[Index] == TEXT('\n'))
        {
            ++Line;
            Start = Index + 1;
        }
    }
    return FTextLocation(Line, Offset - Start);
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

namespace
{
// A notebook can create hundreds of widgets. No process is launched until
// focus enters an editable fragment. Only the focused document is bound to
// this client. Ordinary file tabs keep their own unsaved-document history.
struct FFragmentSession
{
    FCliceClient Client;
    TWeakPtr<SCppEditor> Active;

    static TSharedRef<FFragmentSession> Find(const FString& Workspace, const FString& Executable)
    {
        check(IsInGameThread());
        static TMap<FString, TWeakPtr<FFragmentSession>> Sessions;
        const FString Key = DocumentKey(Workspace) + TEXT("\n") + DocumentKey(Executable);
        if (auto Live = Sessions.FindRef(Key).Pin()) return Live.ToSharedRef();
        for (auto It = Sessions.CreateIterator(); It; ++It)
            if (!It.Value().IsValid()) It.RemoveCurrent();
        auto Created = MakeShared<FFragmentSession>();
        Sessions.Add(Key, Created);
        return Created;
    }
};
}

struct SCppEditor::FState
{
    TSharedPtr<FCppEditorFragment> Fragment;
    TSharedPtr<FFragmentSession> Session;
    TSharedPtr<SMenuAnchor> CompletionAnchor;
    TSharedPtr<SBox> CompletionBox;
    bool bActive = false;
    FString Suffix;
    int32 LastVisibleLine = MAX_int32;
    FCliceClient& Service() { return bActive ? Session->Client : Client; }
    int32 FirstLabel() const { return Fragment ? 0 : HiddenLines; }
    bool IsVisibleLine(int32 Line) const { return Line >= HiddenLines && Line <= LastVisibleLine; }

    FString VisibleText() const
    {
        const FString& All = Document.GetText();
        return All.Mid(Prefix.Len(), FMath::Max(0, All.Len() - Prefix.Len() - Suffix.Len()));
    }
    void CountLines(const FString& Visible)
    {
        if (!Fragment) return;
        LastVisibleLine = HiddenLines;
        for (const TCHAR C : Visible) if (C == '\n') ++LastVisibleLine;
    }

    TSharedPtr<FCppEditorHost> Host;
    // LSP, retained drafts and navigation history use the whole file. Only the
    // Slate text widget and its decorations use positions relative to the body.
    FString LanguageServer;
    FString Workspace;
    bool bInitialBuffer = true;
    FString Prefix;
    int32 HiddenLines = 0;

    void SetPrefix(FString Text)
    {
        if (Prefix.Equals(Text, ESearchCase::CaseSensitive)) return;
        Prefix = MoveTemp(Text);
        HiddenLines = 0;
        for (TCHAR C : Prefix) if (C == TEXT('\n')) ++HiddenLines;
        if (Viewport) Viewport->SetFirstLine(FirstLabel());
    }

    FTextLocation ToDocument(const FTextLocation& Position) const
    {
        return FTextLocation(Position.GetLineIndex() + HiddenLines, Position.GetOffset());
    }

    FTextLocation ToView(const FTextLocation& Position) const
    {
        return FTextLocation(FMath::Max(0, Position.GetLineIndex() - HiddenLines), Position.GetOffset());
    }

    FCppEditorDocument Document;
    TMap<FString, FRetainedDocument> RetainedDocuments;
    TMap<FString, TSharedPtr<FCppEditHistory>> Histories;
    TArray<FString> RecentKeys;
    TSharedPtr<FCppEditHistory> HistoryFor(const FString& Path)
    {
        if (Path.IsEmpty()) return nullptr;
        const FString Key = DocumentKey(Path);
        RecentKeys.Remove(Key);
        RecentKeys.Add(Key);
        if (RecentKeys.Num() > 12)
        {
            Histories.Remove(RecentKeys[0]);
            RecentKeys.RemoveAt(0);
        }
        auto& History = Histories.FindOrAdd(Key);
        if (!History) History = MakeShared<FCppEditHistory>();
        return History;
    }
    FCliceClient Client;
    TSharedPtr<FCppSyntaxMarshaller> SyntaxMarshaller;
    TSharedPtr<FCppEditorViewportLayout> ViewLayout;
    TSharedPtr<SBox> FindSlot;
    TSharedPtr<SCppFindBar> FindBar;
    TSharedPtr<SCppEditorViewport> Viewport;
    TArray<TSharedPtr<FCliceDiagnostic>> Diagnostics;
    TArray<TSharedPtr<FCliceCompletion>> Completions;
    // Owned by this editor, independent of documents and shared clice sessions.
    TArray<FCppCompletionEntry> Vocabulary;
    bool bVocabularySet = false;

    void ReplaceVocabulary(TConstArrayView<FCppCompletionEntry> Entries)
    {
        bVocabularySet = true;
        Vocabulary.Reset(Entries.Num());
        TSet<FCompletionSpelling> Seen;
        Seen.Reserve(Entries.Num());
        for (const auto& Entry : Entries)
        {
            if (Entry.Name.IsEmpty()) continue;
            bool bDuplicate = false;
            Seen.Add(FCompletionSpelling{Entry.Name, Entry.Parameters, Entry.Kind}, &bDuplicate);
            if (!bDuplicate) Vocabulary.Add(Entry);
        }
    }

    const TArray<FCppCompletionEntry>& GetVocabulary(const SMultiLineEditableText& Input)
    {
        if (!bVocabularySet)
        {
            if (auto Hints = Input.GetMetaData<FCppCompletionHintsV1>())
            {
                for (const auto& Hint : Hints->Entries) Vocabulary.Add(ImportLegacyHint(Hint));
                bVocabularySet = true;
            }
        }
        return Vocabulary;
    }

    TArray<FCliceCompletion> HostHints;
    bool bTypeArgument = false;
    bool bUserPickedCompletion = false;
    int32 GatherHints(SMultiLineEditableText& Input)
    {
        FString Line;
        Input.GetCurrentTextLine(Line);
        const FStringView Before = FStringView(Line).Left(Input.GetCursorLocation().GetOffset());
        int32 Start = Before.Len();
        while (Start > 0 && (FChar::IsAlnum(Before[Start-1]) || Before[Start-1] == '_')) --Start;
        HostHints.Reset();
        CollectHostHints(GetVocabulary(Input), Input, *SyntaxMarshaller, Before, Start, HostHints, bTypeArgument);
        return Before.Len() - Start;
    }
    TOptional<FTextLocation> CompletionLocation;
    TOptional<FAutomaticCompletion> AutomaticCompletion;
    bool bExplicitCompletion = false;
    int32 PrefixLength = 0;
    TSharedPtr<SBox> SignatureBox;
    TOptional<FTextLocation> SignatureCaret;
    TOptional<double> SignatureDue;
    bool bHasSignature = false;
    TOptional<FTextLocation> NavigationLocation;
    TOptional<FTextLocation> DeferredDefinition;
    TArray<FNavigationPoint> BackHistory;
    TArray<FNavigationPoint> ForwardHistory;
    TOptional<double> PendingChangeTime;
    bool bSendingDocumentChange = false;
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
    if (State->Fragment)
    {
        ReleaseFragment(true);
        return;
    }
    UnbindLanguageService();
    State->Client.Stop();
}

void SCppEditor::BindLanguageService()
{
    State->Service().OnStatus.BindSP(this, &SCppEditor::OnServerStatus);
    State->Service().OnDiagnostics.BindSP(this, &SCppEditor::OnDiagnostics);
    State->Service().OnCompletions.BindSP(this, &SCppEditor::OnCompletions);
    State->Service().OnSignatureHelp.BindSP(this, &SCppEditor::OnSignature);
    State->Service().OnSemanticTokens.BindSP(this, &SCppEditor::OnSemanticTokens);
    State->Service().OnDefinitions.BindSP(this, &SCppEditor::OnDefinitions);
    State->Service().OnDocumentLinks.BindSP(this, &SCppEditor::OnDocumentLinks);
}

void SCppEditor::UnbindLanguageService()
{
    State->Service().OnStatus.Unbind();
    State->Service().OnDiagnostics.Unbind();
    State->Service().OnCompletions.Unbind();
    State->Service().OnSignatureHelp.Unbind();
    State->Service().OnSemanticTokens.Unbind();
    State->Service().OnDefinitions.Unbind();
    State->Service().OnDocumentLinks.Unbind();
}

bool SCppEditor::IsReadOnly() const
{
    return !HasDocument() || (State->Fragment && State->Fragment->IsReadOnly.IsBound()
        && State->Fragment->IsReadOnly.Execute());
}

void SCppEditor::ReleaseFragment(bool bDestroying)
{
    if (!State->bActive) return;
    if (State->ServerTimer)
    {
        UnRegisterActiveTimer(State->ServerTimer.ToSharedRef());
        State->ServerTimer.Reset();
    }
    UnbindLanguageService();
    State->Service().CloseDocument();
    State->Session->Active.Reset();
    State->bActive = false;
    if (bDestroying) return;
    // Keep inactive cells proportional to their own text even after visiting
    // every cell of a long Notebook.
    const FString Visible = State->VisibleText();
    State->SetPrefix(FString());
    State->Suffix.Empty();
    State->CountLines(Visible);
    State->Document.SetHostBuffer(State->Document.GetPath(), Visible, Visible);
    State->PendingChangeTime.Reset();
    State->NavigationLocation.Reset();
    State->ServerMessage = LOCTEXT("DeferredService", "Focus to start clice");
    ClearCompletions();
    ClearSignature();
    ClearDiagnostics();
    OnSemanticTokens({});
}

void SCppEditor::RefreshFragmentContext()
{
    FString Before, After;
    State->Fragment->BuildContext.ExecuteIfBound(Before, After);
    Before.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
    Before.ReplaceInline(TEXT("\r"), TEXT("\n"));
    After.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
    After.ReplaceInline(TEXT("\r"), TEXT("\n"));
    if (!Before.IsEmpty() && !Before.EndsWith(TEXT("\n"))) Before.AppendChar('\n');
    if (!After.IsEmpty() && !After.StartsWith(TEXT("\n"))) After = TEXT("\n") + After;
    State->SetPrefix(MoveTemp(Before));
    State->Suffix = MoveTemp(After);
}

void SCppEditor::ActivateFragment(bool bFocus)
{
    if (!State->Session || !HasDocument() || (bFocus && IsReadOnly())) return;
    if (State->bActive && State->Service().IsRunning())
    {
        // Re-entering the same cell after an external edit can change earlier
        // cells or include directives without changing the visible text.
        if (bFocus)
        {
            const FString Text = CodeText->GetText().ToString();
            RefreshFragmentContext();
            State->CountLines(Text);
            State->Document.SetText(State->Prefix + Text + State->Suffix);
            State->Service().ChangeDocument(State->Document.GetText());
        }
        return;
    }
    if (auto Previous = State->Session->Active.Pin()) Previous->ReleaseFragment();
    State->Session->Active = SharedThis(this);
    State->bActive = true;
    BindLanguageService();
    const FString Text = CodeText->GetText().ToString();
    RefreshFragmentContext();
    State->CountLines(Text);
    State->Document.SetText(State->Prefix + Text + State->Suffix);
    State->PendingChangeTime.Reset();
    State->Service().OpenDocument(State->Document.GetPath(), State->Document.GetText());
    if (!State->Service().IsRunning())
    {
        OnConnectClicked();
    }
    else
    {
        State->ServerMessage = State->Service().IsReady() ? LOCTEXT("SharedReady", "clice ready") : LOCTEXT("SharedStarting", "Starting clice");
        State->ServerTimer = RegisterActiveTimer(PollPeriodSeconds,
            FWidgetActiveTimerDelegate::CreateSP(this, &SCppEditor::TickLanguageServer));
    }
}

void SCppEditor::Construct(const FArguments& InArgs)
{
    auto Vocabulary = MakeShared<FCppCompletionVocabularyV1>();
    Vocabulary->Replace.BindSPLambda(this, [this](TConstArrayView<FCppCompletionEntry> Entries)
    {
        ClearCompletions();
        State->ReplaceVocabulary(Entries);
    });
    AddMetadata(Vocabulary);
    State->Host = InArgs._Host;
    State->Fragment = InArgs._Fragment;
    check(!State->Fragment || State->Host);
    State->Workspace = InArgs._WorkspaceRoot;
    State->LanguageServer = FCliceClient::ResolveExecutable(InArgs._CliceExecutable);
    if (!State->Fragment) BindLanguageService();
    else if (!State->LanguageServer.IsEmpty())
    {
        State->Session = FFragmentSession::Find(InArgs._WorkspaceRoot, State->LanguageServer);
        State->ServerMessage = LOCTEXT("DeferredService", "Focus to start clice");
    }

    ChildSlot
    [
        SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight()
        [
            SNew(SBox)
            .Visibility(State->Host ? EVisibility::Collapsed : EVisibility::Visible)
            [
                State->Host ? SNullWidget::NullWidget : BuildToolbar(InArgs)
            ]
        ]
        + SVerticalBox::Slot().AutoHeight()
        [
            SAssignNew(State->FindSlot, SBox)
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
            .Visibility((State->Fragment && State->Fragment->bCompact) || (State->Host && State->LanguageServer.IsEmpty()) ? EVisibility::Collapsed : EVisibility::Visible)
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

    if (!State->Host && !InArgs._InitialFile.IsEmpty())
    {
        OpenFile(InArgs._InitialFile);
    }
    if (!State->Fragment && !State->LanguageServer.IsEmpty())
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
                .Text(FText::AsCultureInvariant(State->LanguageServer))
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
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
            [
                SNew(SComboButton)
                .ButtonContent()[SNew(STextBlock).Text(LOCTEXT("HighlightSettings", "Highlighting"))]
                .OnGetMenuContent_Lambda([]
                {
                    return SNew(SBox).WidthOverride(460.f).HeightOverride(490.f)[MakeCppHighlightSettingsPanel()];
                })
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
    Marshaller->EnableIncrementalUpdates();
    State->SyntaxMarshaller = Marshaller;
    State->ViewLayout = ViewLayout;

    TSharedRef<SCppCodeText> Text = SNew(SCppCodeText)
        .TextStyle(&FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>("MonospacedText"))
        .Marshaller(Marshaller)
        .CreateSlateTextLayout(ViewLayout->CreateFactory())
        .Justification(ETextJustify::InvariantLeft)
        .HintText(State->Fragment ? FText::GetEmpty() : LOCTEXT("SourceHint", "Open a source file to edit"))
        .IsReadOnly(this, &SCppEditor::IsReadOnly)
        .HScrollBar(HorizontalBar)
        .VScrollBar(VerticalBar)
        .Margin(FMargin(4.f))
        .ClearKeyboardFocusOnCommit(false)
        .OnTextChanged(this, &SCppEditor::OnCodeChanged)
        .OnCursorMoved(this, &SCppEditor::OnCursorMoved)
        .OnKeyDownHandler(this, &SCppEditor::OnCodeKeyDown);
    if (State->Fragment) Text->OnActivated.BindSP(this, &SCppEditor::ActivateFragment, true);
    Text->OnTyped.BindSP(this, &SCppEditor::OnCharacterTyped);
    Text->OnControlClick.BindSP(this, &SCppEditor::OnCodeControlClick);
    Text->EditingLayout = ViewLayout->Get();
    Text->BindHistoryMenu();
    Text->Syntax = Marshaller;
    CppSyntax::FHighlightSettings::OnStylesChanged().AddSP(Text, &SCppCodeText::RefreshHighlighting);
    // An older host may have supplied its hints before the first keystroke.
    if (CodeText) State->GetVocabulary(*CodeText);
    CodeText = Text;
    auto LayoutInfo = MakeShared<FCppCompletionLayoutV1>();
    LayoutInfo->Layout = ViewLayout->Get();
    Text->AddMetadata(LayoutInfo);
    if (State->Host)
    {
        auto PrefixEdit = MakeShared<FCppCompletionPrefixEditV1>();
        PrefixEdit->Apply.BindSPLambda(this, [this](TFunctionRef<void()> Apply)
        {
            const bool bPending = State->AutomaticCompletion.IsSet() || State->CompletionLocation.IsSet();
            const bool bExplicit = State->AutomaticCompletion.IsSet() ?
                State->AutomaticCompletion->bExplicit : State->bExplicitCompletion;
            Apply();
            if (bPending && CanRequestCompletion() && CodeText->HasKeyboardFocus() && CodeText->GetSelectedText().IsEmpty())
                State->AutomaticCompletion = FAutomaticCompletion{CodeText->GetCursorLocation(), 0., {}, bExplicit};
        });
        Text->AddMetadata(PrefixEdit);
    }
    Text->OnDeactivated.BindSPLambda(this, [this] { ClearCompletions(); ClearSignature(); });
    const auto Viewport = SAssignNew(State->Viewport, SCppEditorViewport)
        .LayoutCapture(ViewLayout)
        .CodeText(Text);

    TSharedRef<SWidget> Input = Viewport;
    if (State->Fragment && State->Fragment->bCompact)
    {
        // A one-line cell cannot fit an overlay inside its own bounds. Let
        // Slate place the very same completion list in the window's popup
        // layer without resizing the cell or taking focus from its text.
        Input = SAssignNew(State->CompletionAnchor, SMenuAnchor)
            .Method(EPopupMethod::UseCurrentWindow)
            .UseApplicationMenuStack(false)
            .ShowMenuBackground(false)
            .MenuContent(SAssignNew(State->CompletionBox, SBox).WidthOverride(CppCompletionPopup::Width)[BuildCompletions()])
            [
                Viewport
            ];
    }
    else
    {
        TSharedPtr<SOverlay> Overlay;
        Input = SAssignNew(Overlay, SOverlay)
            + SOverlay::Slot()[Viewport]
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
                + SConstraintCanvas::Slot()
                .Alignment(FVector2D::ZeroVector)
                .Offset(TAttribute<FMargin>::CreateSP(this, &SCppEditor::GetSignaturePlacement))
                [
                    SAssignNew(State->SignatureBox, SBox)
                    .Visibility_Lambda([this] { return GetSignaturePlacement().Bottom > 0.f
                        ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
                ]
            ];
        CodeOverlay = Overlay;
    }

    TSharedRef<SWidget> Area = SNew(SBorder)
        .BorderImage(&CodeBackground)
        .Padding(3.f)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot().FillHeight(1.f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.f)[Input]
                + SHorizontalBox::Slot().AutoWidth()[VerticalBar]
            ]
            + SVerticalBox::Slot().AutoHeight()[HorizontalBar]
        ];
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
    auto Items = SAssignNew(CompletionList, SListView<TSharedPtr<FCliceCompletion>>)
        .ListItemsSource(&State->Completions)
        .SelectionMode(ESelectionMode::Single)
        .IsFocusable(false)
        .OnGenerateRow(this, &SCppEditor::GenerateCompletionRow);
    return SNew(SBox).Visibility(this, &SCppEditor::GetCompletionVisibility)
    [
        CppCompletionPopup::List(Items, TAttribute<FText>::CreateLambda([this]
        {
            return FText::AsCultureInvariant(FString::Printf(TEXT("%d / %d"), State->SelectedCompletion + 1, State->Completions.Num()));
        }), TAttribute<FText>::CreateLambda([this]
        {
            return State->bExplicitCompletion ? LOCTEXT("AcceptPicked", "Enter or Tab   Insert       Esc   Close")
                : LOCTEXT("AcceptAuto", "Tab   Insert       Esc   Close");
        }))
    ];
}

FMargin SCppEditor::GetCompletionPlacement() const
{
    if (!CodeOverlay || !CodeText || !State->CompletionLocation.IsSet() || State->Completions.IsEmpty()) return {};
    return CppCompletionPopup::Place(CodeOverlay->GetCachedGeometry(), *CodeText,
        State->CompletionLocation.GetValue(), State->PrefixLength, State->Completions.Num());
}

FMargin SCppEditor::GetSignaturePlacement() const
{
    if (!State->bHasSignature || !State->SignatureCaret.IsSet() || !State->Completions.IsEmpty() ||
        !CodeOverlay || !CodeText || !CodeText->HasKeyboardFocus()) return {};
    return CppCompletionPopup::Place(CodeOverlay->GetCachedGeometry(), *CodeText, State->SignatureCaret.GetValue(), 0, 0,
        State->SignatureBox->GetDesiredSize().X);
}

void SCppEditor::QueueSignature()
{
    if (!State->SignatureBox || !CanRequestCompletion()) return;
    State->SignatureCaret = CodeText->GetCursorLocation();
    State->SignatureDue = FPlatformTime::Seconds() + .07;
}

void SCppEditor::ClearSignature()
{
    State->SignatureDue.Reset();
    State->SignatureCaret.Reset();
    State->bHasSignature = false;
}

void SCppEditor::OnSignature(const FCliceSignatureHelp& Help)
{
    // A new position may already be waiting on the debounce timer.
    if (!State->SignatureBox || !State->SignatureCaret.IsSet() || State->SignatureDue.IsSet() ||
        !CodeText->HasKeyboardFocus() || !(State->SignatureCaret.GetValue() == CodeText->GetCursorLocation())) return;
    if (Help.Label.IsEmpty()) { ClearSignature(); return; }
    State->SignatureBox->SetContent(CppCompletionPopup::Signature(Help.Label, Help.Start, Help.End));
    State->bHasSignature = true;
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
    FPaths::CollapseRelativeDirectories(AbsolutePath);
    const FNavigationPoint Previous{ State->Document.GetPath(), State->ToDocument(CodeText->GetCursorLocation()) };
    const bool bDifferentFile = !FPaths::IsSamePath(Previous.Path, AbsolutePath);
    if (bDifferentFile && State->Host)
    {
        // A definition may live in another asset or in a read-only UE
        // header. Only the host may choose which document becomes editable.
        const bool bOpened = State->Host->OnNavigate.IsBound() &&
            State->Host->OnNavigate.Execute(AbsolutePath, Line, Column);
        UE_LOG(LogCppEditorNavigation, Verbose, TEXT("Host %s -> %s current=%s opened=%d history=%d"),
            *Previous.Path, *AbsolutePath, *State->Document.GetPath(), bOpened, bRecordHistory);
        if (bOpened && bRecordHistory && !Previous.Path.IsEmpty() &&
            FPaths::IsSamePath(State->Document.GetPath(), AbsolutePath))
        {
            PushNavigationPoint(State->BackHistory, Previous);
            State->ForwardHistory.Reset();
        }
        return bOpened;
    }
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
        // Only flush after the destination has loaded. A failed jump leaves the current edit pending.
        FlushChanges();
        const bool bKeepPreviousOpen = IsCurrentDocumentDirty();
        if (bKeepPreviousOpen)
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
        ShowDocument(bKeepPreviousOpen);
    }

    FStringView LineText;
    if (Line != INDEX_NONE)
    {
        const FTextLocation Location = FindLine(State->Document.GetText(), Line, LineText)
            ? FTextLocation(Line, FMath::Clamp(Column, 0, LineText.Len()))
            : FTextLocation();
        if (State->Fragment && !State->IsVisibleLine(Location.GetLineIndex()))
        {
            // The callback may replace this view. Do not touch the old cursor afterwards.
            return State->Fragment->OnContextLocation.IsBound() &&
                State->Fragment->OnContextLocation.Execute(Location.GetLineIndex(), Location.GetOffset());
        }
        if (Location.GetLineIndex() < State->HiddenLines && State->Host)
        {
            State->Host->ExpandIncludes.ExecuteIfBound();
        }
        CodeText->GoTo(State->ToView(Location));
        CodeText->ScrollTo(State->ToView(Location));
    }
    if (bRecordHistory && !Previous.Path.IsEmpty()
        && (bDifferentFile || !(Previous.Location == State->ToDocument(CodeText->GetCursorLocation()))))
    {
        PushNavigationPoint(State->BackHistory, Previous);
        State->ForwardHistory.Reset();
    }
    return true;
}

void SCppEditor::NavigateHistory(bool bForward)
{
    UE_LOG(LogCppEditorNavigation, Verbose, TEXT("Navigation history forward=%d available=%d/%d"),
        bForward, State->BackHistory.Num(), State->ForwardHistory.Num());
    TArray<FNavigationPoint>& From = bForward ? State->ForwardHistory : State->BackHistory;
    TArray<FNavigationPoint>& To = bForward ? State->BackHistory : State->ForwardHistory;
    const FNavigationPoint Previous{ State->Document.GetPath(), State->ToDocument(CodeText->GetCursorLocation()) };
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
    ClearSignature();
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
    if (State->Host)
    {
        return State->Host->OnSave.IsBound() && State->Host->OnSave.Execute();
    }
    FString Error;
    if (!State->Document.Save(Error))
    {
        State->DocumentMessage = FText::AsCultureInvariant(Error);
        return false;
    }

    FlushChanges();
    State->Service().DocumentSaved();
    State->DocumentMessage = LOCTEXT("Saved", "Saved");
    return true;
}

bool SCppEditor::HasUnsavedChanges() const
{
    if (State->Host && State->Host->HasUnsavedChanges.IsBound())
    {
        return State->Host->HasUnsavedChanges.Execute();
    }
    return IsCurrentDocumentDirty() || !State->RetainedDocuments.IsEmpty();
}

bool SCppEditor::IsCurrentDocumentDirty() const
{
    return State->Document.IsDirty();
}

bool SCppEditor::ConfirmClose()
{
    if (State->Host)
    {
        return !HasUnsavedChanges();
    }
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
        State->Service().DocumentSaved(It.Value().Document.GetPath());
        State->Service().CloseDocument(It.Value().Document.GetPath());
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
    const FString Workspace = ReadPath(State->Host ? State->Workspace : WorkspaceInput->GetText().ToString());
    return FPaths::ConvertRelativePathToFull(Workspace.IsEmpty() ? FPaths::ProjectDir() : Workspace);
}

void SCppEditor::ShowHostBuffer(const FString& AbsolutePath, const FString& Draft, const FString& Saved)
{
    check(State->Host);
    FlushChanges();
    if (State->Fragment)
    {
        // Avoid building the preceding cells for every inactive Notebook widget.
        if (State->bActive) RefreshFragmentContext();
        State->CountLines(Draft);
        State->Document.SetHostBuffer(AbsolutePath, State->Prefix + Draft + State->Suffix, State->Prefix + Saved + State->Suffix);
        ShowDocument();
        return;
    }
    // A diagnostic in the visible file should move the caret without
    // destroying the active text widget and its undo stack.
    FString Prefix = State->Host->HiddenPrefix.IsBound() ? State->Host->HiddenPrefix.Execute() : FString();
    if (!Draft.StartsWith(Prefix, ESearchCase::CaseSensitive)) Prefix.Reset();
    const bool bSameView = State->Prefix.Equals(Prefix, ESearchCase::CaseSensitive) && HasDocument() && !AbsolutePath.IsEmpty() &&
        FPaths::IsSamePath(AbsolutePath, State->Document.GetPath()) &&
        State->Document.GetText().Equals(Draft, ESearchCase::CaseSensitive);
    const bool bRetain = HasDocument() && IsCurrentDocumentDirty() &&
        !FPaths::IsSamePath(AbsolutePath, State->Document.GetPath());
    State->SetPrefix(MoveTemp(Prefix));
    State->Document.SetHostBuffer(AbsolutePath, Draft, Saved);
    if (!bSameView)
    {
        ShowDocument(bRetain);
    }
}

void SCppEditor::ForgetHostBuffer(const FString& AbsolutePath)
{
    check(State->Host);
    State->Histories.Remove(DocumentKey(AbsolutePath));
    State->RecentKeys.Remove(DocumentKey(AbsolutePath));
    State->Service().CloseDocument(AbsolutePath);
    if (HasDocument() && FPaths::IsSamePath(AbsolutePath, State->Document.GetPath()))
    {
        State->PendingChangeTime.Reset();
        State->SetPrefix({});
        State->Suffix.Reset();
        State->Document.SetHostBuffer(FString(), FString(), FString());
        ShowDocument();
    }
}

void SCppEditor::NotifyHostSaved(const FString& AbsolutePath)
{
    check(State->Host);
    const bool bCurrent = FPaths::IsSamePath(State->Document.GetPath(), AbsolutePath);
    if (bCurrent)
    {
        FlushChanges();
        const FString Saved = State->Document.GetText();
        State->Document.SetHostBuffer(AbsolutePath, Saved, Saved);
    }
    State->Service().DocumentSaved(AbsolutePath);
    if (!bCurrent)
    {
        State->Service().CloseDocument(AbsolutePath);
    }
}

bool SCppEditor::IsLanguageServerReady() const
{
    return State->Service().IsReady();
}

void SCppEditor::GoToDefinition()
{
    RequestDefinition(CodeText->GetCursorLocation());
}

void SCppEditor::ShowDocument(bool bKeepPreviousOpen)
{
    ClearCompletions();
    ClearSignature();
    ClearDiagnostics();
    State->PendingChangeTime.Reset();
    State->NavigationLocation.Reset();
    State->DocumentMessage = FText::GetEmpty();
    if (FileInput) FileInput->SetText(FText::AsCultureInvariant(State->Document.GetPath()));
    {
        TGuardValue<bool> Guard(State->bUpdatingText, true);
        const bool bHadCodeFocus = CodeText->HasKeyboardFocus();
        // Finish recording the outgoing visible buffer before replacing its input.
        StaticCastSharedPtr<SCppCodeText>(CodeText)->FlushComposition();
        if (State->FindBar)
        {
            State->FindSlot->SetContent(SNullWidget::NullWidget);
            State->FindBar.Reset();
        }
        if (!State->bInitialBuffer) CodeArea->SetContent(BuildCodeArea());
        State->bInitialBuffer = false;
        State->Viewport->SetFirstLine(State->FirstLabel());
        const FString Visible = State->VisibleText();
        CodeText->SetText(FText::AsCultureInvariant(Visible));
        const auto Input = StaticCastSharedPtr<SCppCodeText>(CodeText);
        Input->History = State->HistoryFor(State->Document.GetPath());
        if (Input->History) Input->History->Attach(Visible);
        CodeText->GoTo(FTextLocation());
        if (bHadCodeFocus)
        {
            FocusCode();
        }
    }
    if (State->Fragment && !State->bActive) return;
    if (HasDocument())
    {
        State->Service().OpenDocument(State->Document.GetPath(), State->Document.GetText(), bKeepPreviousOpen);
    }
    else
    {
        State->Service().CloseDocument();
    }
}

void SCppEditor::OnCodeChanged(const FText& Text)
{
    if (State->bUpdatingText || !HasDocument())
    {
        return;
    }

    if (const auto Layout = State->ViewLayout->Get())
    {
        State->SyntaxMarshaller->RefreshStyles(Text.ToString(), *Layout);
    }
    if (State->Host)
    {
        State->Host->OnTextChanged.ExecuteIfBound(Text);
        if (State->Host->HiddenPrefix.IsBound())
        {
            State->SetPrefix(State->Host->HiddenPrefix.Execute());
        }
    }
    State->CountLines(Text.ToString());
    State->Document.SetText(State->Prefix + Text.ToString() + State->Suffix);
    const auto Input = StaticCastSharedPtr<SCppCodeText>(CodeText);
    if (Input && Input->History) Input->RecordEdit(State->VisibleText());
    State->DocumentMessage = FText::GetEmpty();
    State->NavigationLocation.Reset();
    ClearCompletions();
    if (!CodeText || !StaticCastSharedPtr<SCppCodeText>(CodeText)->bTyping) ClearSignature();
    ClearDiagnostics();
    if (!State->Fragment || State->bActive)
        State->PendingChangeTime = FPlatformTime::Seconds() + CppSyntax::FHighlightSettings::Get().SyncDelayMs / 1000.0;
}

void SCppEditor::OnCursorMoved(const FTextLocation& Location)
{
    if (State->SignatureCaret.IsSet() && !(State->SignatureCaret.GetValue() == Location) &&
        (!CodeText || !StaticCastSharedPtr<SCppCodeText>(CodeText)->bTyping)) ClearSignature();
    if (State->DeferredDefinition.IsSet() && !(State->DeferredDefinition.GetValue() == Location))
    {
        State->DeferredDefinition.Reset();
        State->DocumentMessage = FText::GetEmpty();
    }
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
        // ChangeDocument invalidates its old response synchronously. The editor remaps its
        // rendered spans locally until an authoritative result arrives for the new version.
        TGuardValue<bool> Guard(State->bSendingDocumentChange, true);
        State->Service().ChangeDocument(State->Document.GetText());
    }
}

EActiveTimerReturnType SCppEditor::TickLanguageServer(double, float)
{
    const double Now = FPlatformTime::Seconds();
    if (State->PendingChangeTime.IsSet() && (!State->Service().IsReady() || Now >= State->PendingChangeTime.GetValue()))
    {
        FlushChanges();
    }
    State->Service().Tick();
    if (State->Service().IsRunning())
    {
        if (State->Service().IsReady() && State->DeferredDefinition.IsSet())
        {
            const FTextLocation Location = State->DeferredDefinition.GetValue();
            State->DeferredDefinition.Reset();
            RequestDefinition(Location);
        }
        if (State->Service().IsReady() && State->AutomaticCompletion.IsSet() && Now >= State->AutomaticCompletion->Due)
        {
            const FAutomaticCompletion Pending = MoveTemp(State->AutomaticCompletion.GetValue());
            State->AutomaticCompletion.Reset();
            if (CodeText->HasKeyboardFocus() && CodeText->GetCursorLocation() == Pending.Location)
            {
                const ECliceCompletionTrigger Trigger = Pending.TriggerCharacter.IsEmpty()
                    ? ECliceCompletionTrigger::Invoked : ECliceCompletionTrigger::TriggerCharacter;
                RequestCompletion(Trigger, Pending.TriggerCharacter, Pending.bExplicit);
            }
        }
        if (State->SignatureDue.IsSet() && Now >= State->SignatureDue.GetValue() && State->SignatureCaret.IsSet())
        {
            State->SignatureDue.Reset();
            const auto At = State->SignatureCaret.GetValue();
            FlushChanges();
            if (!CodeText->HasKeyboardFocus() || !(CodeText->GetCursorLocation() == At) ||
                !State->Service().RequestSignatureHelp(At.GetLineIndex() + State->HiddenLines, At.GetOffset()))
                ClearSignature();
        }
        return EActiveTimerReturnType::Continue;
    }

    ClearCompletions();
    ClearSignature();
    ClearDiagnostics();
    State->NavigationLocation.Reset();
    OnSemanticTokens({});
    State->ServerTimer.Reset();
    return EActiveTimerReturnType::Stop;
}

FReply SCppEditor::OnConnectClicked()
{
    const FString Executable = ReadPath(State->Host ? State->LanguageServer : ExecutableInput->GetText().ToString());
    if (Executable.IsEmpty())
    {
        State->ServerMessage = LOCTEXT("MissingConnectionPaths", "Enter the workspace and clice executable paths.");
        return FReply::Handled();
    }

    const FString Workspace = GetWorkspacePath();
    ClearCompletions();
    ClearSignature();
    ClearDiagnostics();
    State->NavigationLocation.Reset();
    OnSemanticTokens({});
    FlushChanges();
    if (State->Service().Start(FPaths::ConvertRelativePathToFull(Workspace, Executable), Workspace)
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
    ClearSignature();
    ClearDiagnostics();
    State->NavigationLocation.Reset();
    OnSemanticTokens({});
    FlushChanges();
    State->Service().Stop();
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
        State->Histories.Remove(DocumentKey(State->Document.GetPath()));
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
    if (!State->Host && Event.IsControlDown() && !Event.IsAltDown() && !Event.IsRepeat() && Key == EKeys::P)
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

FReply SCppEditor::OnCodeKeyDown(const FGeometry& Geometry, const FKeyEvent& Event)
{
    if (State->Host && State->Host->OnKeyDown.IsBound())
    {
        FReply Reply = State->Host->OnKeyDown.Execute(Geometry, Event);
        if (Reply.IsEventHandled())
        {
            return Reply;
        }
    }
    const FKey Key = Event.GetKey();
    const auto Input = StaticCastSharedPtr<SCppCodeText>(CodeText);
    const bool bHistoryKey = !Event.IsCommandDown() &&
        ((Event.IsControlDown() && !Event.IsAltDown() && (Key == EKeys::Z || Key == EKeys::Y)) ||
         (Event.IsAltDown() && !Event.IsControlDown() && Key == EKeys::BackSpace));
    if (bHistoryKey && !IsReadOnly() && Input->History)
    {
        Input->MoveHistory(Key == EKeys::Y || Event.IsShiftDown());
        return FReply::Handled();
    }
    if (Event.IsControlDown() && Key == EKeys::S)
    {
        // Asset toolkits own Ctrl+S. Do not swallow it or write a virtual .cpp file.
        if (State->Fragment && !State->Host->OnSave.IsBound()) return FReply::Unhandled();
        return OnSaveClicked();
    }
    if (Event.IsControlDown() && Key == EKeys::SpaceBar)
    {
        ActivateFragment();
        if (State->bActive && !IsReadOnly() && State->Service().IsRunning() && !State->Service().IsReady())
        {
            ClearCompletions();
            State->AutomaticCompletion = FAutomaticCompletion{CodeText->GetCursorLocation(), 0., {}, true};
        }
        else RequestCompletion(ECliceCompletionTrigger::Invoked, FString());
        return FReply::Handled();
    }
    if (Event.IsControlDown() && !Event.IsShiftDown() && !Event.IsAltDown() && HasDocument() &&
        (Key == EKeys::F || Key == EKeys::H || Key == EKeys::G))
    {
        if (!State->FindBar)
        {
            const auto Layout = State->ViewLayout->Get();
            if (!Layout) return FReply::Unhandled();
            State->FindSlot->SetContent(SAssignNew(State->FindBar, SCppFindBar, CodeText.ToSharedRef(), Layout.ToSharedRef()));
        }
        ClearCompletions();
        ClearSignature();
        return State->FindBar->Open(Key);
    }
    if (Key == EKeys::F8 && !Event.IsControlDown() && !Event.IsAltDown() && !State->Diagnostics.IsEmpty())
    {
        const auto At = State->ToDocument(CodeText->GetCursorLocation());
        const bool bPrev = Event.IsShiftDown();
        TSharedPtr<FCliceDiagnostic> Closest, Wrap;
        const auto Earlier = [](const auto& A, const auto& B)
        {
            return A->Line < B->Line || (A->Line == B->Line && A->Character < B->Character);
        };
        for (const auto& D : State->Diagnostics)
        {
            if (!Wrap || (bPrev ? Earlier(Wrap, D) : Earlier(D, Wrap))) Wrap = D;
            const int32 Delta = D->Line == At.GetLineIndex() ? D->Character - At.GetOffset() : D->Line - At.GetLineIndex();
            if ((bPrev ? Delta < 0 : Delta > 0) && (!Closest || (bPrev ? Earlier(Closest,D) : Earlier(D,Closest)))) Closest = D;
        }
        return JumpToDiagnostic(Closest ? Closest : Wrap);
    }
    if (Key == EKeys::F12 && !Event.IsShiftDown() && !Event.IsControlDown() && !Event.IsAltDown())
    {
        GoToDefinition();
        return FReply::Handled();
    }
    if (Key == EKeys::Escape && (State->CompletionLocation.IsSet() || State->AutomaticCompletion.IsSet() || State->SignatureCaret.IsSet()))
    {
        ClearCompletions();
        ClearSignature();
        return FReply::Handled();
    }
    if (Key == EKeys::Escape && State->FindBar && State->FindBar->GetVisibility().IsVisible())
        return State->FindBar->Close();
    if (!Event.IsShiftDown() && !Event.IsControlDown() && !Event.IsAltDown() && !Event.IsCommandDown() &&
        GetCompletionVisibility() == EVisibility::Visible)
    {
        if (Key == EKeys::Up || Key == EKeys::Down || Key == EKeys::PageUp || Key == EKeys::PageDown)
        {
            State->bUserPickedCompletion = true;
            State->bExplicitCompletion = true;
            const int32 Step = Key == EKeys::PageUp || Key == EKeys::PageDown ? CppCompletionPopup::VisibleRows : 1;
            State->SelectedCompletion = FMath::Clamp(State->SelectedCompletion + (Key == EKeys::Up || Key == EKeys::PageUp ? -Step : Step),
                0, State->Completions.Num() - 1);
            const TSharedPtr<FCliceCompletion>& Item = State->Completions[State->SelectedCompletion];
            CompletionList->SetSelection(Item, ESelectInfo::Direct);
            CompletionList->RequestScrollIntoView(Item);
            return FReply::Handled();
        }
        if ((Key == EKeys::Enter && State->bExplicitCompletion) || Key == EKeys::Tab)
        {
            return ApplyCompletion(State->Completions[State->SelectedCompletion]);
        }
    }
    if (Key == EKeys::Tab && !Event.IsControlDown() && !Event.IsAltDown() && !IsReadOnly())
    {
        ClearCompletions();
        if (const TSharedPtr<FSlateTextLayout> Layout = State->ViewLayout->Get())
        {
            ChangeIndentation(CodeText, *Layout, Event.IsShiftDown());
        }
        return FReply::Handled();
    }
    if (Input->CanEdit())
    {
        const auto Layout = State->ViewLayout->Get();
        if (Layout && Input->Commands.Key(Input.ToSharedRef(), Event, *Layout, *State->SyntaxMarshaller))
            return FReply::Handled();
    }
    return FReply::Unhandled();
}

FReply SCppEditor::OnCodeControlClick(const FGeometry& Geometry, const FPointerEvent& Event)
{
    if (!HasDocument() || !State->Service().IsReady())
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

void SCppEditor::RequestDefinition(const FTextLocation& ViewLocation)
{
    ActivateFragment();
    const FTextLocation Location = State->ToDocument(ViewLocation);
    ClearCompletions();
    State->NavigationLocation.Reset();
    State->bWaitingForDocumentLink = false;
    // An explicit query may itself start the lazy client. Keep that first
    // action until the handshake completes, unless the user edits or moves.
    if (State->bActive && !State->Service().IsReady() && State->Service().IsRunning())
    {
        State->DeferredDefinition = ViewLocation;
        State->DocumentMessage = LOCTEXT("StartingDefinition", "Waiting for clice to find definition…");
        return;
    }
    if (!HasDocument() || !State->Service().IsReady())
    {
        State->DocumentMessage = LOCTEXT("DefinitionUnavailable", "Connect clice to go to a definition.");
        return;
    }
    FlushChanges();
    if (State->Service().RequestDefinition(Location.GetLineIndex(), Location.GetOffset()))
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
    if (IsIncludeLine(State->Document.GetText(), Location.GetLineIndex()) && State->Service().RequestDocumentLinks())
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
        if (State->Fragment && !State->IsVisibleLine(Diagnostic.Line)) continue;
        State->Diagnostics.Add(MakeShared<FCliceDiagnostic>(Diagnostic));
    }
    TArray<FCliceDiagnostic> Visible;
    for (auto Diagnostic : Diagnostics)
    {
        if (!State->IsVisibleLine(Diagnostic.Line)) continue;
        Diagnostic.Line -= State->HiddenLines;
        Diagnostic.EndLine -= State->HiddenLines;
        Visible.Add(MoveTemp(Diagnostic));
    }
    State->Viewport->SetDiagnostics(Visible);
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
    if (State->bSendingDocumentChange ||
        (State->PendingChangeTime.IsSet() && State->Service().IsRunning()) || !State->SyntaxMarshaller)
    {
        return;
    }
    TArray<FCliceSemanticToken> Visible;
    if (State->HiddenLines || State->Fragment)
    {
        Visible.Reserve(Tokens.Num());
        for (const auto& Token : Tokens)
        {
            if (!State->IsVisibleLine(Token.Line)) continue;
            Visible.Add_GetRef(Token).Line -= State->HiddenLines;
        }
    }
    const bool bChanged = State->HiddenLines || State->Fragment
        ? State->SyntaxMarshaller->SetSemanticTokens(Visible, State->VisibleText())
        : State->SyntaxMarshaller->SetSemanticTokens(Tokens, State->Document.GetText());
    if (bChanged)
    {
        if (const auto Layout = State->ViewLayout->Get())
        {
            State->SyntaxMarshaller->RefreshStyles(CodeText->GetText().ToString(), *Layout);
            CodeText->Invalidate(EInvalidateWidgetReason::Layout);
        }
        static_cast<ISlateEditableTextWidget&>(*CodeText).EnsureActiveTick();
    }
}

bool SCppEditor::CanRequestCompletion() const
{
    return !IsReadOnly() && State->Service().IsReady();
}

void SCppEditor::OnCharacterTyped(TCHAR Character)
{
    if (!State->PendingChangeTime.IsSet() || !CanRequestCompletion() || State->bUpdatingText)
    {
        return;
    }
    if (Character == '(' || Character == ',' || Character == ')')
    {
        // A closing parenthesis may return us to an enclosing call.
        ClearSignature();
        QueueSignature();
        return;
    }
    if (State->SignatureCaret.IsSet())
    {
        if (Character == ';' || Character == '}') ClearSignature();
        else if (Character == '\b' || !State->bHasSignature) QueueSignature();
        else State->SignatureCaret = CodeText->GetCursorLocation();
    }
    FString TriggerCharacter = FString::Chr(Character);
    if (Character == TEXT('\b'))
    {
        const FTextLocation Location = State->ToDocument(CodeText->GetCursorLocation());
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
    else if (!State->Service().IsCompletionTriggerCharacter(TriggerCharacter))
    {
        if (!FChar::IsAlnum(Character) && Character != TEXT('_'))
        {
            return;
        }
        TriggerCharacter.Reset();
    }
    else if (Character == TEXT(' '))
    {
        if (!IsIncludeLine(State->Document.GetText(), State->ToDocument(CodeText->GetCursorLocation()).GetLineIndex()))
        {
            return;
        }
    }
    // The host already knows these spellings. Tab must work on the same
    // frame as the last character, even during the server debounce.
    if (TriggerCharacter.IsEmpty() && CodeText->HasKeyboardFocus() &&
        !State->GetVocabulary(*CodeText).IsEmpty() && CodeText->GetSelectedText().IsEmpty())
    {
        State->PrefixLength = State->GatherHints(*CodeText);
        if (!State->HostHints.IsEmpty())
        {
            State->CompletionLocation = CodeText->GetCursorLocation();
            State->bExplicitCompletion = false;
            OnCompletions({});
        }
    }
    const bool bMemberAccess = Character == '.' || Character == '>' || Character == ':';
    State->AutomaticCompletion = FAutomaticCompletion{ CodeText->GetCursorLocation(),
        bMemberAccess ? 0. : FPlatformTime::Seconds() + IdentifierDelaySeconds, MoveTemp(TriggerCharacter) };
}

void SCppEditor::RequestCompletion(ECliceCompletionTrigger Trigger, const FString& TriggerCharacter, bool bExplicit)
{
    if (!CanRequestCompletion() || !CodeText->GetSelectedText().IsEmpty())
    {
        return;
    }
    const FTextLocation Location = CodeText->GetCursorLocation();
    const bool bKeepHints = !bExplicit && !State->HostHints.IsEmpty() && State->CompletionLocation.IsSet() &&
        State->CompletionLocation.GetValue() == Location;
    if (!bKeepHints) ClearCompletions();
    FlushChanges();
    if (State->Service().RequestCompletion(Location.GetLineIndex() + State->HiddenLines, Location.GetOffset(), Trigger, TriggerCharacter))
    {
        if (bKeepHints) return;
        State->CompletionLocation = Location;
        State->bExplicitCompletion = bExplicit;
        State->PrefixLength = State->GatherHints(*CodeText);
        if (!State->HostHints.IsEmpty()) OnCompletions({});
    }
}

void SCppEditor::OnCompletions(const TArray<FCliceCompletion>& Completions)
{
    // Until the edit is sent, a non-empty reply refers to the previous text.
    if (State->bSendingDocumentChange || (State->PendingChangeTime.IsSet() && !Completions.IsEmpty()) ||
        !State->CompletionLocation.IsSet() || !CodeText->HasKeyboardFocus() || !CodeText->GetSelectedText().IsEmpty()
        || !(CodeText->GetCursorLocation() == State->CompletionLocation.GetValue()))
    {
        return;
    }

    // The first local row is provisional. Only an explicit user choice
    // should follow a candidate when the asynchronous reply changes its rank.
    const auto Picked = State->bUserPickedCompletion && State->Completions.IsValidIndex(State->SelectedCompletion)
        ? State->Completions[State->SelectedCompletion] : TSharedPtr<FCliceCompletion>();
    FString Line;
    CodeText->GetCurrentTextLine(Line);
    const FStringView Prefix = FStringView(Line).Left(CodeText->GetCursorLocation().GetOffset()).Right(State->PrefixLength);
    CompletionList->ClearSelection();
    State->SelectedCompletion = CppCompletion::MergeAndRank(Prefix, State->bTypeArgument, State->HostHints,
        Completions, Picked, State->Completions);
    CompletionList->RequestListRefresh();
    if (!State->Completions.IsEmpty())
    {
        CompletionList->SetSelection(State->Completions[State->SelectedCompletion], ESelectInfo::Direct);
        CompletionList->RequestScrollIntoView(State->Completions[State->SelectedCompletion]);
        if (State->CompletionAnchor)
        {
            State->CompletionBox->SetHeightOverride(CppCompletionPopup::Height(State->Completions.Num()));
            State->CompletionAnchor->SetIsOpen(true, false);
        }
    }
    else
    {
        if (State->CompletionAnchor) State->CompletionAnchor->SetIsOpen(false);
        State->CompletionLocation.Reset();
    }
}

void SCppEditor::ClearCompletions()
{
    if (State->CompletionAnchor && State->CompletionAnchor->IsOpen()) State->CompletionAnchor->SetIsOpen(false);
    if (State->DeferredDefinition.IsSet())
    {
        State->DeferredDefinition.Reset();
        State->DocumentMessage = FText::GetEmpty();
    }
    State->AutomaticCompletion.Reset();
    State->CompletionLocation.Reset();
    State->HostHints.Reset();
    State->bUserPickedCompletion = false;
    State->SelectedCompletion = 0;
    if (!State->Completions.IsEmpty())
    {
        CompletionList->ClearSelection();
        State->Completions.Reset();
        CompletionList->RequestListRefresh();
    }
}

FReply SCppEditor::ApplyCompletion(TSharedPtr<FCliceCompletion> Completion)
{
    if (IsReadOnly() || !Completion.IsValid() || !State->CompletionLocation.IsSet() ||
        !State->Completions.Contains(Completion) || !(CodeText->GetCursorLocation() == State->CompletionLocation.GetValue()) ||
        !CodeText->GetSelectedText().IsEmpty())
    {
        return FReply::Handled();
    }

    const FString Source = State->Document.GetText();
    const auto Reject = [this]
    {
        ClearCompletions();
        State->DocumentMessage = LOCTEXT("InvalidCompletion", "The completion edits do not match the current text.");
        return FReply::Handled();
    };
    const FTextLocation Cursor = State->ToDocument(State->CompletionLocation.GetValue());
    FCompletionEdit Primary{ Cursor, Cursor, Completion->InsertText };
    if (Completion->Replacement.IsSet())
    {
        const FCliceRange& Range = Completion->Replacement.GetValue();
        Primary.Start = FTextLocation(Range.Line, Range.Character);
        Primary.End = FTextLocation(Range.EndLine, Range.EndCharacter);
    }
    else
    {
        FStringView LineText;
        if (!FindLine(Source, Cursor.GetLineIndex(), LineText))
        {
            return Reject();
        }
        int32 Offset = FMath::Min(Cursor.GetOffset(), LineText.Len());
        while (Offset > 0 && (FChar::IsAlnum(LineText[Offset - 1]) || LineText[Offset - 1] == TEXT('_')))
        {
            --Offset;
        }
        Primary.Start = FTextLocation(Cursor.GetLineIndex(), Offset);
    }

    // Complete the rest of an identifier when editing in its middle. Do not
    // extend replacements for include paths, operators or arbitrary LSP edits.
    FStringView CurrentLine;
    const bool bCall = Primary.Text == Completion->Label + TEXT("()");
    bool bExistingCall = false;
    if ((bCall || Primary.Text == Completion->Label) && Primary.End == Cursor &&
        Primary.Start.GetLineIndex() == Cursor.GetLineIndex() &&
        FindLine(Source, Cursor.GetLineIndex(), CurrentLine))
    {
        int32 Last = Cursor.GetOffset();
        while (Last < CurrentLine.Len() && (FChar::IsAlnum(CurrentLine[Last]) || CurrentLine[Last] == '_')) ++Last;
        Primary.End = FTextLocation(Cursor.GetLineIndex(), Last);
    }
    if (bCall && FindLine(Source, Primary.End.GetLineIndex(), CurrentLine))
    {
        int32 Next = Primary.End.GetOffset();
        while (Next >= 0 && Next < CurrentLine.Len() && FChar::IsWhitespace(CurrentLine[Next])) ++Next;
        bExistingCall = Next >= 0 && Next < CurrentLine.Len() && CurrentLine[Next] == '(';
        if (bExistingCall) Primary.Text.LeftChopInline(2);
    }
    if (!SetEditOffsets(Source, Primary))
    {
        return Reject();
    }
    const int32 PrimaryBegin = Primary.BeginOffset;
    const int32 PrimaryEnd = Primary.EndOffset;
    const bool bInside = bCall && !bExistingCall && Completion->Parameters.StartsWith(TEXT("(")) &&
        !Completion->Parameters.StartsWith(TEXT("()")) && !Completion->Parameters.StartsWith(TEXT("(void)"));
    int32 CaretOffset = PrimaryBegin + Primary.Text.Len() - (bInside ? 1 : 0);
    TArray<FCompletionEdit, TInlineAllocator<4>> Edits;
    Edits.Add(MoveTemp(Primary));
    const int32 GeneratedIncludeLine = Completion->AdditionalEdits.IsEmpty()
        ? INDEX_NONE : FindGeneratedIncludeLine(Source, State->Document.GetPath());
    for (const FCliceTextEdit& Additional : Completion->AdditionalEdits)
    {
        FCompletionEdit Edit{
            FTextLocation(Additional.Line, Additional.Character),
            FTextLocation(Additional.EndLine, Additional.EndCharacter), Additional.Text };
        if (!SetEditOffsets(Source, Edit))
        {
            return Reject();
        }
        if (GeneratedIncludeLine != INDEX_NONE && Additional.Line > GeneratedIncludeLine
            && Additional.Character == 0 && Edit.Start == Edit.End
            && FStringView(Edit.Text).TrimStart().StartsWith(TEXT("#include ")))
        {
            // UHT requires the generated header to remain the last include.
            Edit.Start = Edit.End = FTextLocation(GeneratedIncludeLine, 0);
            if (!SetEditOffsets(Source, Edit))
            {
                return Reject();
            }
        }
        if (Edit.BeginOffset < PrimaryBegin || (Edit.EndOffset == PrimaryBegin && PrimaryEnd > PrimaryBegin))
        {
            CaretOffset += Edit.Text.Len() - (Edit.EndOffset - Edit.BeginOffset);
        }
        Edits.Add(MoveTemp(Edit));
    }
    Edits.Sort([](const FCompletionEdit& Left, const FCompletionEdit& Right)
    {
        return Left.BeginOffset == Right.BeginOffset
            ? Left.EndOffset < Right.EndOffset : Left.BeginOffset < Right.BeginOffset;
    });
    for (int32 Index = 1; Index < Edits.Num(); ++Index)
    {
        const FCompletionEdit& Previous = Edits[Index - 1];
        const FCompletionEdit& Current = Edits[Index];
        if (Previous.EndOffset > Current.BeginOffset
            || (Previous.BeginOffset == Current.BeginOffset && Current.BeginOffset == Current.EndOffset))
        {
            return Reject();
        }
    }

    if (State->Fragment && (Edits[0].BeginOffset < State->Prefix.Len() ||
        Edits.Last().EndOffset > Source.Len() - State->Suffix.Len()))
    {
        // Do not partly apply an edit which also changes the hidden wrapper.
        return Reject();
    }
    if (Edits[0].Start.GetLineIndex() < State->HiddenLines && State->Host)
    {
        State->Host->ExpandIncludes.ExecuteIfBound();
        if (State->HiddenLines || !State->Document.GetText().Equals(Source, ESearchCase::CaseSensitive))
        {
            return Reject();
        }
    }
    ClearCompletions();
    {
        const SMultiLineEditableText::FScopedEditableTextTransaction Transaction(CodeText);
        const auto Input = StaticCastSharedPtr<SCppCodeText>(CodeText);
        Input->BeforeEdit();
        // Apply against the original ranges from the bottom up, preserving one undo entry.
        for (int32 Index = Edits.Num() - 1; Index >= 0; --Index)
        {
            const FCompletionEdit& Edit = Edits[Index];
            if (Edit.Start == Edit.End) CodeText->GoTo(State->ToView(Edit.Start));
            else CodeText->SelectText(State->ToView(Edit.Start), State->ToView(Edit.End));
            CodeText->InsertTextAtCursor(Edit.Text);
        }
        if (bInside && Edits.Num() == 1)
        {
            const FCompletionEdit& Edit = Edits[0];
            CodeText->GoTo(State->ToView(FTextLocation(Edit.Start.GetLineIndex(), Edit.Start.GetOffset() + Edit.Text.Len() - 1)));
        }
    }
    // The document and LSP edits use LF. Slate's Windows buffer can use
    // CRLF, and the host receives it only when the transaction closes.
    if (Edits.Num() > 1)
    {
        const FString& Current = State->Document.GetText();
        CodeText->GoTo(State->ToView(LocationFromOffset(Current, FMath::Clamp(CaretOffset, 0, Current.Len()))));
    }
    if (bInside)
    {
        CppCompletionPopup::RememberCall(*CodeText);
        QueueSignature();
    }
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
    if (State->Completions.IsEmpty() || !CodeText || !CodeText->HasKeyboardFocus() || !CodeText->GetSelectedText().IsEmpty())
    {
        return EVisibility::Collapsed;
    }
    if (State->CompletionAnchor) return EVisibility::Visible;
    const FMargin Placement = GetCompletionPlacement();
    return Placement.Right > 0.f && Placement.Bottom > 0.f ? EVisibility::Visible : EVisibility::Collapsed;
}

FText SCppEditor::GetDocumentStatus() const
{
    if (!HasDocument())
    {
        return State->DocumentMessage;
    }

    const FTextLocation Location = CodeText->GetCursorLocation();
    if (State->Fragment) return State->DocumentMessage;
    const FString FileName = FPaths::GetCleanFilename(State->Document.GetPath());
    return FText::Format(LOCTEXT("FileStatus", "{0}{1}  ·  Ln {2}, Col {3}  {4}"),
        FText::AsCultureInvariant(FileName),
        IsCurrentDocumentDirty() ? LOCTEXT("DirtyMarker", "*") : FText::GetEmpty(),
        FText::AsNumber(Location.GetLineIndex() + State->HiddenLines + 1),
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
    FString Kind;
    FLinearColor Accent(.42f,.77f,1.f);
    switch (Item->Kind)
    {
    case CppCompletion::HostMacroKind: Kind = TEXT("MACRO"); break;
    case 2: case 3: case 4: Kind = TEXT("FUNC"); break;
    case 5: case 6: case 10: case 20: case 21:
        Kind = TEXT("VAR"); Accent = FLinearColor(.43f,.87f,.66f); break;
    case 7: case 8: case 13: case 22: case 25:
        Kind = TEXT("TYPE"); Accent = FLinearColor(.86f,.66f,1.f); break;
    case 17: case 19: Kind = TEXT("FILE"); Accent = FLinearColor(.95f,.76f,.43f); break;
    case 14: Kind = TEXT("KEY"); break;
    default: Kind = TEXT("C++"); break;
    }
    const FString Description = Item->Kind == CppCompletion::HostMacroKind ? FPaths::GetCleanFilename(Item->Description) :
        Item->Description.IsEmpty() ? Item->Detail : Item->Description;
    FString Tip = Item->Label + Item->Parameters;
    if (!Item->Description.IsEmpty()) Tip += TEXT("   ") + Item->Description;
    if (!Item->Detail.IsEmpty()) Tip += TEXT("\n") + Item->Detail;
    return SNew(STableRow<TSharedPtr<FCliceCompletion>>, Owner)
        .Style(CppCompletionPopup::RowStyle()).Padding(0)
        [
            SNew(SButton).ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
            .ToolTipText(FText::AsCultureInvariant(Tip)).ContentPadding(0)
            .ClickMethod(EButtonClickMethod::MouseDown)
            .HAlign(HAlign_Fill).IsFocusable(false)
            .OnClicked(this, &SCppEditor::ApplyCompletion, Item)
            [CppCompletionPopup::Row(Item->Label, Item->Parameters, Description, Kind, Accent)]
        ];
}

#undef LOCTEXT_NAMESPACE

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
#include "Tests/SCppEditorDraftRefreshTest.inl"
#include "Tests/SCppEditorFragmentTest.inl"
#endif
