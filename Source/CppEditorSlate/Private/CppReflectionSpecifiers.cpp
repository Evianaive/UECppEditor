#include "CppReflectionSpecifiers.h"

#include "Containers/StringView.h"
#include "Misc/Char.h"

namespace
{
enum class ETokenKind : uint8
{
    End,
    Identifier,
    Literal,
    Symbol,
    MemberAccess,
    Directive,
};

struct FToken
{
    ETokenKind Kind;
    int32 Begin;
    int32 End;
    TCHAR Symbol = 0;

    bool Is(TCHAR Expected) const { return Kind == ETokenKind::Symbol && Symbol == Expected; }
};

bool IsIdentifierStart(TCHAR Character)
{
    return Character == TEXT('_') || FChar::IsAlpha(Character) || Character >= 128;
}

bool IsIdentifierCharacter(TCHAR Character)
{
    return IsIdentifierStart(Character) || FChar::IsDigit(Character);
}

bool IsNewline(TCHAR Character)
{
    return Character == TEXT('\r') || Character == TEXT('\n');
}

class FReflectionScanner
{
public:
    explicit FReflectionScanner(FStringView InSource) : Source(InSource) {}

    FStringView TextOf(const FToken& Token) const { return Source.Mid(Token.Begin, Token.End - Token.Begin); }

    FToken Read()
    {
        SkipTrivia();
        const int32 Begin = Cursor;
        if (Cursor == Source.Len())
        {
            return { ETokenKind::End, Begin, Cursor };
        }

        if (Peek() == TEXT('#') && bBeforeLineContent)
        {
            ++Cursor;
            SkipDirective();
            return { ETokenKind::Directive, Begin, Cursor };
        }
        bBeforeLineContent = false;
        return ReadToken();
    }

private:
    FStringView Source;
    int32 Cursor = 0;
    bool bBeforeLineContent = true;

    FToken ReadToken()
    {
        const int32 Begin = Cursor;
        const TCHAR Character = Source[Cursor++];
        if (Character == TEXT('"') || Character == TEXT('\''))
        {
            SkipQuoted(Character);
            return { ETokenKind::Literal, Begin, Cursor };
        }
        if (IsIdentifierStart(Character))
        {
            while (IsIdentifierCharacter(Peek()))
            {
                ++Cursor;
            }
            const FStringView Prefix = Source.Mid(Begin, Cursor - Begin);
            const TCHAR Quote = Peek();
            if (Quote == TEXT('"') && IsRawStringPrefix(Prefix))
            {
                ++Cursor;
                SkipRawString();
                return { ETokenKind::Literal, Begin, Cursor };
            }
            if ((Quote == TEXT('"') || Quote == TEXT('\'')) && IsQuotedPrefix(Prefix))
            {
                ++Cursor;
                SkipQuoted(Quote);
                return { ETokenKind::Literal, Begin, Cursor };
            }
            return { ETokenKind::Identifier, Begin, Cursor };
        }
        if (FChar::IsDigit(Character))
        {
            while (IsIdentifierCharacter(Peek()) || Peek() == TEXT('.') ||
                (Peek() == TEXT('\'') && IsIdentifierCharacter(Peek(1))))
            {
                ++Cursor;
            }
            return { ETokenKind::Literal, Begin, Cursor };
        }
        if ((Character == TEXT(':') && Peek() == TEXT(':')) || (Character == TEXT('-') && Peek() == TEXT('>')))
        {
            ++Cursor;
            return { ETokenKind::MemberAccess, Begin, Cursor };
        }
        return { Character == TEXT('.') ? ETokenKind::MemberAccess : ETokenKind::Symbol, Begin, Cursor, Character };
    }

    TCHAR Peek(int32 Distance = 0) const
    {
        return Distance < Source.Len() - Cursor ? Source[Cursor + Distance] : 0;
    }

    static bool IsRawStringPrefix(FStringView Prefix)
    {
        return Prefix.Equals(TEXT("R")) || Prefix.Equals(TEXT("u8R")) || Prefix.Equals(TEXT("uR")) ||
            Prefix.Equals(TEXT("UR")) || Prefix.Equals(TEXT("LR"));
    }

