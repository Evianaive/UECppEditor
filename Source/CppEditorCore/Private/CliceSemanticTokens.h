#pragma once

#include "CliceClient.h"
#include "Templates/SharedPointer.h"

class FJsonObject;

class FCliceSemanticTokensLegend
{
public:
    static TSharedRef<FJsonObject> CreateClientCapabilities();
    void ReadProvider(const FJsonObject& Provider);
    bool IsValid() const { return !Types.IsEmpty(); }
    bool Decode(const FJsonObject& Response, const FString& Text, TArray<FCliceSemanticToken>& OutTokens) const;

private:
    TArray<FString> Types;
    TArray<FString> Modifiers;
};
