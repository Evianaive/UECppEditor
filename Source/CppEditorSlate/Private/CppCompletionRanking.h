#pragma once

#include "CoreMinimal.h"

struct FCliceCompletion;
struct FCppCompletionEntry;

namespace CppCompletion
{
inline constexpr int32 HostMacroKind = -1; // Display only, outside LSP CompletionItemKind.

// Derive the argument role from injected argument metadata, independent of the call's name.
bool IsTypeArgument(FStringView Left, TConstArrayView<FCppCompletionEntry> Entries);

// Selected is set only for deliberate navigation, never for the initial default.
// The return value is the selection in the newly ranked list.
int32 MergeAndRank(FStringView Prefix, bool bTypeArgument, TConstArrayView<FCliceCompletion> Hints,
    TConstArrayView<FCliceCompletion> Results, const TSharedPtr<FCliceCompletion>& Selected,
    TArray<TSharedPtr<FCliceCompletion>>& Rows);
}