    static bool IsQuotedPrefix(FStringView Prefix)
    {
        return Prefix.Equals(TEXT("u8")) || Prefix.Equals(TEXT("u")) || Prefix.Equals(TEXT("U")) || Prefix.Equals(TEXT("L"));
    }

    void SkipTrivia()
    {
        while (Cursor < Source.Len())
        {
            const TCHAR Character = Peek();
            if (FChar::IsWhitespace(Character) || (Cursor == 0 && Character == 0xfeff))
            {
                bBeforeLineContent |= IsNewline(Character);
                ++Cursor;
            }
            else if (Character == TEXT('\\') && IsNewline(Peek(1)))
            {
                ++Cursor;
                SkipNewline();
            }
            else if (Character == TEXT('/') && Peek(1) == TEXT('/'))
            {
                Cursor += 2;
                SkipLogicalLine();
            }
            else if (Character == TEXT('/') && Peek(1) == TEXT('*'))
            {
                SkipBlockComment();
            }
            else
            {
                break;
            }
        }
    }

    void SkipBlockComment()
    {
        Cursor += 2;
        while (Cursor < Source.Len())
        {
            if (Peek() == TEXT('*') && Peek(1) == TEXT('/'))
            {
                Cursor += 2;
                return;
            }
            bBeforeLineContent |= IsNewline(Source[Cursor++]);
        }
    }

    void SkipDirective()
    {
        while (Cursor < Source.Len() && !IsNewline(Peek()))
        {
            if (Peek() == TEXT('/') && Peek(1) == TEXT('/'))
            {
                Cursor += 2;
                SkipLogicalLine();
            }
            else if (Peek() == TEXT('/') && Peek(1) == TEXT('*'))
            {
                SkipBlockComment();
            }
            else if (Peek() == TEXT('\\') && IsNewline(Peek(1)))
            {
                ++Cursor;
                SkipNewline();
            }
            else
            {
                ReadToken();
            }
        }
    }

    void SkipLogicalLine()
    {
        while (Cursor < Source.Len() && !IsNewline(Peek()))
        {
            if (Source[Cursor++] == TEXT('\\') && IsNewline(Peek()))
            {
                SkipNewline();
            }
        }
    }

    void SkipNewline()
    {
        if (Source[Cursor++] == TEXT('\r') && Peek() == TEXT('\n'))
        {
            ++Cursor;
        }
    }

    void SkipQuoted(TCHAR Quote)
    {
        while (Cursor < Source.Len() && !IsNewline(Peek()))
        {
            const TCHAR Character = Source[Cursor++];
            if (Character == Quote)
            {
                return;
            }
            if (Character == TEXT('\\') && Cursor < Source.Len())
            {
                if (IsNewline(Peek()))
                {
                    SkipNewline();
                }
                else
                {
                    ++Cursor;
                }
            }
        }
    }

