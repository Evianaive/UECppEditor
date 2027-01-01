#include "CppSyntaxMarshaller.h"

#include "CppHighlightSettings.h"
#include "CppIndentRun.h"
#include "CppReflectionSpecifiers.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Framework/Text/SlateTextLayout.h"
#include "Framework/Text/SlateTextRun.h"
#include "Layout/Geometry.h"
#include "Misc/Char.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace CppSyntax
{
enum class EContext : uint8
{
    Code,
    BlockComment,
    SplicedComment,
    QuotedLiteral,
    RawLiteral
};

struct FToken
{
    int32 Begin;
    int32 End;
    ESyntax Syntax;
};

using FTokens = TArray<FToken, TInlineAllocator<32>>;

// Paint the original monospaced glyph twice for bold emphasis without widening its advance.
class FCppEmphasizedRun final : public FSlateTextRun
{
public:
    FCppEmphasizedRun(const FRunInfo& Info, const TSharedRef<const FString>& InText,
        const FTextBlockStyle& InStyle, const FTextRange& InRange)
        : FSlateTextRun(Info, InText, InStyle, InRange)
    {
    }

    int32 OnPaint(const FPaintArgs& Args, const FTextArgs& TextArgs, const FGeometry& Geometry,
        const FSlateRect& Clip, FSlateWindowElementList& Elements, int32 Layer,
        const FWidgetStyle& WidgetStyle, bool bEnabled) const override
    {
        const FGeometry Offset = Geometry.MakeChild(FSlateRenderTransform(FVector2f(0.75f, 0.f)));
        FSlateTextRun::OnPaint(Args, TextArgs, Offset, Clip, Elements, Layer, WidgetStyle, bEnabled);
        return FSlateTextRun::OnPaint(Args, TextArgs, Geometry, Clip, Elements, Layer, WidgetStyle, bEnabled);
    }

    TSharedRef<IRun> Clone() const override
    {
        return MakeShared<FCppEmphasizedRun>(RunInfo, Text, Style, Range);
    }
};

ESyntax ClassifySemanticToken(const FCliceSemanticToken& Token)
{
    const FString& Type = Token.Type;
    if (Token.Modifiers.Contains(TEXT("inactive"))) return ESyntax::Inactive;
    if (Type == TEXT("parameter")) return ESyntax::Parameter;
    if (Type == TEXT("operator") && Token.Modifiers.Contains(TEXT("userDefined"))) return ESyntax::OverloadedOperator;
    if (Type == TEXT("field") || (Type == TEXT("variable") && Token.Modifiers.Contains(TEXT("member"))))
    {
        return Token.Modifiers.Contains(TEXT("static")) ? ESyntax::StaticField : ESyntax::Field;
    }
    if (Type == TEXT("variable"))
    {
        if (Token.Modifiers.Contains(TEXT("local"))) return ESyntax::LocalVariable;
        if (Token.Modifiers.Contains(TEXT("global"))) return ESyntax::GlobalVariable;
    }
    if (Type == TEXT("function")) return ESyntax::GlobalFunction;
    if (Type == TEXT("method"))
    {
        return Token.Modifiers.Contains(TEXT("static")) ? ESyntax::StaticMethod : ESyntax::Method;
    }
    if (Type == TEXT("class") || Type == TEXT("interface") || Type == TEXT("constructor")) return ESyntax::Class;
    if (Type == TEXT("struct") || Type == TEXT("union")) return ESyntax::Struct;
    if (Type == TEXT("enum")) return ESyntax::Enum;
    if (Type == TEXT("enumMember")) return ESyntax::Enumerator;
    if (Type == TEXT("typeAlias")) return ESyntax::Typedef;
    if (Type == TEXT("namespace") || Type == TEXT("module")) return ESyntax::Namespace;
    if (Type == TEXT("templateParameter") || Type == TEXT("typeParameter") || Type == TEXT("concept")) return ESyntax::TemplateParameter;
    if (Type == TEXT("macro")) return ESyntax::Macro;
    if (Type == TEXT("macroParameter")) return ESyntax::MacroParameter;
    if (Type == TEXT("attribute")) return ESyntax::Attribute;
    return ESyntax::Plain;
}

struct FKeywordKeyFuncs : DefaultKeyFuncs<FStringView>
{
    static bool Matches(FStringView Left, FStringView Right)
    {
        return Left.Equals(Right, ESearchCase::CaseSensitive);
    }
};

bool IsKeyword(FStringView Word)
{
    static const TSet<FStringView, FKeywordKeyFuncs> Keywords {
        TEXT("alignas"), TEXT("alignof"), TEXT("and"), TEXT("and_eq"), TEXT("asm"), TEXT("auto"),
        TEXT("bitand"), TEXT("bitor"), TEXT("bool"), TEXT("break"), TEXT("case"), TEXT("catch"),
        TEXT("char"), TEXT("char8_t"), TEXT("char16_t"), TEXT("char32_t"), TEXT("class"), TEXT("compl"),
        TEXT("concept"), TEXT("const"), TEXT("const_cast"), TEXT("consteval"), TEXT("constexpr"),
        TEXT("constinit"), TEXT("continue"), TEXT("co_await"), TEXT("co_return"), TEXT("co_yield"),
        TEXT("decltype"), TEXT("default"), TEXT("delete"), TEXT("do"), TEXT("double"), TEXT("dynamic_cast"),
        TEXT("else"), TEXT("enum"), TEXT("explicit"), TEXT("export"), TEXT("extern"), TEXT("false"),
        TEXT("float"), TEXT("for"), TEXT("friend"), TEXT("goto"), TEXT("if"), TEXT("inline"),
        TEXT("int"), TEXT("long"), TEXT("mutable"), TEXT("namespace"), TEXT("new"), TEXT("noexcept"),
        TEXT("not"), TEXT("not_eq"), TEXT("nullptr"), TEXT("operator"), TEXT("or"), TEXT("or_eq"),
        TEXT("private"), TEXT("protected"), TEXT("public"), TEXT("register"), TEXT("reinterpret_cast"),
        TEXT("requires"), TEXT("return"), TEXT("short"), TEXT("signed"), TEXT("sizeof"), TEXT("static"),
        TEXT("static_assert"), TEXT("static_cast"), TEXT("struct"), TEXT("switch"), TEXT("template"),
        TEXT("this"), TEXT("thread_local"), TEXT("throw"), TEXT("true"), TEXT("try"), TEXT("typedef"),
        TEXT("typeid"), TEXT("typename"), TEXT("union"), TEXT("unsigned"), TEXT("using"), TEXT("virtual"),
        TEXT("void"), TEXT("volatile"), TEXT("wchar_t"), TEXT("while"), TEXT("xor"), TEXT("xor_eq")
    };
    return Keywords.Contains(Word);
}

bool IsIdentifierStart(TCHAR Character)
{
    return FChar::IsAlpha(Character) || Character == TEXT('_') || Character >= 128;
}

bool IsIdentifierPart(TCHAR Character)
{
    return IsIdentifierStart(Character) || FChar::IsDigit(Character);
}

void AddToken(FTokens& Tokens, int32 Begin, int32 End, ESyntax Syntax)
{
    if (Begin < End)
    {
        if (!Tokens.IsEmpty() && Tokens.Last().End == Begin && Tokens.Last().Syntax == Syntax)
        {
            Tokens.Last().End = End;
        }
        else
        {
            Tokens.Add({Begin, End, Syntax});
        }
    }
}

bool IsQuote(TCHAR Character)
{
    return Character == TEXT('"') || Character == TEXT('\'');
}

int32 FindQuote(FStringView Text, int32 Begin, bool& bRaw)
{
    int32 Position = Begin;
    if (Text.Mid(Position).StartsWith(TEXT("u8")))
    {
        Position += 2;
    }
    else if (Text[Position] == TEXT('u') || Text[Position] == TEXT('U') || Text[Position] == TEXT('L'))
    {
        ++Position;
    }

    bRaw = Position + 1 < Text.Len() && Text[Position] == TEXT('R') && Text[Position + 1] == TEXT('"');
    if (bRaw)
    {
        return Position + 1;
    }
    return Position < Text.Len() && IsQuote(Text[Position]) ? Position : INDEX_NONE;
}

int32 FindRawBody(FStringView Line, int32 Begin)
{
    for (int32 Offset = Begin; Offset < Line.Len() && Offset - Begin <= 16; ++Offset)
    {
        const TCHAR Character = Line[Offset];
        if (Character == TEXT('('))
        {
            return Offset;
        }
        if (Character < TEXT('!') || Character > TEXT('~') || Character == TEXT(')') || Character == TEXT('\\'))
        {
            break;
        }
    }
    return INDEX_NONE;
}

int32 ReadEscape(FStringView Line, int32 AfterSlash)
{
    if (AfterSlash == Line.Len())
    {
        return AfterSlash;
    }

    int32 End = AfterSlash + 1;
    const TCHAR Escape = Line[AfterSlash];
    if (Escape == TEXT('x') || Escape == TEXT('u') || Escape == TEXT('U'))
    {
        const int32 ExtraDigits = Escape == TEXT('x') ? Line.Len() : (Escape == TEXT('u') ? 4 : 8);
        const int32 Limit = End + FMath::Min(ExtraDigits, Line.Len() - End);
        while (End < Limit && FChar::IsHexDigit(Line[End]))
        {
            ++End;
        }
    }
    else if (Escape >= TEXT('0') && Escape <= TEXT('7'))
    {
        while (End - AfterSlash < 3 && End < Line.Len() && Line[End] >= TEXT('0') && Line[End] <= TEXT('7'))
        {
            ++End;
        }
    }
    return End;
}

int32 ReadNumber(FStringView Line, int32 Begin)
{
    int32 End = Begin + 1;
    while (End < Line.Len())
    {
        const TCHAR Character = Line[End];
        const TCHAR Previous = Line[End - 1];
        const bool bExponent = Previous == TEXT('e') || Previous == TEXT('E') || Previous == TEXT('p') || Previous == TEXT('P');
        if (!IsIdentifierPart(Character) && Character != TEXT('.')
            && !(Character == TEXT('\'') && End + 1 < Line.Len() && IsIdentifierPart(Line[End + 1]))
            && !(bExponent && (Character == TEXT('+') || Character == TEXT('-'))))
        {
            break;
        }
        ++End;
    }
    return End;
}

class FCppLexer
{
public:
    void ReadLine(FStringView Line, FTokens& Tokens, bool bAtCaret = false);
    bool IsCode() const { return Context == EContext::Code; }

    bool HasSameState(const FCppLexer& Other) const
    {
        return Context == Other.Context && bContinuedDirective == Other.bContinuedDirective &&
            (Context != EContext::QuotedLiteral || ClosingQuote == Other.ClosingQuote) &&
            (Context != EContext::RawLiteral || RawEnd == Other.RawEnd ||
                RawEnd->Equals(*Other.RawEnd, ESearchCase::CaseSensitive));
    }

private:
    int32 ReadCodeToken(FStringView Line, int32 Begin, bool& bCanStartDirective, bool& bDirective, FTokens& Tokens);

    EContext Context = EContext::Code;
    TCHAR ClosingQuote = 0;
    TSharedPtr<const FString> RawEnd;
    bool bContinuedDirective = false;
};

int32 FCppLexer::ReadCodeToken(FStringView Line, int32 Begin, bool& bCanStartDirective, bool& bDirective, FTokens& Tokens)
{
    const TCHAR Character = Line[Begin];
    const TCHAR Next = Begin + 1 < Line.Len() ? Line[Begin + 1] : 0;
    int32 End = Begin + 1;
    ESyntax Syntax = ESyntax::Plain;

    if (Character == TEXT('/') && (Next == TEXT('/') || Next == TEXT('*')))
    {
        Context = Next == TEXT('/') ? EContext::SplicedComment : EContext::BlockComment;
        AddToken(Tokens, Begin, Begin + 2, Next == TEXT('/') ? ESyntax::LineComment : ESyntax::BlockComment);
        return Begin + 2;
    }
    if (FChar::IsWhitespace(Character))
    {
        AddToken(Tokens, Begin, End, ESyntax::Plain);
        return End;
    }
    const bool bStartsDirective = bCanStartDirective && Character == TEXT('#');
    bCanStartDirective = false;
    if (bStartsDirective)
    {
        bDirective = true;
        while (End < Line.Len() && FChar::IsWhitespace(Line[End]))
        {
            ++End;
        }
        const int32 NameStart = End;
        while (End < Line.Len() && IsIdentifierPart(Line[End]))
        {
            ++End;
        }
        AddToken(Tokens, Begin, End, ESyntax::Directive);

        const FStringView Name = Line.Mid(NameStart, End - NameStart);
        if (Name.Equals(TEXT("include")) || Name.Equals(TEXT("include_next")) || Name.Equals(TEXT("import")))
        {
            int32 HeaderStart = End;
            while (HeaderStart < Line.Len() && FChar::IsWhitespace(Line[HeaderStart]))
            {
                ++HeaderStart;
            }
            if (HeaderStart < Line.Len() && Line[HeaderStart] == TEXT('<'))
            {
                const int32 Closing = Line.Find(TEXT(">"), HeaderStart + 1);
                const int32 HeaderEnd = Closing == INDEX_NONE ? Line.Len() : Closing + 1;
                AddToken(Tokens, End, HeaderStart, ESyntax::Plain);
                AddToken(Tokens, HeaderStart, HeaderEnd, ESyntax::Literal);
                return HeaderEnd;
            }
        }
        return End;
    }

    bool bRaw = false;
    const int32 Quote = FindQuote(Line, Begin, bRaw);
    if (Quote != INDEX_NONE)
    {
        const int32 RawBody = bRaw ? FindRawBody(Line, Quote + 1) : INDEX_NONE;
        if (RawBody != INDEX_NONE)
        {
            Context = EContext::RawLiteral;
            RawEnd = MakeShared<FString>(TEXT(")") + FString(RawBody - Quote - 1, Line.GetData() + Quote + 1) + TEXT("\""));
            AddToken(Tokens, Begin, RawBody + 1, ESyntax::Literal);
            return RawBody + 1;
        }
        if (!bRaw)
        {
            Context = EContext::QuotedLiteral;
            ClosingQuote = Line[Quote];
            AddToken(Tokens, Begin, Quote + 1, ESyntax::Literal);
            return Quote + 1;
        }
        // A raw string without a valid delimiter can be incomplete while typing.
    }

    if (IsIdentifierStart(Character))
    {
        while (End < Line.Len() && IsIdentifierPart(Line[End]))
        {
            ++End;
        }
        Syntax = IsKeyword(Line.Mid(Begin, End - Begin)) ? ESyntax::Keyword : ESyntax::Plain;
    }
    else if (FChar::IsDigit(Character) || (Character == TEXT('.') && FChar::IsDigit(Next)))
    {
        End = ReadNumber(Line, Begin);
        Syntax = ESyntax::Number;
    }
    AddToken(Tokens, Begin, End, Syntax);
    return End;
}

void FCppLexer::ReadLine(FStringView Line, FTokens& Tokens, bool bAtCaret)
{
    bool bCanStartDirective = !bContinuedDirective && Context != EContext::RawLiteral && Context != EContext::QuotedLiteral;
    bool bDirective = bContinuedDirective;
    int32 Begin = 0;
    while (Begin < Line.Len())
    {
        int32 End = Begin;
        switch (Context)
        {
        case EContext::Code:
            End = ReadCodeToken(Line, Begin, bCanStartDirective, bDirective, Tokens);
            break;
        case EContext::BlockComment:
        {
            const int32 Closing = Line.Find(TEXT("*/"), Begin);
            End = Closing == INDEX_NONE ? Line.Len() : Closing + 2;
            AddToken(Tokens, Begin, End, ESyntax::BlockComment);
            if (Closing != INDEX_NONE)
            {
                Context = EContext::Code;
            }
            break;
        }
        case EContext::SplicedComment:
            End = Line.Len();
            AddToken(Tokens, Begin, End, ESyntax::LineComment);
            break;
        case EContext::QuotedLiteral:
            if (Line[Begin] == TEXT('\\'))
            {
                End = ReadEscape(Line, Begin + 1);
                AddToken(Tokens, Begin, End, ESyntax::Escape);
            }
            else
            {
                while (End < Line.Len() && Line[End] != TEXT('\\'))
                {
                    if (Line[End++] == ClosingQuote)
                    {
                        Context = EContext::Code;
                        break;
                    }
                }
                AddToken(Tokens, Begin, End, ESyntax::Literal);
            }
            break;
        case EContext::RawLiteral:
        {
            const int32 Closing = Line.Find(FStringView(*RawEnd), Begin);
            End = Closing == INDEX_NONE ? Line.Len() : Closing + RawEnd->Len();
            AddToken(Tokens, Begin, End, ESyntax::Literal);
            if (Closing != INDEX_NONE)
            {
                Context = EContext::Code;
                RawEnd.Reset();
            }
            break;
        }
        }
        Begin = End;
    }

    if (bAtCaret) return;
    const bool bSpliced = !Line.IsEmpty() && Line[Line.Len() - 1] == TEXT('\\');
    if (!bSpliced && (Context == EContext::QuotedLiteral || Context == EContext::SplicedComment))
    {
        Context = EContext::Code;
    }
    bContinuedDirective = bDirective && bSpliced;
}

class FCppLexicalCache
{
public:
    int32 Update(const FString& Source, const TArray<FTextRange>& Ranges, FTextRange* ChangedLines = nullptr);
    bool IsCode(int32 Line, FStringView BeforeCaret) const
    {
        if (Line < 0 || Line > Lines.Num()) return false;
        FCppLexer Lexer = Line ? Lines[Line - 1].OutgoingState : FCppLexer();
        FTokens Scratch;
        Lexer.ReadLine(BeforeCaret, Scratch, true);
        return Lexer.IsCode();
    }
    const TArray<FToken>& GetTokens(int32 LineIndex) const { return Lines[LineIndex].Tokens; }

private:
    struct FLexicalLine
    {
        TArray<FToken> Tokens;
        FCppLexer OutgoingState;
    };

    FString PreviousSource;
    TArray<FTextRange> PreviousRanges;
    TArray<FLexicalLine> Lines;
};

int32 FCppLexicalCache::Update(const FString& Source, const TArray<FTextRange>& Ranges, FTextRange* ChangedLines)
{
    const int32 OldCount = Lines.Num();
    const int32 NewCount = Ranges.Num();
    if (OldCount == NewCount && PreviousSource.Equals(Source, ESearchCase::CaseSensitive))
    {
        return 0;
    }

    const FStringView OldText(PreviousSource);
    const FStringView NewText(Source);
    const auto LineMatches = [&](int32 OldIndex, int32 NewIndex)
    {
        const FTextRange& Old = PreviousRanges[OldIndex];
        const FTextRange& New = Ranges[NewIndex];
        return OldText.Mid(Old.BeginIndex, Old.Len()).Equals(NewText.Mid(New.BeginIndex, New.Len()),
            ESearchCase::CaseSensitive);
    };

    const int32 SharedCount = FMath::Min(OldCount, NewCount);
    int32 Prefix = 0;
    while (Prefix < SharedCount && LineMatches(Prefix, Prefix))
    {
        ++Prefix;
    }
    int32 Suffix = 0;
    while (Suffix < SharedCount - Prefix && LineMatches(OldCount - 1 - Suffix, NewCount - 1 - Suffix))
    {
        ++Suffix;
    }

    const int32 OldSuffixBegin = OldCount - Suffix;
    const int32 NewSuffixBegin = NewCount - Suffix;
    FCppLexer Incoming = Prefix > 0 ? Lines[Prefix - 1].OutgoingState : FCppLexer();
    FCppLexer OldSuffixIncoming = OldSuffixBegin > 0 ? Lines[OldSuffixBegin - 1].OutgoingState : FCppLexer();
    // Preserve the matching suffix and move it only when lines were added or removed.
    if (NewCount < OldCount)
    {
        Lines.RemoveAt(NewSuffixBegin, OldCount - NewCount, EAllowShrinking::No);
    }
    else if (NewCount > OldCount)
    {
        Lines.InsertDefaulted(OldSuffixBegin, NewCount - OldCount);
    }

    int32 Relexed = 0;
    FTokens Scratch;
    const auto RelexLine = [&](int32 Index)
    {
        const FTextRange& Range = Ranges[Index];
        Scratch.Reset();
        Incoming.ReadLine(NewText.Mid(Range.BeginIndex, Range.Len()), Scratch);
        FLexicalLine& Line = Lines[Index];
        Line.Tokens.Reset(Scratch.Num());
        Line.Tokens.Append(Scratch);
        Line.OutgoingState = Incoming;
        ++Relexed;
    };
    for (int32 Index = Prefix; Index < NewSuffixBegin; ++Index)
    {
        RelexLine(Index);
    }

    // Once the incoming state matches, the remaining equal line text necessarily produces
    // the cached tokens and states. This also handles edits to CRLF without re-lexing.
    for (int32 Index = NewSuffixBegin; Index < NewCount && !Incoming.HasSameState(OldSuffixIncoming); ++Index)
    {
        OldSuffixIncoming = Lines[Index].OutgoingState;
        RelexLine(Index);
    }
    // Preserve a full pass on line splits/joins, where Slate can replace
    // adjacent runs even if their text still matches the old suffix.
    if (ChangedLines && OldCount == NewCount && Relexed > 0)
        *ChangedLines = FTextRange(Prefix, Prefix + Relexed);
    PreviousSource = Source;
    PreviousRanges = Ranges;
    return Relexed;
}

void ApplyOverlay(FTokens& Tokens, const FTokens& Overlay)
{
    if (Overlay.IsEmpty())
    {
        return;
    }

    FTokens Merged;
    int32 OverlayIndex = 0;
    for (const FToken& Base : Tokens)
    {
        int32 Begin = Base.Begin;
        while (Begin < Base.End && OverlayIndex < Overlay.Num())
        {
            const FToken& Top = Overlay[OverlayIndex];
            if (Top.Begin >= Base.End)
            {
                break;
            }
            if (Top.End <= Begin)
            {
                ++OverlayIndex;
                continue;
            }
            const int32 Start = FMath::Max(Begin, Top.Begin);
            const int32 End = FMath::Min(Base.End, Top.End);
            AddToken(Merged, Begin, Start, Base.Syntax);
            AddToken(Merged, Start, End, Top.Syntax);
            Begin = End;
        }
        AddToken(Merged, Begin, Base.End, Base.Syntax);
    }
    Tokens = MoveTemp(Merged);
}

void CollectLineRanges(const TArray<FTextRange>& Ranges, const FTextRange& LineRange,
    int32& Index, ESyntax Syntax, FTokens& Tokens)
{
    Tokens.Reset();
    while (Index < Ranges.Num() && Ranges[Index].BeginIndex < LineRange.EndIndex)
    {
        const FTextRange& Range = Ranges[Index++];
        if (Range.BeginIndex >= LineRange.BeginIndex && Range.EndIndex <= LineRange.EndIndex)
        {
            AddToken(Tokens, Range.BeginIndex - LineRange.BeginIndex, Range.EndIndex - LineRange.BeginIndex, Syntax);
        }
    }
}

void MaskInactiveMacroArguments(FTokens& Inactive, TArrayView<const FTextRange> ActiveArguments,
    const FTextRange& Line, int32& ArgumentIndex)
{
    if (Inactive.IsEmpty() || ArgumentIndex >= ActiveArguments.Num())
    {
        return;
    }

    FTokens Filtered;
    for (const FToken& Token : Inactive)
    {
        int32 Begin = Line.BeginIndex + Token.Begin;
        const int32 End = Line.BeginIndex + Token.End;
        while (ArgumentIndex < ActiveArguments.Num())
        {
            const FTextRange& Arguments = ActiveArguments[ArgumentIndex];
            if (Arguments.EndIndex <= Begin)
            {
                ++ArgumentIndex;
                continue;
            }
            if (Arguments.BeginIndex >= End)
            {
                break;
            }
            AddToken(Filtered, Begin - Line.BeginIndex, Arguments.BeginIndex - Line.BeginIndex, ESyntax::Inactive);
            Begin = FMath::Max(Begin, Arguments.EndIndex);
            if (Begin >= End)
            {
                break;
            }
        }
        AddToken(Filtered, Begin - Line.BeginIndex, End - Line.BeginIndex, ESyntax::Inactive);
    }
    Inactive = MoveTemp(Filtered);
}

bool IsSameSource(FStringView LayoutText, FStringView NormalizedText)
{
    int32 Offset = 0;
    for (int32 Index = 0; Index < LayoutText.Len(); ++Index)
    {
        TCHAR Character = LayoutText[Index];
        if (Character == TEXT('\r'))
        {
            if (Index + 1 < LayoutText.Len() && LayoutText[Index + 1] == TEXT('\n'))
            {
                ++Index;
            }
            Character = TEXT('\n');
        }
        if (Offset == NormalizedText.Len() || NormalizedText[Offset++] != Character)
        {
            return false;
        }
    }
    return Offset == NormalizedText.Len();
}

struct FSourcePosition
{
    int32 Line = 0;
    int32 Column = 0;
};

FSourcePosition AdvancePosition(FStringView Text, int32 Begin, int32 End, FSourcePosition Position = {})
{
    for (int32 Index = Begin; Index < End; ++Index)
    {
        if (Text[Index] == TEXT('\n'))
        {
            ++Position.Line;
            Position.Column = 0;
        }
        else
        {
            ++Position.Column;
        }
    }
    return Position;
}

int32 FindLineStart(FStringView Text, int32 Position)
{
    while (Position > 0 && Text[Position - 1] != TEXT('\n'))
    {
        --Position;
    }
    return Position;
}

bool TouchesPreprocessorDirective(FStringView Text, int32 Begin, int32 End)
{
    int32 Start = FindLineStart(Text, Begin);
    while (Start >= 2 && Text[Start - 2] == TEXT('\\'))
    {
        Start = FindLineStart(Text, Start - 1);
    }
    for (int32 Index = Start; Index < Text.Len() && Index <= End;)
    {
        while (Index < Text.Len() && Text[Index] != TEXT('\n') && FChar::IsWhitespace(Text[Index]))
        {
            ++Index;
        }
        if (Index < Text.Len() && Text[Index] == TEXT('#'))
        {
            return true;
        }
        while (Index < Text.Len() && Text[Index] != TEXT('\n'))
        {
            ++Index;
        }
        ++Index;
    }
    return false;
}

int32 LexicalStyleAt(const FTokens& Tokens, int32 Offset, int32& Index)
{
    while (Index < Tokens.Num() && Tokens[Index].End <= Offset)
    {
        ++Index;
    }
    return Index < Tokens.Num() && Tokens[Index].Begin <= Offset
        ? static_cast<int32>(Tokens[Index].Syntax) : INDEX_NONE;
}

bool JoinsIdentifier(FStringView Line, int32 Begin, int32 End)
{
    return (Begin > 0 && IsIdentifierPart(Line[Begin - 1]) && IsIdentifierPart(Line[Begin])) ||
        (End < Line.Len() && IsIdentifierPart(Line[End - 1]) && IsIdentifierPart(Line[End]));
}
}

