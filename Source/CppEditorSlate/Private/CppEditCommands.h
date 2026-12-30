#pragma once

#include "CoreMinimal.h"

class FCppSyntaxMarshaller;
class FSlateTextLayout;
class SMultiLineEditableText;
struct FKeyEvent;

// View-local typing state. No access to a host, language service or disk.
class FCppEditCommands
{
public:
    static constexpr int32 IndentWidth = 4;
    bool Key(const TSharedRef<SMultiLineEditableText>& Input, const FKeyEvent& Event,
        FSlateTextLayout& Layout, const FCppSyntaxMarshaller& Syntax);
    bool Type(const TSharedRef<SMultiLineEditableText>& Input, TCHAR C, FSlateTextLayout& Layout, const FCppSyntaxMarshaller& Syntax);
    void Reset() { Pairs.Reset(); }

private:
    struct FPair
    {
        int32 Line;
        FString Prefix, Suffix;
    };
    TArray<FPair> Pairs;
};