    void SkipRawString()
    {
        const int32 DelimiterBegin = Cursor;
        while (Cursor < Source.Len() && Cursor - DelimiterBegin <= 16)
        {
            if (Peek() == TEXT('('))
            {
                const FStringView Delimiter = Source.Mid(DelimiterBegin, Cursor - DelimiterBegin);
                ++Cursor;
                while (Cursor < Source.Len())
                {
                    if (Source[Cursor++] == TEXT(')') && Peek(Delimiter.Len()) == TEXT('"') &&
                        Source.Mid(Cursor, Delimiter.Len()).Equals(Delimiter))
                    {
                        Cursor += Delimiter.Len() + 1;
                        return;
                    }
                }
                return;
            }
            if (FChar::IsWhitespace(Peek()) || Peek() == TEXT(')') || Peek() == TEXT('\\'))
            {
                break;
            }
            ++Cursor;
        }

        Cursor = DelimiterBegin;
        SkipQuoted(TEXT('"'));
    }
};

bool IsReflectionMacro(FStringView Name)
{
    return Name.Equals(TEXT("UCLASS")) || Name.Equals(TEXT("USTRUCT")) || Name.Equals(TEXT("UENUM")) ||
        Name.Equals(TEXT("UINTERFACE")) || Name.Equals(TEXT("UFUNCTION")) || Name.Equals(TEXT("UPROPERTY")) ||
        Name.Equals(TEXT("UDELEGATE")) || Name.Equals(TEXT("UPARAM")) || Name.Equals(TEXT("UMETA"));
}

void SkipSpecifierValue(FReflectionScanner& Scanner, FToken& Token)
{
    TArray<TCHAR, TInlineAllocator<8>> Delimiters;
    while (Token.Kind != ETokenKind::End && Token.Kind != ETokenKind::Directive && !Token.Is(TEXT(';')))
    {
        if (Token.Is(TEXT('(')))
        {
            Delimiters.Add(TEXT(')'));
        }
        else if (Token.Is(TEXT('[')))
        {
            Delimiters.Add(TEXT(']'));
        }
        else if (Token.Is(TEXT('{')))
        {
            Delimiters.Add(TEXT('}'));
        }
        else if (!Delimiters.IsEmpty() && Token.Is(Delimiters.Last()))
        {
            Delimiters.Pop(EAllowShrinking::No);
        }
        else if (Token.Is(TEXT(')')) || Token.Is(TEXT(']')) || Token.Is(TEXT('}')) ||
            (Delimiters.IsEmpty() && Token.Is(TEXT(','))))
        {
            return;
        }
        Token = Scanner.Read();
    }
}

int32 ReadSpecifiers(FReflectionScanner& Scanner, FToken& Token, TArray<FTextRange>& Ranges, bool bAllowMetadata)
{
    while (Token.Kind != ETokenKind::End && Token.Kind != ETokenKind::Directive)
    {
        if (Token.Is(TEXT(')')))
        {
            const int32 End = Token.End;
            Token = Scanner.Read();
            return End;
        }
        if (Token.Is(TEXT(',')))
        {
            Token = Scanner.Read();
            continue;
        }
        if (Token.Kind != ETokenKind::Identifier)
        {
            return INDEX_NONE;
        }

        const FToken Key = Token;
        Token = Scanner.Read();
        if (Token.Is(TEXT('=')))
        {
            Ranges.Emplace(Key.Begin, Key.End);
            Token = Scanner.Read();
            if (bAllowMetadata && Scanner.TextOf(Key).Equals(TEXT("meta"), ESearchCase::IgnoreCase) && Token.Is(TEXT('(')))
            {
                Token = Scanner.Read();
                ReadSpecifiers(Scanner, Token, Ranges, false);
            }
            else
            {
                SkipSpecifierValue(Scanner, Token);
            }
        }
        else if (Token.Is(TEXT(',')) || Token.Is(TEXT(')')) || Token.Kind == ETokenKind::End)
        {
            Ranges.Emplace(Key.Begin, Key.End);
        }
        else
        {
            return INDEX_NONE;
        }
    }
    return INDEX_NONE;
}
}

void FindReflectionSyntaxRanges(const FString& Source, TArray<FTextRange>& OutSpecifierRanges,
    TArray<FCppReflectionInvocation>& OutInvocations)
{
    OutSpecifierRanges.Reset();
    OutInvocations.Reset();

    FReflectionScanner Scanner{ FStringView(Source) };
    ETokenKind PreviousKind = ETokenKind::End;
    int32 ParenthesisDepth = 0;
    FToken Token = Scanner.Read();
    while (Token.Kind != ETokenKind::End)
    {
        if (Token.Kind == ETokenKind::Identifier && PreviousKind != ETokenKind::MemberAccess)
        {
            const FStringView Name = Scanner.TextOf(Token);
            // UPARAM belongs inside a C++ parameter list. The other annotations do not.
            if (Name.StartsWith(TEXT('U')) && (ParenthesisDepth == 0 || Name.Equals(TEXT("UPARAM"))) && IsReflectionMacro(Name))
            {
                const FToken Macro = Token;
                Token = Scanner.Read();
                PreviousKind = Macro.Kind;
                if (Token.Is(TEXT('(')))
                {
                    Token = Scanner.Read();
                    const int32 End = ReadSpecifiers(Scanner, Token, OutSpecifierRanges, true);
                    OutInvocations.Add({FTextRange(Macro.Begin, Macro.End), End});
                    PreviousKind = ETokenKind::Symbol;
                }
                continue;
            }
        }

        if (Token.Is(TEXT('(')))
        {
            ++ParenthesisDepth;
        }
        else if (Token.Is(TEXT(')')) && ParenthesisDepth > 0)
        {
            --ParenthesisDepth;
        }
        PreviousKind = Token.Kind;
        Token = Scanner.Read();
    }
}
