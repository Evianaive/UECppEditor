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
    TArray<FCliceSemanticToken> SemanticTokens;
    FString SemanticSource;
};
