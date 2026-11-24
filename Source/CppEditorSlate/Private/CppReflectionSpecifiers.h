#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"

struct FCppReflectionInvocation
{
    FTextRange Name;
    int32 End = INDEX_NONE;
};

// Returns half-open UTF-16 source ranges. Incomplete invocations have no closing offset.
void FindReflectionSyntaxRanges(const FString& Source, TArray<FTextRange>& OutSpecifierRanges,
    TArray<FCppReflectionInvocation>& OutInvocations);