FCppSyntaxMarshaller::FCppSyntaxMarshaller()
    : LexicalCache(MakeUnique<CppSyntax::FCppLexicalCache>())
{
}

FCppSyntaxMarshaller::~FCppSyntaxMarshaller() = default;

bool FCppSyntaxMarshaller::SetSemanticTokens(const TArray<FCliceSemanticToken>& Tokens, const FString& Source)
{
    TArray<FStyledSemanticToken> Incoming;
    Incoming.Reserve(Tokens.Num());
    for (const FCliceSemanticToken& Token : Tokens)
    {
        const CppSyntax::ESyntax Style = CppSyntax::ClassifySemanticToken(Token);
        if (Style != CppSyntax::ESyntax::Plain && Token.Line >= 0 && Token.Character >= 0 && Token.Length > 0
            && Token.Length <= MAX_int32 - Token.Character)
        {
            Incoming.Add({Token.Line, Token.Character, Token.Length, static_cast<uint8>(Style)});
        }
    }
    Incoming.StableSort([](const FStyledSemanticToken& Left, const FStyledSemanticToken& Right)
    {
        return Left.Line == Right.Line ? Left.Character < Right.Character : Left.Line < Right.Line;
    });

    bool bSameHighlights = Incoming.Num() == SemanticTokens.Num()
        && (Incoming.IsEmpty() || SemanticSource.Equals(Source, ESearchCase::CaseSensitive));
    for (int32 Index = 0; bSameHighlights && Index < Incoming.Num(); ++Index)
    {
        const FStyledSemanticToken& Current = SemanticTokens[Index];
        const FStyledSemanticToken& Updated = Incoming[Index];
        bSameHighlights = Updated.Line == Current.Line && Updated.Character == Current.Character
            && Updated.Length == Current.Length && Updated.Style == Current.Style;
    }
    bRemappedSemanticTokens = false;
    if (bSameHighlights)
    {
        return false;
    }

    SemanticTokens = MoveTemp(Incoming);
    SemanticSource = SemanticTokens.IsEmpty() ? FString() : Source;
    MakeDirty();
    return true;
}

