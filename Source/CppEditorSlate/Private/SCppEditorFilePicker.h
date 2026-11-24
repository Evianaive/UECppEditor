#pragma once

#include "Containers/UnrealString.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

class SWidget;

void OpenCppEditorFilePicker(const TSharedRef<SWidget>& Anchor, const FString& WorkspaceRoot,
    TFunction<void(const FString&)> OnFileChosen);
