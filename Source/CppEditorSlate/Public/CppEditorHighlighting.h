#pragma once

#include "Templates/SharedPointer.h"

class SWidget;

/** The same user preferences panel for hosted editors and the standalone Slate app. */
CPPEDITORSLATE_API TSharedRef<SWidget> MakeCppHighlightSettingsPanel();