bool FCppSyntaxMarshaller::RemapSemanticTokens(const FString& SourceString)
{
    using namespace CppSyntax;

    if (SemanticTokens.IsEmpty() || IsSameSource(SourceString, SemanticSource))
    {
        return false;
    }

    FString NewSource = SourceString;
    NewSource.ReplaceInline(TEXT("\r\n"), TEXT("\n"), ESearchCase::CaseSensitive);
    NewSource.ReplaceInline(TEXT("\r"), TEXT("\n"), ESearchCase::CaseSensitive);

    // Slate gives the marshaller a snapshot even for Undo and IME edits. Use the unchanged
    // prefix and suffix, and conservatively discard the intervening span for compound edits.
    int32 Begin = 0;
    const int32 ShorterLength = FMath::Min(SemanticSource.Len(), NewSource.Len());
    while (Begin < ShorterLength && SemanticSource[Begin] == NewSource[Begin])
    {
        ++Begin;
    }
    int32 OldEnd = SemanticSource.Len();
    int32 NewEnd = NewSource.Len();
    while (OldEnd > Begin && NewEnd > Begin && SemanticSource[OldEnd - 1] == NewSource[NewEnd - 1])
    {
        --OldEnd;
        --NewEnd;
    }

    const FSourcePosition Start = AdvancePosition(SemanticSource, 0, Begin);
    const FSourcePosition OldFinish = AdvancePosition(SemanticSource, Begin, OldEnd, Start);
    const FSourcePosition NewFinish = AdvancePosition(NewSource, Begin, NewEnd, Start);
    const bool bChangedDirective = TouchesPreprocessorDirective(SemanticSource, Begin, OldEnd)
        || TouchesPreprocessorDirective(NewSource, Begin, NewEnd);

    for (FStyledSemanticToken& Token : SemanticTokens)
    {
        if (bChangedDirective && Token.Style == static_cast<uint8>(ESyntax::Inactive))
        {
            Token.Length = 0;
            continue;
        }

        if (Token.Line < Start.Line || (Token.Line == Start.Line && Token.Character + Token.Length <= Start.Column))
        {
            if (Token.Line == Start.Line && Token.Character + Token.Length == Start.Column
                && Token.Style == static_cast<uint8>(ESyntax::OverloadedOperator))
            {
                Token.Length = 0;
            }
            continue;
        }
        if (Token.Line < OldFinish.Line || (Token.Line == OldFinish.Line && Token.Character < OldFinish.Column))
        {
            Token.Length = 0;
            continue;
        }

        if (Token.Line == OldFinish.Line)
        {
            if (Token.Character == OldFinish.Column && Token.Style == static_cast<uint8>(ESyntax::OverloadedOperator))
            {
                Token.Length = 0;
                continue;
            }
            Token.Character += NewFinish.Column - OldFinish.Column;
        }
        Token.Line += NewFinish.Line - OldFinish.Line;
    }
    SemanticTokens.RemoveAll([](const FStyledSemanticToken& Token) { return Token.Length <= 0; });
    SemanticSource = SemanticTokens.IsEmpty() ? FString() : MoveTemp(NewSource);
    bRemappedSemanticTokens = true;
    return bChangedDirective;
}

