#include "SCppFindBar.h"

#include "Framework/Text/SlateTextLayout.h"
#include "InputCoreTypes.h"
#include "String/LexFromString.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "CppEditorFind"

void SCppFindBar::Construct(const FArguments&, TSharedRef<SMultiLineEditableText> InInput,
    TSharedRef<FSlateTextLayout> InLayout)
{
    Input = InInput;
    Layout = InLayout;
    ChildSlot.Padding(6.f, 2.f)
    [
        SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight()
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1.f)
            [
                SAssignNew(Query, SEditableTextBox).SelectAllTextWhenFocused(true)
                .HintText_Lambda([this]{ return bGoTo ? LOCTEXT("Line", "Line number") : LOCTEXT("Find", "Find in this view"); })
                .OnTextChanged(this, &SCppFindBar::Search)
            ]
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(5.f, 0.f)
            [
                SNew(STextBlock).Text_Lambda([this]
                {
                    const auto W = Input.Pin();
                    return bGoTo || !W || LastQuery.IsEmpty() ? FText::GetEmpty() :
                        FText::Format(LOCTEXT("Count", "{0} matches"), FText::AsNumber(W->GetNumSearchResults()));
                })
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SButton).IsFocusable(false).Text(LOCTEXT("Prev","Previous"))
                .Visibility_Lambda([this]{ return bGoTo ? EVisibility::Collapsed : EVisibility::Visible; })
                .OnClicked(this, &SCppFindBar::Next, true)
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SButton).IsFocusable(false)
                .Text_Lambda([this]{ return bGoTo ? LOCTEXT("Go","Go") : LOCTEXT("Next","Next"); })
                .OnClicked(this, &SCppFindBar::Next, false)
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SButton).IsFocusable(false).Text(LOCTEXT("Close","Close")).OnClicked(this, &SCppFindBar::Close)
            ]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f, 0.f, 0.f)
        [
            SNew(SHorizontalBox)
            .Visibility_Lambda([this]{ return bReplace ? EVisibility::Visible : EVisibility::Collapsed; })
            .IsEnabled_Lambda([this]{ const auto W = Input.Pin(); return W && !W->IsTextReadOnly(); })
            + SHorizontalBox::Slot().FillWidth(1.f)
            [
                SAssignNew(Replacement, SEditableTextBox).HintText(LOCTEXT("With","Replace with"))
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SButton).IsFocusable(false).Text(LOCTEXT("Replace","Replace")).OnClicked(this, &SCppFindBar::Replace, false)
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SButton).IsFocusable(false).Text(LOCTEXT("All","Replace all")).OnClicked(this, &SCppFindBar::Replace, true)
            ]
        ]
    ];
}

FReply SCppFindBar::Open(FKey Action)
{
    const auto W = Input.Pin();
    if (!W) return FReply::Unhandled();
    bGoTo = Action == EKeys::G;
    bReplace = Action == EKeys::H && !W->IsTextReadOnly();
    SetVisibility(EVisibility::Visible);
    const FText Selection = W->GetSelectedText();
    if (!bGoTo && !Selection.IsEmpty() && !Selection.ToString().Contains(TEXT("\n"))) LastQuery = Selection;
    const FText Initial = bGoTo ? FText::AsCultureInvariant(FString::FromInt(W->GetCursorLocation().GetLineIndex()+1)) : LastQuery;
    Query->SetText(Initial);
    if (bGoTo) W->BeginSearch(FText::GetEmpty());
    else if (!W->GetSearchText().EqualTo(Initial)) Search(Initial);
    return FReply::Handled().SetUserFocus(Query.ToSharedRef());
}

FReply SCppFindBar::Close()
{
    SetVisibility(EVisibility::Collapsed);
    if (const auto W = Input.Pin())
    {
        W->BeginSearch(FText::GetEmpty());
        return FReply::Handled().SetUserFocus(W.ToSharedRef());
    }
    return FReply::Handled();
}

void SCppFindBar::Search(const FText& Text)
{
    if (bGoTo) return;
    LastQuery = Text;
    if (const auto W = Input.Pin()) W->BeginSearch(Text);
}

FReply SCppFindBar::Next(bool bReverse)
{
    const auto W = Input.Pin();
    const auto L = Layout.Pin();
    if (!W || !L) return FReply::Unhandled();
    if (!bGoTo) W->AdvanceSearch(bReverse);
    else
    {
        int32 Number = 0;
        const FString Value = Query->GetText().ToString().TrimStartAndEnd();
        if (Value.IsNumeric() && LexTryParseString(Number, *Value) && Number > 0 && Number <= L->GetLineModels().Num())
        {
            const FTextLocation Location(Number-1, 0);
            W->GoTo(Location);
            W->ScrollTo(Location);
            return Close();
        }
    }
    return FReply::Handled();
}

FReply SCppFindBar::Replace(bool bAll)
{
    const auto W = Input.Pin();
    const auto L = Layout.Pin();
    if (!bReplace || !W || !L || W->IsTextReadOnly() || LastQuery.IsEmpty()) return FReply::Handled();
    const FString Needle = LastQuery.ToString(), Value = Replacement->GetText().ToString();
    if (Value.Contains(TEXT("\n")) || Value.Contains(TEXT("\r"))) return FReply::Handled();
    if (!bAll)
    {
        if (W->GetSelectedText().ToString().Equals(Needle, ESearchCase::IgnoreCase))
            W->InsertTextAtCursor(Value);
        return Next(false);
    }
    // Replace independently per line. Do not revisit inserted text, even if it contains the query.
    const SMultiLineEditableText::FScopedEditableTextTransaction Transaction(W);
    const auto& Models = L->GetLineModels();
    const auto At = W->GetCursorLocation();
    W->ClearSelection();
    for (int32 Row = 0; Row < Models.Num(); ++Row)
    {
        const FString& Line = *Models[Row].Text;
        if (!Line.Contains(Needle, ESearchCase::IgnoreCase)) continue;
        const FString Updated = Line.Replace(*Needle, *Value, ESearchCase::IgnoreCase);
        const FTextLocation Start(Row, 0);
        L->RemoveAt(Start, Line.Len());
        if (!Updated.IsEmpty()) L->InsertAt(Start, Updated);
    }
    L->UpdateIfNeeded();
    W->GoTo(FTextLocation(At.GetLineIndex(), FMath::Min(At.GetOffset(), Models[At.GetLineIndex()].Text->Len())));
    W->BeginSearch(LastQuery);
    return FReply::Handled();
}

FReply SCppFindBar::OnPreviewKeyDown(const FGeometry&, const FKeyEvent& Event)
{
    const auto Key = Event.GetKey();
    if (Key == EKeys::Escape) return Close();
    if (Key == EKeys::Enter && bReplace && Replacement->HasKeyboardFocus()) return Replace(false);
    if (Key == EKeys::Enter || Key == EKeys::F3) return Next(Event.IsShiftDown());
    if (Event.IsControlDown() && !Event.IsAltDown() && !Event.IsShiftDown() &&
        (Key == EKeys::F || Key == EKeys::H || Key == EKeys::G)) return Open(Key);
    return FReply::Unhandled();
}

#undef LOCTEXT_NAMESPACE
