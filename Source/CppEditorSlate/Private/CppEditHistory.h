#pragma once

#include "Framework/Text/TextLayout.h"

class SMultiLineEditableText;
class FSlateTextLayout;

// One visible document. Keep changes in LF coordinates, independent of disk
// line endings, virtual wrappers, and the lifetime of an individual Slate input.
class FCppEditHistory
{
public:
    void Attach(const FString& Text);
    void Before(const FTextSelection& Selection);
    void Changed(FString Text, const FTextSelection& Selection);
    bool CanMove(bool bRedo) const;
    void Move(const TSharedRef<SMultiLineEditableText>& Input, FSlateTextLayout& Layout, bool bRedo);

private:
    struct FChange
    {
        FTextLocation Start, OldEnd, NewEnd;
        FString Removed, Inserted;
        FTextSelection Before, After;
        int32 Size() const { return Removed.Len() + Inserted.Len(); }
    };

    FString Current;
    FTextSelection Pending;
    TArray<FChange> Changes;
    int32 Next = 0;
    int32 Characters = 0;
    bool bReplaying = false;
};
