#include "CppEditCommands.h"

#include "CppSyntaxMarshaller.h"
#include "CppTextEdit.h"
#include "Framework/Text/SlateTextLayout.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Widgets/Text/SMultiLineEditableText.h"

namespace
{
int32 LeadingSpace(FStringView Line)
{
    int32 Count = 0;
    while (Count < Line.Len() && (Line[Count] == ' ' || Line[Count] == '\t')) ++Count;
    return Count;
}

TCHAR Closing(TCHAR C)
{
    switch (C)
    {
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    case '"': case '\'': return C;
    default: return 0;
    }
}
}

bool FCppEditCommands::Type(const TSharedRef<SMultiLineEditableText>& Input, TCHAR C, FSlateTextLayout& Layout,
    const FCppSyntaxMarshaller& Syntax)
{
    const TCHAR Close = Closing(C);
    if (!Close && C != ')' && C != ']' && C != '}' && C != '\b') return false;
    FString Line;
    Input->GetCurrentTextLine(Line);
    const FTextLocation At = Input->GetCursorLocation();
    const int32 Row = At.GetLineIndex(), Col = At.GetOffset();
    if (Col < 0 || Col > Line.Len()) return false;
    const auto Selected = Input->GetSelection();
    const bool bSelected = Selected.LocationA != Selected.LocationB;

    // Only skip or erase closing characters inserted by this input. A closing
    // delimiter already in the user's source may belong to another expression.
    if (!bSelected)
    {
        while (!Pairs.IsEmpty())
        {
            const FPair& Pair = Pairs.Last();
            if (Pair.Line == Row && Line.StartsWith(Pair.Prefix, ESearchCase::CaseSensitive) &&
                Line.EndsWith(Pair.Suffix, ESearchCase::CaseSensitive) && Col >= Pair.Prefix.Len() &&
                Col <= Line.Len()-Pair.Suffix.Len())
            {
                if (Col != Line.Len()-Pair.Suffix.Len()) break;
                if (C == Pair.Suffix[0])
                {
                    int32 Backslashes = 0;
                    for (int32 I = Col-1; I >= 0 && Line[I] == '\\'; --I) ++Backslashes;
                    if (Backslashes % 2) return false;
                    Pairs.Pop();
                    Input->GoTo(FTextLocation(Row, Col+1));
                    return true;
                }
                if (C == '\b' && Col == Pair.Prefix.Len())
                {
                    Pairs.Pop();
                    const FTextLocation Left(Row, Col-1);
                    CppTextEdit::Replace(Input, Layout, Left, FTextLocation(Row, Col+1), FString(), FTextSelection(Left, Left));
                    return true;
                }
                break;
            }
            Pairs.Pop();
        }
    }
    if (!Close) return false;
    const auto Begin = Selected.GetBeginning();
    const auto End = Selected.GetEnd();
    if (Begin.GetLineIndex() != End.GetLineIndex()) return false;
    const FString Prefix = Line.Left(Begin.GetOffset());
    const FString Suffix = Line.Mid(End.GetOffset());
    if (!Syntax.IsCode(Row, Prefix)) return false;
    if (!bSelected)
    {
        if (!Suffix.IsEmpty() && !FChar::IsWhitespace(Suffix[0]) && !FCString::Strchr(TEXT(")]},;:"), Suffix[0]))
            return false;
        // A single quote in a number can be a C++ digit separator.
        if (C == '\'' && Col && FChar::IsDigit(Line[Col-1])) return false;
    }
    const FString Left = FString::Chr(C), Right = FString::Chr(Close);
    const FString Middle = Line.Mid(Begin.GetOffset(), End.GetOffset()-Begin.GetOffset());
    const FTextSelection Final(FTextLocation(Selected.LocationA, 1), FTextLocation(Selected.LocationB, 1));
    CppTextEdit::Replace(Input, Layout, Begin, End, Left + Middle + Right, Final);
    if (Pairs.Num() >= 32) Pairs.Reset();
    Pairs.Add({Row, Prefix + Left, Right + Suffix});
    return true;
}

