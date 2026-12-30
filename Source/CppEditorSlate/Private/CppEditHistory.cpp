#include "CppEditHistory.h"
#include "CppTextEdit.h"

#include "Containers/StringConv.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Templates/UnrealTemplate.h"

namespace
{
FTextLocation Advance(FTextLocation From, FStringView Text)
{
    int32 Line = From.GetLineIndex(), Column = From.GetOffset();
    for (TCHAR C : Text)
    {
        if (C == '\n') { ++Line; Column = 0; }
        else ++Column;
    }
    return FTextLocation(Line, Column);
}
}

void FCppEditHistory::Attach(const FString& Text)
{
    if (!Current.Equals(Text, ESearchCase::CaseSensitive))
    {
        Changes.Reset();
        Next = Characters = 0;
        Current = Text;
    }
    Pending = FTextSelection();
}

void FCppEditHistory::Before(const FTextSelection& Selection)
{
    Pending = Selection;
}

void FCppEditHistory::Changed(FString Text, const FTextSelection& Selection)
{
    if (bReplaying) { Current = MoveTemp(Text); return; }
    int32 First = 0, Old = Current.Len(), New = Text.Len();
    while (First < Old && First < New && Current[First] == Text[First]) ++First;
    if (First == Old && First == New) return;
    while (Old > First && New > First && Current[Old-1] == Text[New-1]) { --Old; --New; }

    // Do not split a UTF-16 surrogate pair shared by the two versions.
    if (First && StringConv::IsHighSurrogate(Current[First-1])) --First;
    if (Old < Current.Len() && StringConv::IsLowSurrogate(Current[Old])) { ++Old; ++New; }
    while (Changes.Num() > Next) Characters -= Changes.Pop().Size();
    FChange& Change = Changes.AddDefaulted_GetRef();
    Change.Start = Advance(FTextLocation(), FStringView(Current).Left(First));
    Change.Removed = Current.Mid(First, Old-First);
    Change.Inserted = Text.Mid(First, New-First);
    Change.OldEnd = Advance(Change.Start, Change.Removed);
    Change.NewEnd = Advance(Change.Start, Change.Inserted);
    Change.Before = Pending.LocationA.GetLineIndex() == INDEX_NONE
        ? FTextSelection(Change.OldEnd, Change.OldEnd) : Pending;
    Change.After = Selection;
    Pending = FTextSelection();
    Characters += Change.Size();
    Current = MoveTemp(Text);
    while (Changes.Num() > 256 || (Changes.Num() > 1 && Characters > 1024 * 1024))
    {
        Characters -= Changes[0].Size();
        Changes.RemoveAt(0, 1, EAllowShrinking::No);
    }
    Next = Changes.Num();
}

bool FCppEditHistory::CanMove(bool bRedo) const
{
    return !bReplaying && Changes.IsValidIndex(bRedo ? Next : Next-1);
}

void FCppEditHistory::Move(const TSharedRef<SMultiLineEditableText>& Input, FSlateTextLayout& Layout, bool bRedo)
{
    if (!CanMove(bRedo) || Input->IsTextReadOnly()) return;
    TGuardValue<bool> Guard(bReplaying, true);
    const FChange& Change = Changes[bRedo ? Next++ : --Next];
    CppTextEdit::Replace(Input, Layout, Change.Start, bRedo ? Change.OldEnd : Change.NewEnd,
        bRedo ? Change.Inserted : Change.Removed, bRedo ? Change.After : Change.Before);
}
