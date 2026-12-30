#pragma once

#include "Widgets/SCompoundWidget.h"

class SEditableTextBox;
class SMultiLineEditableText;
class FSlateTextLayout;

// Created only when an unhandled find shortcut reaches the code widget.
// All ranges are in the visible Slate buffer, never in an asset's wrapper.
class SCppFindBar : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SCppFindBar) {}
    SLATE_END_ARGS()

    void Construct(const FArguments& Args, TSharedRef<SMultiLineEditableText> Input, TSharedRef<FSlateTextLayout> Layout);
    FReply Open(FKey Action);
    FReply Close();
    FReply OnPreviewKeyDown(const FGeometry&, const FKeyEvent& Event) override;

private:
    void Search(const FText& Text);
    FReply Next(bool bReverse);
    FReply Replace(bool bAll);

    TWeakPtr<SMultiLineEditableText> Input;
    TWeakPtr<FSlateTextLayout> Layout;
    TSharedPtr<SEditableTextBox> Query, Replacement;
    FText LastQuery;
    bool bGoTo = false;
    bool bReplace = false;

#if WITH_DEV_AUTOMATION_TESTS
    friend class FCppEditingTest;
#endif
};