bool FCppEditCommands::Key(const TSharedRef<SMultiLineEditableText>& Input, const FKeyEvent& Event,
    FSlateTextLayout& Layout, const FCppSyntaxMarshaller& Syntax)
{
    if (Event.IsCommandDown()) return false;
    const auto K = Event.GetKey();
    const bool Ctrl = Event.IsControlDown(), Alt = Event.IsAltDown(), Shift = Event.IsShiftDown();
    const auto Selection = Input->GetSelection();
    const auto Begin = Selection.GetBeginning(), End = Selection.GetEnd();
    const int32 First = Begin.GetLineIndex();
    const bool bEndAtStart = End.GetLineIndex() > First && End.GetOffset() == 0;
    const int32 Last = End.GetLineIndex() - (bEndAtStart ? 1 : 0);
    const auto& Models = Layout.GetLineModels();
    if (!Models.IsValidIndex(First) || !Models.IsValidIndex(Last)) return false;
    const auto Line = [&](int32 I) -> const FString& { return *Models[I].Text; };

    if (!Ctrl && !Alt && !Shift && K == EKeys::Enter && Begin == End)
    {
        const FString Before = Line(First).Left(Begin.GetOffset());
        const FString Indent = Before.Left(LeadingSpace(Before));
        const FStringView Code = FStringView(Before).TrimEnd();
        const TCHAR Open = Code.IsEmpty() ? 0 : Code[Code.Len()-1];
        const bool bBlock = (Open == '{' || Open == '[' || Open == '(') && Syntax.IsCode(First, Before);
        // Match the surrounding indentation, including tab-indented UE method bodies.
        FString Next = Indent;
        if (bBlock) Next += Indent.EndsWith(TEXT("\t")) ? FString(TEXT("\t")) : FString::ChrN(IndentWidth, ' ');
        const FStringView Tail = FStringView(Line(First)).Mid(Begin.GetOffset());
        const FStringView Right = Tail.TrimStart();
        const bool bSplit = bBlock && !Right.IsEmpty() && Right[0] == Closing(Open);
        if (Next.IsEmpty()) return false;
        const FTextLocation Caret(First+1, Next.Len());
        const FTextLocation Until(End, bSplit ? Tail.Len() - Right.Len() : 0);
        CppTextEdit::Replace(Input, Layout, Begin, Until, TEXT("\n") + Next + (bSplit ? TEXT("\n") + Indent : FString()),
            FTextSelection(Caret, Caret));
        Reset();
        return true;
    }

    const bool bComment = Ctrl && !Alt && !Shift && K == EKeys::Slash;
    const bool bDuplicate = Ctrl && !Alt && !Shift && K == EKeys::D;
    const bool bDelete = Ctrl && !Alt && Shift && K == EKeys::K;
    const int32 Move = Alt && !Ctrl && !Shift ? (K == EKeys::Up ? -1 : K == EKeys::Down ? 1 : 0) : 0;
    if (!bComment && !bDuplicate && !bDelete && !Move) return false;
    if (Move && (!Models.IsValidIndex(First+Move) || !Models.IsValidIndex(Last+Move))) return true;

    Reset();
    FTextLocation Start(First, 0), Finish(Last, Line(Last).Len());
    if (bDelete)
    {
        if (Models.IsValidIndex(Last+1)) Finish = FTextLocation(Last+1, 0);
        else if (First) Start = FTextLocation(First-1, Line(First-1).Len());
        CppTextEdit::Replace(Input, Layout, Start, Finish, FString(), FTextSelection(Start, Start));
        return true;
    }

    bool bUncomment = true;
    int32 Column = MAX_int32;
    if (bComment)
    {
        for (int32 I = First; I <= Last; ++I)
        {
            const int32 Space = LeadingSpace(Line(I));
            if (Space == Line(I).Len()) continue;
            Column = FMath::Min(Column, Space);
            bUncomment &= FStringView(Line(I)).Mid(Space).StartsWith(TEXT("//"));
        }
        if (Column == MAX_int32) { Column = 0; bUncomment = false; }
    }

    FString Block;
    FTextSelection Final = Selection;
    for (int32 I = First; I <= Last; ++I)
    {
        FString Value = Line(I);
        if (bComment && (First == Last || LeadingSpace(Value) < Value.Len()))
        {
            const int32 Offset = bUncomment ? LeadingSpace(Value) : Column;
            if (bUncomment) Value.RemoveAt(Offset, 2);
            else Value.InsertAt(Offset, TEXT("//"));
            for (auto* Point : {&Final.LocationA, &Final.LocationB})
            {
                if (Point->GetLineIndex() == I && Point->GetOffset() > Offset)
                    *Point = FTextLocation(I, FMath::Max(Offset, Point->GetOffset() + (bUncomment ? -2 : 2)));
            }
        }
        if (I > First) Block += TEXT("\n");
        Block += Value;
    }

    if (!bComment)
    {
        const int32 ShiftBy = bDuplicate ? Last-First+1 : Move;
        if (bDuplicate)
        {
            Start = Finish;
            Block = TEXT("\n") + Block;
        }
        else if (Move < 0)
        {
            Start = FTextLocation(First-1, 0);
            Block += TEXT("\n") + Line(First-1);
        }
        else
        {
            Finish = FTextLocation(Last+1, Line(Last+1).Len());
            Block = Line(Last+1) + TEXT("\n") + Block;
        }
        for (auto* Point : {&Final.LocationA, &Final.LocationB})
        {
            const int32 Dest = Point->GetLineIndex()+ShiftBy;
            *Point = Dest < Models.Num() + (bDuplicate ? ShiftBy : 0)
                ? FTextLocation(Dest, Point->GetOffset()) : FTextLocation(Last+ShiftBy, Line(Last).Len());
        }
    }
    CppTextEdit::Replace(Input, Layout, Start, Finish, Block, Final);
    return true;
}
