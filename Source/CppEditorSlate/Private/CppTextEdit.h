#pragma once

#include "Framework/Text/TextLayout.h"

class FSlateTextLayout;
class SMultiLineEditableText;

namespace CppTextEdit
{
// Replace a visible range and restore the intended selection in one Slate transaction.
void Replace(const TSharedRef<SMultiLineEditableText>& Input, FSlateTextLayout& Layout,
    FTextLocation First, FTextLocation Last, const FString& Text, const FTextSelection& Final);
}
