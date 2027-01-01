#include "CppCompletionRanking.h"

#include "CliceClient.h"
#include "CppEditorHost.h"

namespace CppCompletion
{
bool IsTypeArgument(FStringView Left, TConstArrayView<FCppCompletionEntry> Entries)
{
    if (!Left.EndsWith(TEXT("(")) && !Left.EndsWith(TEXT(","))) return false;
    int32 Open = Left.Len(), Depth = 0, Argument = 0;
    while (--Open >= 0)
    {
        const TCHAR C = Left[Open];
        if (C == ')' || C == ']' || C == '}') ++Depth;
        else if (C == '(' || C == '[' || C == '{')
        {
            if (!Depth) break;
            --Depth;
        }
        else if (!Depth && C == ',') ++Argument;
        else if (!Depth && C == ';') return false;
    }
    if (Open < 0 || Left[Open] != '(') return false;
    const FStringView Call = Left.Left(Open).TrimEnd();
    int32 Start = Call.Len();
    while (Start && (FChar::IsAlnum(Call[Start - 1]) || Call[Start - 1] == '_')) --Start;
    const FStringView Outer = Call.Left(Start).TrimEnd();
    if (Outer.EndsWith(TEXT(".")) || Outer.EndsWith(TEXT("->")) || Outer.EndsWith(TEXT("::"))) return false;

    return Entries.ContainsByPredicate([&](const FCppCompletionEntry& Entry)
    {
        return Entry.TypeArgument == Argument && Call.Mid(Start).Equals(Entry.Name, ESearchCase::CaseSensitive);
    });
}

namespace
{
bool SameEdit(const FCliceCompletion& A, const FCliceCompletion& B)
{
    return A.Label.Equals(B.Label, ESearchCase::CaseSensitive) &&
        A.InsertText.Equals(B.InsertText, ESearchCase::CaseSensitive);
}

bool IsType(int32 Kind)
{
    // LSP Class, Interface, Enum, Struct, TypeParameter.
    return Kind == 7 || Kind == 8 || Kind == 13 || Kind == 22 || Kind == 25;
}

enum class EMatch : uint8 { FoldedPrefix, Prefix, FoldedExact, Exact };

struct FMatch
{
    EMatch Text;
    bool bFitsArgument;
    int32 Remaining;
    int32 Index;

    bool operator<(const FMatch& Other) const
    {
        if (Text != Other.Text) return Text > Other.Text;
        if (bFitsArgument != Other.bFitsArgument) return bFitsArgument;
        if (Remaining != Other.Remaining) return Remaining < Other.Remaining;
        return Index < Other.Index;
    }
};

// Compute each key once. The language server owns fuzzy relevance and
// overload order. Avoid sorting the potentially large fuzzy tail.
void Rank(FStringView Prefix, bool bTypeArgument, TArray<TSharedPtr<FCliceCompletion>>& Rows)
{
    if (Rows.Num() < 2 || (Prefix.IsEmpty() && !bTypeArgument)) return;
    TArray<FMatch, TInlineAllocator<64>> Matches;
    bool bOrdered = true;
    for (int32 Index = 0; Index < Rows.Num(); ++Index)
    {
        const FCliceCompletion& Row = *Rows[Index];
        const FStringView Name(Row.Label);
        if (!Name.StartsWith(Prefix, ESearchCase::IgnoreCase)) continue;
        const bool bCase = Name.StartsWith(Prefix, ESearchCase::CaseSensitive);
        const int32 Remaining = Prefix.IsEmpty() ? 0 : Name.Len() - Prefix.Len();
        const EMatch Text = Remaining == 0 ? (bCase ? EMatch::Exact : EMatch::FoldedExact)
            : (bCase ? EMatch::Prefix : EMatch::FoldedPrefix);
        const FMatch Key{Text, bTypeArgument && IsType(Row.Kind), Remaining, Index};
        if (Index != Matches.Num() || (!Matches.IsEmpty() && Key < Matches.Last())) bOrdered = false;
        Matches.Add(Key);
    }
    if (bOrdered) return;
    Matches.Sort();
    TArray<TSharedPtr<FCliceCompletion>> Ordered;
    Ordered.Reserve(Rows.Num());
    for (const auto& Key : Matches) Ordered.Add(MoveTemp(Rows[Key.Index]));
    for (auto& Row : Rows) if (Row) Ordered.Add(MoveTemp(Row));
    Rows = MoveTemp(Ordered);
}
}

int32 MergeAndRank(FStringView Prefix, bool bTypeArgument, TConstArrayView<FCliceCompletion> Hints,
    TConstArrayView<FCliceCompletion> Results, const TSharedPtr<FCliceCompletion>& Selected,
    TArray<TSharedPtr<FCliceCompletion>>& Rows)
{
    Rows.Reset(Hints.Num() + Results.Num());
    for (const auto& Hint : Hints) Rows.Add(MakeShared<FCliceCompletion>(Hint));

    // One precise server edit may replace each local placeholder. Additional
    // overloads with identical insertion text are distinct choices.
    TBitArray<> Matched(false, Hints.Num());
    for (const auto& Result : Results)
    {
        const int32 Index = Hints.IndexOfByPredicate([&](const FCliceCompletion& Hint) { return SameEdit(Hint, Result); });
        if (Index == INDEX_NONE || Matched[Index])
        {
            Rows.Add(MakeShared<FCliceCompletion>(Result));
            continue;
        }
        Matched[Index] = true;
        const auto& Hint = Hints[Index];
        auto& Row = *Rows[Index];
        Row = Result;
        if (Hint.Kind == HostMacroKind) Row.Kind = HostMacroKind;
        if (Row.Description.IsEmpty()) Row.Description = Hint.Description;
        if (Row.Parameters.IsEmpty()) Row.Parameters = Hint.Parameters;
    }
    Rank(Prefix, bTypeArgument, Rows);
    if (Selected)
    {
        const int32 Index = Rows.IndexOfByPredicate([&](const auto& Row) { return SameEdit(*Selected, *Row); });
        if (Index != INDEX_NONE) return Index;
    }
    return 0;
}
}
