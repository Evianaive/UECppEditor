#pragma once

#include "CliceClient.h"
#include "Framework/Text/PlainTextLayoutMarshaller.h"

class FCppSyntaxMarshaller final : public FPlainTextLayoutMarshaller
{
public:
    bool RequiresLiveUpdate() const override { return true; }
    void SetText(const FString& SourceString, FTextLayout& TargetTextLayout) override;
    bool SetSemanticTokens(const TArray<FCliceSemanticToken>& Tokens, const FString& Source);

private:
    struct FStyledSemanticToken
    {
        int32 Line;
        int32 Character;
        int32 Length;
        uint8 Style;
        int32 FirstLexicalStyle = INDEX_NONE;
        int32 LastLexicalStyle = INDEX_NONE;
    };

    void RemapSemanticTokens(const FString& SourceString);

    TArray<FStyledSemanticToken> SemanticTokens;
    FString SemanticSource;
    bool bRemappedSemanticTokens = false;
};
