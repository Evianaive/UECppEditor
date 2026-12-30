#include "CppTextEdit.h"

#include "Framework/Text/SlateTextLayout.h"
#include "Widgets/Text/SMultiLineEditableText.h"

namespace
{
bool ValidPoint(const FSlateTextLayout& Layout, const FTextLocation& Point)
{
    const auto& Lines = Layout.GetLineModels();
    return Lines.IsValidIndex(Point.GetLineIndex()) && Point.GetOffset() >= 0 &&
        Point.GetOffset() <= Lines[Point.GetLineIndex()].Text->Len();
}
}

void CppTextEdit::Replace(const TSharedRef<SMultiLineEditableText>& Input, FSlateTextLayout& Layout,
    FTextLocation First, FTextLocation Last, const FString& Text, const FTextSelection& Final)
{
    if (Input->IsTextReadOnly() || !ValidPoint(Layout, First) || !ValidPoint(Layout, Last)) return;
    const SMultiLineEditableText::FScopedEditableTextTransaction Transaction(Input);
    Input->ClearSelection();
    // Keep the last line's suffix even when it's empty. Slate's selection delete
    // can also join the following line if a multiline selection ends at EOL.
    const int32 Row = First.GetLineIndex();
    if (Row == Last.GetLineIndex())
    {
        Layout.RemoveAt(First, Last.GetOffset()-First.GetOffset());
    }
    else
    {
        Layout.RemoveAt(First, Layout.GetLineModels()[Row].Text->Len()-First.GetOffset());
        Layout.RemoveAt(FTextLocation(Last.GetLineIndex(), 0), Last.GetOffset());
        for (int32 I = Last.GetLineIndex()-1; I > Row; --I) Layout.RemoveLine(I);
        Layout.JoinLineWithNextLine(Row);
    }
    FTextLocation At = First;
    TArray<FTextRange> Parts;
    FTextRange::CalculateLineRangesFromString(Text, Parts);
    for (int32 I = 0; I < Parts.Num(); ++I)
    {
        if (I)
        {
            Layout.SplitLineAt(At);
            At = FTextLocation(At.GetLineIndex()+1, 0);
        }
        const auto& Range = Parts[I];
        if (Range.Len()) Layout.InsertAt(At, Text.Mid(Range.BeginIndex, Range.Len()));
        At = FTextLocation(At, Range.Len());
    }
    Layout.UpdateIfNeeded();
    if (!ValidPoint(Layout, Final.LocationA) || !ValidPoint(Layout, Final.LocationB)) Input->GoTo(At);
    else if (Final.LocationA == Final.LocationB) Input->GoTo(Final.LocationB);
    else Input->SelectText(Final.LocationA, Final.LocationB);
    Input->ScrollTo(Input->GetCursorLocation());
}
