#pragma once

#include "CliceClient.h"
#include "Framework/Text/PlainTextLayoutMarshaller.h"

namespace CppSyntax
{
class FCppLexicalCache;
}

class FCppSyntaxMarshaller final : public FPlainTextLayoutMarshaller
{
public:
    FCppSyntaxMarshaller();
    ~FCppSyntaxMarshaller() override;

    // Standalone users keep Slate's default refresh. SCppEditor can patch style changes in place.
    bool RequiresLiveUpdate() const override { return !bIncremental; }
    void EnableIncrementalUpdates() { bIncremental = true; }
    void RefreshStyles(const FString& Source, FTextLayout& Layout);
    bool IsCode(int32 Line, FStringView BeforeCaret) const;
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

    bool bIncremental = false;
    void BuildStyles(const FString& Source, FTextLayout& Layout, bool bPatch);
    // True if a directive change invalidated highlighting outside the edit.
    bool RemapSemanticTokens(const FString& SourceString);
    bool bHadReflection = false;

    TUniquePtr<CppSyntax::FCppLexicalCache> LexicalCache;
    TArray<FStyledSemanticToken> SemanticTokens;
    FString SemanticSource;
    bool bRemappedSemanticTokens = false;
};
