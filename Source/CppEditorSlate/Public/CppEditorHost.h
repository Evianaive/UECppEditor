#pragma once

#include "CoreMinimal.h"
#include "Input/Events.h"
#include "Input/Reply.h"

/** Optional callbacks for an asset toolkit that owns file tabs, saving and close prompts. */
struct FCppEditorHost
{
    TDelegate<void(const FText&)> OnTextChanged;
    TDelegate<bool()> HasUnsavedChanges;
    TDelegate<bool()> OnSave;
    TDelegate<FReply(const FGeometry&, const FKeyEvent&)> OnKeyDown;
    TDelegate<bool(const FString&, int32, int32)> OnNavigate;
};
