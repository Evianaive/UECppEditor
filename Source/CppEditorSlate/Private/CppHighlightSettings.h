#pragma once

#include "CoreMinimal.h"

namespace CppSyntax
{
enum class ESyntax : uint8
{
    Plain,
    Keyword,
    Directive,
    LineComment,
    BlockComment,
    Literal,
    Escape,
    Number,
    GlobalVariable,
    LocalVariable,
    Parameter,
    Field,
    StaticField,
    GlobalFunction,
    Method,
    StaticMethod,
    Class,
    Struct,
    Enum,
    Enumerator,
    Typedef,
    Namespace,
    TemplateParameter,
    Macro,
    MacroParameter,
    OverloadedOperator,
    Attribute,
    Inactive,
    Reflection,
    Count
};

enum EFontEmphasis : uint8
{
    Regular = 0,
    Bold = 1,
    Italic = 2,
    BoldItalic = Bold | Italic
};

struct FSyntaxStyle
{
    uint32 Color; // ARGB, sRGB
    uint8 Emphasis = Regular;
};

constexpr int32 StyleCount = static_cast<int32>(ESyntax::Count);

struct FHighlightSettings
{
    static constexpr int32 MaxDelayMs = 500;
    FSyntaxStyle Styles[StyleCount];
    bool bSemantic = true;
    int32 SyncDelayMs = 40;

    FHighlightSettings();
    static FHighlightSettings& Get();
    static FSimpleMulticastDelegate& OnStylesChanged();

    void Load(const FString& Filename);
    bool Save(const FString& Filename) const;
    void Apply(bool bRestyle = true) const;
};
}
