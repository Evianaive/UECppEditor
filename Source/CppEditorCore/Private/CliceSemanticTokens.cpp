#include "CliceSemanticTokens.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#include <initializer_list>

namespace
{
constexpr int32 MaxSemanticTokenTypes = 65536;
constexpr int32 MaxSemanticTokenModifiers = 31;

TArray<TSharedPtr<FJsonValue>> JsonNames(std::initializer_list<const TCHAR*> Names)
{
    TArray<TSharedPtr<FJsonValue>> Values;
    Values.Reserve(static_cast<int32>(Names.size()));
    for (const TCHAR* Name : Names)
    {
        Values.Add(MakeShared<FJsonValueString>(Name));
    }
    return Values;
}

bool ReadLegendNames(const FJsonObject& Legend, const TCHAR* Field, int32 MaxCount, TArray<FString>& OutNames)
{
    const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
    if (!Legend.TryGetArrayField(Field, Values) || Values->Num() > MaxCount)
    {
        return false;
    }
    OutNames.Reserve(Values->Num());
    for (const TSharedPtr<FJsonValue>& Value : *Values)
    {
        FString Name;
        if (!Value || Value->Type != EJson::String || !Value->TryGetString(Name) || Name.IsEmpty())
        {
            return false;
        }
        OutNames.Add(MoveTemp(Name));
    }
    return true;
}

bool TryReadUnsignedInteger(const TSharedPtr<FJsonValue>& Value, int32& OutNumber)
{
    // Unreal's integral JSON getters round fractional values. LSP requires exact integers.
    double Number = 0.0;
    if (!Value || Value->Type != EJson::Number || !Value->TryGetNumber(Number)
        || !(Number >= 0.0 && Number <= MAX_int32))
    {
        return false;
    }
    OutNumber = static_cast<int32>(Number);
    return static_cast<double>(OutNumber) == Number;
}

int32 FindLineEnd(const FString& Text, int32 LineStart)
{
    int32 End = LineStart;
    while (End < Text.Len() && Text[End] != TEXT('\r') && Text[End] != TEXT('\n'))
    {
        ++End;
    }
    return End;
}

bool IsCodePointBoundary(const FString& Text, int32 Offset)
{
    // On Win64, a UTF-16 character position can land inside a surrogate pair.
    return Offset == Text.Len() || (static_cast<uint32>(Text[Offset]) - 0xDC00u) > 0x3FFu;
}
}

TSharedRef<FJsonObject> FCliceSemanticTokensLegend::CreateClientCapabilities()
{
    const TSharedRef<FJsonObject> Requests = MakeShared<FJsonObject>();
    Requests->SetBoolField(TEXT("full"), true);
    Requests->SetBoolField(TEXT("range"), false);

    const TSharedRef<FJsonObject> Capabilities = MakeShared<FJsonObject>();
    Capabilities->SetObjectField(TEXT("requests"), Requests);
    Capabilities->SetArrayField(TEXT("formats"), JsonNames({TEXT("relative")}));
    Capabilities->SetBoolField(TEXT("overlappingTokenSupport"), false);
    Capabilities->SetBoolField(TEXT("multilineTokenSupport"), false);
    // Names include the custom types/modifiers advertised by clice 1.0.0.
    Capabilities->SetArrayField(TEXT("tokenTypes"), JsonNames({
        TEXT("comment"), TEXT("string"), TEXT("character"), TEXT("number"),
        TEXT("escape"), TEXT("formatSpecifier"), TEXT("keyword"), TEXT("primitive"),
        TEXT("operator"), TEXT("bracket"), TEXT("directive"), TEXT("header"),
        TEXT("namespace"), TEXT("module"), TEXT("class"), TEXT("struct"),
        TEXT("union"), TEXT("enum"), TEXT("typeAlias"), TEXT("typeParameter"),
        TEXT("templateParameter"), TEXT("concept"), TEXT("function"), TEXT("method"),
        TEXT("variable"), TEXT("parameter"), TEXT("field"), TEXT("enumMember"),
        TEXT("label"), TEXT("macro"), TEXT("macroParameter"), TEXT("attribute"),
        TEXT("unknown"), TEXT("conflict"), TEXT("plain"), TEXT("interface")
    }));
    Capabilities->SetArrayField(TEXT("tokenModifiers"), JsonNames({
        TEXT("declaration"), TEXT("definition"), TEXT("readonly"), TEXT("static"),
        TEXT("deprecated"), TEXT("abstract"), TEXT("defaultLibrary"), TEXT("documentation"),
        TEXT("modification"), TEXT("local"), TEXT("member"), TEXT("internal"),
        TEXT("global"), TEXT("template"), TEXT("dependent"), TEXT("virtual"),
        TEXT("constexpr"), TEXT("constructor"), TEXT("destructor"), TEXT("callable"),
        TEXT("controlFlow"), TEXT("userDefined"), TEXT("declarator"), TEXT("literal"),
        TEXT("affix"), TEXT("empty"), TEXT("inactive"), TEXT("operator")
    }));
    return Capabilities;
}