bool FCppSyntaxMarshaller::IsCode(int32 Line, FStringView BeforeCaret) const
{
    return LexicalCache->IsCode(Line, BeforeCaret);
}

void FCppSyntaxMarshaller::SetText(const FString& SourceString, FTextLayout& TargetTextLayout)
{
    BuildStyles(SourceString, TargetTextLayout, false);
}

void FCppSyntaxMarshaller::RefreshStyles(const FString& Source, FTextLayout& Layout)
{
    BuildStyles(Source, Layout, true);
}

void FCppSyntaxMarshaller::BuildStyles(const FString& SourceString, FTextLayout& TargetTextLayout, bool bPatch)
{
    using namespace CppSyntax;

    const bool bDirectiveChanged = RemapSemanticTokens(SourceString);
    const bool bLocalPatch = bPatch && !IsDirty() && !bHadReflection && !bDirectiveChanged;
    if (bPatch) ClearDirty();
    const FTextBlockStyle& DefaultStyle = static_cast<FSlateTextLayout&>(TargetTextLayout).GetDefaultTextStyle();
    TArray<FTextBlockStyle, TInlineAllocator<StyleCount>> Styles;
    const FHighlightSettings& Settings = FHighlightSettings::Get();
    for (const FSyntaxStyle& Spec : Settings.Styles)
    {
        FTextBlockStyle& Style = Styles.Emplace_GetRef(DefaultStyle);
        Style.SetColorAndOpacity(FLinearColor(FColor(Spec.Color)));
        if (Spec.Emphasis & Italic)
        {
            Style.Font.SkewAmount = 0.17f;
        }
    }

    TArray<FTextRange> LineRanges;
    FTextRange::CalculateLineRangesFromString(SourceString, LineRanges);
    const auto& Models = TargetTextLayout.GetLineModels();
    if (bPatch && Models.Num() != LineRanges.Num())
    {
        MakeDirty();
        return;
    }
    // Cloning or splitting a Slate run preserves its name. Compare against the actual
    // runs (including edits made by paste, selection replacement or an IME).
    static const auto Names = []
    {
        TArray<FString> Result;
        Result.Reserve(StyleCount);
        for (int32 Index = 0; Index < StyleCount; ++Index)
            Result.Add(FString::Printf(TEXT("cpp.%d"), Index));
        return Result;
    }();
    FTextRange DirtyLines(0, LineRanges.Num());
    LexicalCache->Update(SourceString, LineRanges, bLocalPatch ? &DirtyLines : nullptr);
    TArray<FTextRange> ReflectionRanges;
    TArray<FCppReflectionInvocation> Invocations;
    // Reflection arguments may span unrelated lines. In their presence
    // a full pass also handles changes to parentheses before a specifier.
    if (FCString::Strchr(*SourceString, TEXT('U')))
        FindReflectionSyntaxRanges(SourceString, ReflectionRanges, Invocations);
    bHadReflection = !Invocations.IsEmpty();
    if (bHadReflection) DirtyLines = FTextRange(0, LineRanges.Num());

    FTokens Tokens;
    FTokens Overlay;
    FTokens Macros;
    FTokens Inactive;
    TArray<FTextRange> ActiveArguments;
    int32 SemanticIndex = 0;
    while (SemanticIndex < SemanticTokens.Num() && SemanticTokens[SemanticIndex].Line < DirtyLines.BeginIndex)
        ++SemanticIndex;
    int32 ReflectionIndex = 0;
    int32 MacroIndex = 0;
    int32 ArgumentIndex = 0;
    TArray<FTextLayout::FNewLineData> Lines;
    if (!bPatch) Lines.Reserve(LineRanges.Num());
    // A large paste or a new block comment can change thousands of runs.
    // Bound per-run edits, letting Slate do one bulk refresh on the next tick.
    int32 RunsRemaining = 96;
    for (int32 LineIndex = DirtyLines.BeginIndex; LineIndex < DirtyLines.EndIndex; ++LineIndex)
    {
        const FTextRange& LineRange = LineRanges[LineIndex];
        const FStringView Text = FStringView(SourceString).Mid(LineRange.BeginIndex, LineRange.Len());
        Tokens.Append(LexicalCache->GetTokens(LineIndex));

        Overlay.Reset();
        Inactive.Reset();
        int32 LexicalIndex = 0;
        while (SemanticIndex < SemanticTokens.Num() && SemanticTokens[SemanticIndex].Line <= LineIndex)
        {
            FStyledSemanticToken& Token = SemanticTokens[SemanticIndex++];
            if (Token.Line != LineIndex || Token.Character >= LineRange.Len() || Token.Length > LineRange.Len() - Token.Character)
            {
                Token.Length = 0;
                continue;
            }

            const ESyntax Syntax = static_cast<ESyntax>(Token.Style);
            const int32 End = Token.Character + Token.Length;
            const int32 FirstLexicalStyle = LexicalStyleAt(Tokens, Token.Character, LexicalIndex);
            const int32 LastLexicalStyle = LexicalStyleAt(Tokens, End - 1, LexicalIndex);
            if (bRemappedSemanticTokens)
            {
                const int32 PlainStyle = static_cast<int32>(ESyntax::Plain);
                const int32 ExpectedFirst = Token.FirstLexicalStyle == INDEX_NONE ? PlainStyle : Token.FirstLexicalStyle;
                const int32 ExpectedLast = Token.LastLexicalStyle == INDEX_NONE ? PlainStyle : Token.LastLexicalStyle;
                const bool bChangedContext = FirstLexicalStyle != ExpectedFirst || LastLexicalStyle != ExpectedLast;
                const bool bMergedIdentifier = Syntax != ESyntax::Inactive && Syntax != ESyntax::OverloadedOperator
                    && JoinsIdentifier(Text, Token.Character, End);
                if (bChangedContext || bMergedIdentifier)
                {
                    Token.Length = 0;
                    continue;
                }
            }
            Token.FirstLexicalStyle = FirstLexicalStyle;
            Token.LastLexicalStyle = LastLexicalStyle;
            // Keep tracking token positions while hidden so re-enabling is immediate.
            if (Settings.bSemantic)
                AddToken(Syntax == ESyntax::Inactive ? Inactive : Overlay, Token.Character, End, Syntax);
        }
        Macros.Reset();
        while (MacroIndex < Invocations.Num() && Invocations[MacroIndex].Name.BeginIndex < LineRange.EndIndex)
        {
            const FCppReflectionInvocation& Invocation = Invocations[MacroIndex++];
            const int32 Begin = Invocation.Name.BeginIndex - LineRange.BeginIndex;
            const int32 End = Invocation.Name.EndIndex - LineRange.BeginIndex;
            AddToken(Macros, Begin, End, ESyntax::Macro);
            // clice marks tokens dropped by macro expansion as inactive too. Only a confirmed
            // active macro name lets its arguments keep their source-level styling.
            if (Invocation.End > Invocation.Name.EndIndex && Overlay.ContainsByPredicate([Begin, End](const CppSyntax::FToken& Token)
            {
                return Token.Syntax == ESyntax::Macro && Token.Begin <= Begin && Token.End >= End;
            }))
            {
                ActiveArguments.Emplace(Invocation.Name.EndIndex, Invocation.End);
            }
        }
        ApplyOverlay(Tokens, Overlay);
        ApplyOverlay(Tokens, Macros);
        CollectLineRanges(ReflectionRanges, LineRange, ReflectionIndex, ESyntax::Reflection, Overlay);
        ApplyOverlay(Tokens, Overlay);
        MaskInactiveMacroArguments(Inactive, ActiveArguments, LineRange, ArgumentIndex);
        ApplyOverlay(Tokens, Inactive);

        // The lexer coalesces adjacent plain text. Keep tabbed indentation
        // separate so an identifier never paints at a font's raw tab advance.
        int32 IndentEnd = 0;
        bool bHasTab = false;
        while (IndentEnd < Text.Len() && (Text[IndentEnd] == ' ' || Text[IndentEnd] == '\t'))
            bHasTab |= Text[IndentEnd++] == '\t';
        if (bHasTab)
        {
            int32 Skip = 0;
            while (Skip < Tokens.Num() && Tokens[Skip].End <= IndentEnd) ++Skip;
            if (Skip) Tokens.RemoveAt(0, Skip, EAllowShrinking::No);
            if (!Tokens.IsEmpty()) Tokens[0].Begin = IndentEnd;
            Tokens.Insert(FToken{0, IndentEnd, ESyntax::Plain}, 0);
        }
        const auto RunName = [&](const FToken& T) -> const FString&
        {
            static const FString TabName(TEXT("cpp.indent"));
            return bHasTab && T.Begin == 0 ? TabName : Names[static_cast<int32>(T.Syntax)];
        };

        if (bPatch)
        {
            const auto& Model = Models[LineIndex];
            if (!Text.Equals(*Model.Text, ESearchCase::CaseSensitive))
            {
                MakeDirty();
                return;
            }
            bool bSame = Model.Runs.Num() == Tokens.Num();
            for (int32 I = 0; bSame && I < Tokens.Num(); ++I)
            {
                const FToken& T = Tokens[I];
                const auto& Run = Model.Runs[I];
                const FTextRange Range = Run.GetTextRange();
                bSame = Range.BeginIndex == T.Begin && Range.EndIndex == T.End &&
                    Run.GetRun()->GetRunInfo().Name == RunName(T);
            }
            if (bSame || Text.IsEmpty())
            {
                Tokens.Reset();
                continue;
            }
            int32 End = 0;
            for (const FToken& T : Tokens)
            {
                if (T.Begin != End || T.End <= End) { MakeDirty(); return; }
                End = T.End;
            }
            RunsRemaining -= Tokens.Num();
            if (End != Text.Len() || RunsRemaining < 0)
            {
                MakeDirty();
                return;
            }
        }
        const TSharedRef<FString> Line = MakeShared<FString>(Text);
        TArray<TSharedRef<IRun>> Runs;
        if (Tokens.IsEmpty())
        {
            Runs.Add(FSlateTextRun::Create(FRunInfo(), Line, Styles[0]));
        }
        else
        {
            Runs.Reserve(Tokens.Num());
            for (const CppSyntax::FToken& Token : Tokens)
            {
                const int32 StyleIndex = static_cast<int32>(Token.Syntax);
                const FTextRange Range(Token.Begin, Token.End);
                if (bHasTab && Token.Begin == 0)
                {
                    Runs.Add(MakeShared<CppSourceText::FIndentRun>(FRunInfo(RunName(Token)), Line, Styles[StyleIndex], Range));
                }
                else if (Settings.Styles[StyleIndex].Emphasis & Bold)
                {
                    Runs.Add(MakeShared<FCppEmphasizedRun>(FRunInfo(Names[StyleIndex]), Line, Styles[StyleIndex], Range));
                }
                else
                {
                    Runs.Add(FSlateTextRun::Create(FRunInfo(Names[StyleIndex]), Line, Styles[StyleIndex], Range));
                }
            }
        }
        if (bPatch)
        {
            // The new runs own a separate snapshot until InsertAt moves them into
            // the existing model. No widget edits, undo entries or host broadcasts.
            TargetTextLayout.RemoveAt(FTextLocation(LineIndex, 0), Text.Len());
            for (int32 I = 0; I < Runs.Num(); ++I)
                TargetTextLayout.InsertAt(FTextLocation(LineIndex, Tokens[I].Begin), Runs[I]);
        }
        else
        {
            Lines.Emplace(Line, MoveTemp(Runs));
        }
        Tokens.Reset();
    }
    SemanticTokens.RemoveAll([LineCount = LineRanges.Num()](const FStyledSemanticToken& Token)
    {
        return Token.Length <= 0 || Token.Line >= LineCount;
    });
    if (SemanticTokens.IsEmpty())
    {
        SemanticSource.Reset();
    }
    if (bPatch) TargetTextLayout.UpdateIfNeeded();
    else TargetTextLayout.AddLines(Lines);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppIncrementalLexingTest, "UECppEditor.Slate.IncrementalLexing",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCppIncrementalLexingTest::RunTest(const FString& Parameters)
{
    using namespace CppSyntax;

    const auto Check = [this](FCppLexicalCache& Cache, const TCHAR* Scenario, const FString& Source, int32 ExpectedRelex)
    {
        TArray<FTextRange> Ranges;
        FTextRange::CalculateLineRangesFromString(Source, Ranges);
        const int32 Relexed = Cache.Update(Source, Ranges);
        AddInfo(FString::Printf(TEXT("%s: re-lexed %d/%d lines"), Scenario, Relexed, Ranges.Num()));
        TestEqual(FString::Printf(TEXT("%s re-lex count"), Scenario), Relexed, ExpectedRelex);

        FCppLexer ColdLexer;
        FTokens Scratch;
        const FStringView Text(Source);
        for (int32 Index = 0; Index < Ranges.Num(); ++Index)
        {
            const FTextRange& Range = Ranges[Index];
            Scratch.Reset();
            ColdLexer.ReadLine(Text.Mid(Range.BeginIndex, Range.Len()), Scratch);
            const TArray<CppSyntax::FToken>& Cached = Cache.GetTokens(Index);
            bool bEqual = Cached.Num() == Scratch.Num();
            for (int32 TokenIndex = 0; bEqual && TokenIndex < Cached.Num(); ++TokenIndex)
            {
                const CppSyntax::FToken& Left = Cached[TokenIndex];
                const CppSyntax::FToken& Right = Scratch[TokenIndex];
                bEqual = Left.Begin == Right.Begin && Left.End == Right.End && Left.Syntax == Right.Syntax;
            }
            if (!bEqual)
            {
                AddError(FString::Printf(TEXT("%s differs from cold lexing at line %d"), Scenario, Index + 1));
                break;
            }
        }
    };

    FCppLexicalCache LargeCache;
    FString Large;
    for (int32 Line = 0; Line < 1024; ++Line)
    {
        if (Line > 0)
        {
            Large.AppendChar(TEXT('\n'));
        }
        Large += FString::Printf(TEXT("int Value%d = %d;"), Line, Line);
    }
    Check(LargeCache, TEXT("1024-line initial load"), Large, 1024);
    const FString CaseEdit = Large.Replace(TEXT("int Value512"), TEXT("Int Value512"), ESearchCase::CaseSensitive);
    Check(LargeCache, TEXT("Case-sensitive one-line edit"), CaseEdit, 1);
    Check(LargeCache, TEXT("Same-source semantic refresh"), CaseEdit, 0);
    const FString CrLf = CaseEdit.Replace(TEXT("\n"), TEXT("\r\n"), ESearchCase::CaseSensitive);
    Check(LargeCache, TEXT("CRLF-only edit"), CrLf, 0);
    const FString Inserted = CrLf.Replace(TEXT("int Value20 ="), TEXT("int Added;\r\nint Value20 ="), ESearchCase::CaseSensitive);
    Check(LargeCache, TEXT("Insert one line"), Inserted, 1);
    Check(LargeCache, TEXT("Delete one line"), CrLf, 0);

    FCppLexicalCache BlockCache;
    const FString Block = TEXT("int before;\n/* opener\nint middle;\n*/\nint after;\nint tail;");
    Check(BlockCache, TEXT("Block comment initial load"), Block, 6);
    Check(BlockCache, TEXT("Block comment convergence"),
        Block.Replace(TEXT("/* opener"), TEXT("// opener"), ESearchCase::CaseSensitive), 3);

    FCppLexicalCache RawCache;
    const FString Raw = TEXT("int before;\nconst char* Raw = R\"Tag(\nraw\n)Tag\";\nint middle;\n)tag\";\nint after;");
    Check(RawCache, TEXT("Raw string initial load"), Raw, 7);
    Check(RawCache, TEXT("Case-sensitive raw delimiter convergence"),
        Raw.Replace(TEXT("R\"Tag("), TEXT("R\"tag("), ESearchCase::CaseSensitive), 5);

    FCppLexicalCache DirectiveCache;
    const FString Directive = TEXT("#define MACRO \\\n#include <source>\nint after;");
    Check(DirectiveCache, TEXT("Preprocessor continuation initial load"), Directive, 3);
    Check(DirectiveCache, TEXT("Preprocessor continuation convergence"),
        Directive.Replace(TEXT(" \\"), TEXT(""), ESearchCase::CaseSensitive), 2);
    return true;
}
#endif
