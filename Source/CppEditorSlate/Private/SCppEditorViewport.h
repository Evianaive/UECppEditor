#pragma once

#include "CliceClient.h"
#include "Framework/Text/SlateTextLayoutFactory.h"
#include "Layout/SlateRect.h"
#include "Widgets/SCompoundWidget.h"

class IToolTip;
class SCppEditorViewportDecorations;
class SMultiLineEditableText;

/** Captures the editable document layout before Slate creates the separate hint layout. */
class FCppEditorViewportLayout : public TSharedFromThis<FCppEditorViewportLayout>
{
public:
    FCreateSlateTextLayout CreateFactory();
    TSharedPtr<FSlateTextLayout> Get() const { return Layout.Pin(); }

private:
    TWeakPtr<FSlateTextLayout> Layout;
    bool bCapturedDocument = false;
};

/** Scroll-synced gutter and diagnostics for the existing editable Slate text widget. */
class SCppEditorViewport : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SCppEditorViewport) {}
        SLATE_ARGUMENT(TSharedPtr<FCppEditorViewportLayout>, LayoutCapture)
        SLATE_ARGUMENT(TSharedPtr<SMultiLineEditableText>, CodeText)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs);
    void SetFirstLine(int32 Offset) { FirstLine = Offset; }
    void SetDiagnostics(const TArray<FCliceDiagnostic>& NewDiagnostics);
    TSharedPtr<IToolTip> GetToolTip() override;

private:
    friend class SCppEditorViewportDecorations;

    struct FDiagnosticHitArea
    {
        FSlateRect Bounds;
        int32 DiagnosticIndex;
    };

    float GetGutterWidth() const;
    int32 PaintDecorations(const FGeometry& Geometry, FSlateWindowElementList& Elements,
        int32 Layer, bool bEnabled) const;

    TSharedPtr<FCppEditorViewportLayout> LayoutCapture;
    TSharedPtr<SMultiLineEditableText> CodeText;
    int32 FirstLine = 0;
    TArray<FCliceDiagnostic> Diagnostics;
    mutable TArray<FDiagnosticHitArea> HitAreas;
    TSharedPtr<IToolTip> DiagnosticToolTip;
    FString LastToolTipText;
};