void FCliceSemanticTokensLegend::ReadProvider(const FJsonObject& Provider)
{
    Types.Reset();
    Modifiers.Reset();
    const TSharedPtr<FJsonValue> Full = Provider.TryGetField(TEXT("full"));
    bool bFull = false;
    if (!Full || (Full->Type != EJson::Object
        && !(Full->Type == EJson::Boolean && Full->TryGetBool(bFull) && bFull)))
    {
        return;
    }

    const TSharedPtr<FJsonObject>* Legend = nullptr;
    TArray<FString> NewTypes;
    TArray<FString> NewModifiers;
    if (Provider.TryGetObjectField(TEXT("legend"), Legend) && *Legend
        && ReadLegendNames(**Legend, TEXT("tokenTypes"), MaxSemanticTokenTypes, NewTypes)
        && ReadLegendNames(**Legend, TEXT("tokenModifiers"), MaxSemanticTokenModifiers, NewModifiers))
    {
        Types = MoveTemp(NewTypes);
        Modifiers = MoveTemp(NewModifiers);
    }
}

bool FCliceSemanticTokensLegend::Decode(const FJsonObject& Response, const FString& Text,
    TArray<FCliceSemanticToken>& OutTokens) const
{
    constexpr int32 FieldsPerToken = 5;
    const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
    if (!IsValid() || !Response.TryGetArrayField(TEXT("data"), Values) || Values->Num() % FieldsPerToken != 0)
    {
        return false;
    }

    const uint32 ModifierMask = (uint32(1) << Modifiers.Num()) - 1;
    TArray<FCliceSemanticToken> Tokens;
    Tokens.Reserve(Values->Num() / FieldsPerToken);
    int32 Line = 0;
    int32 Character = 0;
    int32 PreviousEnd = 0;
    int32 LineStart = 0;
    int32 LineEnd = FindLineEnd(Text, LineStart);
    for (int32 Index = 0; Index < Values->Num(); Index += FieldsPerToken)
    {
        int32 Fields[FieldsPerToken];
        for (int32 Field = 0; Field < FieldsPerToken; ++Field)
        {
            if (!TryReadUnsignedInteger((*Values)[Index + Field], Fields[Field]))
            {
                return false;
            }
        }
        const int32 DeltaLine = Fields[0];
        const int32 DeltaStart = Fields[1];
        const int32 Length = Fields[2];
        const int32 Type = Fields[3];
        const uint32 Flags = static_cast<uint32>(Fields[4]);
        for (int32 RemainingLines = DeltaLine; RemainingLines > 0; --RemainingLines)
        {
            if (LineEnd == Text.Len())
            {
                return false;
            }
            LineStart = LineEnd + 1;
            if (Text[LineEnd] == TEXT('\r') && LineStart < Text.Len() && Text[LineStart] == TEXT('\n'))
            {
                ++LineStart;
            }
            LineEnd = FindLineEnd(Text, LineStart);
        }
        Line += DeltaLine;
        const int64 Start = DeltaLine == 0 ? int64(Character) + DeltaStart : DeltaStart;
        const int64 End = Start + Length;
        if (Length == 0 || End > LineEnd - LineStart || (DeltaLine == 0 && Start < PreviousEnd)
            || !Types.IsValidIndex(Type) || (Flags & ~ModifierMask) != 0
            || !IsCodePointBoundary(Text, LineStart + static_cast<int32>(Start))
            || !IsCodePointBoundary(Text, LineStart + static_cast<int32>(End)))
        {
            return false;
        }
        Character = static_cast<int32>(Start);
        PreviousEnd = static_cast<int32>(End);
        FCliceSemanticToken& Token = Tokens.AddDefaulted_GetRef();
        Token.Line = Line;
        Token.Character = Character;
        Token.Length = Length;
        Token.Type = Types[Type];
        for (int32 Modifier = 0; Modifier < Modifiers.Num(); ++Modifier)
        {
            if ((Flags & (uint32(1) << Modifier)) != 0)
            {
                Token.Modifiers.Add(Modifiers[Modifier]);
            }
        }
    }
    OutTokens = MoveTemp(Tokens);
    return true;
}
