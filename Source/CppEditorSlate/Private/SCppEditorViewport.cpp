#include "SCppEditorViewport.h"

#include "Algo/BinarySearch.h"
#include "Brushes/SlateColorBrush.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Text/ILayoutBlock.h"
#include "Framework/Text/IRun.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/SMultiLineEditableText.h"

namespace CppViewport
{
constexpr float MarkerWidth = 3.f;
constexpr float GutterPadding = 8.f;
constexpr float MarkerPadding = 5.f;
constexpr float MinPointWidth = 6.f;

FLinearColor DiagnosticColor(int32 Severity)
{
    switch (Severity)
    {
    case 1: return FLinearColor(FColor(0xffe06c75));
    case 2: return FLinearColor(FColor(0xffe5c07b));
    case 4: return FLinearColor(FColor(0xff98c379));
    default: return FLinearColor(FColor(0xff61afef));
    }
}

const TCHAR* SeverityLabel(int32 Severity)
{
    switch (Severity)
    {
    case 1: return TEXT("Error");
    case 2: return TEXT("Warning");
    case 4: return TEXT("Hint");
    default: return TEXT("Info");
    }
}

int32 SeverityRank(int32 Severity)
{
    return Severity >= 1 && Severity <= 4 ? Severity : 3;
}

void PaintRect(FSlateWindowElementList& Elements, int32 Layer, const FGeometry& Geometry,
    FVector2f Position, FVector2f Size, ESlateDrawEffect Effects, const FLinearColor& Color)
{
    static const FSlateColorBrush Brush(FLinearColor::White);
    FSlateDrawElement::MakeBox(Elements, Layer,
        Geometry.ToPaintGeometry(Size, FSlateLayoutTransform(Position)), &Brush, Effects, Color);
}

void PaintSquiggle(FSlateWindowElementList& Elements, int32 Layer, const FGeometry& Geometry,
    float Left, float Right, float Y, ESlateDrawEffect Effects, const FLinearColor& Color)
{
    constexpr float Step = 2.5f;
    constexpr float Amplitude = 1.5f;
    TArray<FVector2f> Points;
    Points.Reserve(FMath::CeilToInt((Right - Left) / Step) + 1);
    bool bUp = false;
    for (float X = Left; X < Right; X += Step)
    {
        Points.Emplace(X, Y + (bUp ? -Amplitude : 0.f));
        bUp = !bUp;
    }
    Points.Emplace(Right, Y + (bUp ? -Amplitude : 0.f));
    FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(),
        MoveTemp(Points), Effects, Color, true, 1.f);
}

bool IntersectDiagnostic(const FCliceDiagnostic& Diagnostic, const FTextLayout::FLineView& View,
    int32 LineLength, FTextRange& OutRange)
{
    const int32 Line = View.ModelIndex;
    if (Line < Diagnostic.Line || Line > Diagnostic.EndLine)
    {
        return false;
    }

    const int32 Begin = Line == Diagnostic.Line ? FMath::Clamp(Diagnostic.Character, 0, LineLength) : 0;
    const int32 End = Line == Diagnostic.EndLine ? FMath::Clamp(Diagnostic.EndCharacter, 0, LineLength) : LineLength;
    if (Begin == End)
    {
        // A multiline range ending at column zero excludes its final line. A point diagnostic
        // still needs a visible marker, including when the caret is at the end of the document.
        const bool bExcludedEndLine = Diagnostic.Line < Line && Line == Diagnostic.EndLine;
        const bool bAtEndOfView = Begin == View.Range.EndIndex;
        if (bExcludedEndLine || !View.Range.InclusiveContains(Begin) || (bAtEndOfView && Begin < LineLength))
        {
            return false;
        }
        OutRange = FTextRange(Begin, End);
        return true;
    }

    OutRange = FTextRange(FMath::Max(Begin, View.Range.BeginIndex), FMath::Min(End, View.Range.EndIndex));
    return OutRange.BeginIndex < OutRange.EndIndex;
}
}

class SCppEditorViewportDecorations : public SLeafWidget
{
public:
    SLATE_BEGIN_ARGS(SCppEditorViewportDecorations) {}
        SLATE_ARGUMENT(TWeakPtr<SCppEditorViewport>, Viewport)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs) { Viewport = InArgs._Viewport; }

private:
    FVector2D ComputeDesiredSize(float) const override { return FVector2D::ZeroVector; }
    bool ComputeVolatility() const override { return true; }

    int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&,
        FSlateWindowElementList& Elements, int32 Layer, const FWidgetStyle&, bool bEnabled) const override
    {
        const TSharedPtr<SCppEditorViewport> Pinned = Viewport.Pin();
        return Pinned ? Pinned->PaintDecorations(Geometry, Elements, Layer, bEnabled) : Layer;
    }

    TWeakPtr<SCppEditorViewport> Viewport;
};

FCreateSlateTextLayout FCppEditorViewportLayout::CreateFactory()
{
    return FCreateSlateTextLayout::CreateLambda([Capture = AsShared()](SWidget* OwningWidget, const FTextBlockStyle& Style)
    {
        TSharedRef<FSlateTextLayout> NewLayout = FSlateTextLayout::Create(OwningWidget, Style);
        if (!Capture->bCapturedDocument)
        {
            Capture->Layout = NewLayout;
            Capture->bCapturedDocument = true;
        }
        return NewLayout;
    });
}

void SCppEditorViewport::Construct(const FArguments& InArgs)
{
    LayoutCapture = InArgs._LayoutCapture;
    CodeText = InArgs._CodeText;
    check(LayoutCapture && CodeText);

    ChildSlot
    [
        SNew(SOverlay)
        + SOverlay::Slot()
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SBox)
                .WidthOverride_Lambda([this] { return FOptionalSize(GetGutterWidth()); })
            ]
            + SHorizontalBox::Slot().FillWidth(1.f)
            [
                CodeText.ToSharedRef()
            ]
        ]
        + SOverlay::Slot()
        [
            SNew(SCppEditorViewportDecorations)
            .Viewport(SharedThis(this))
            .Visibility(EVisibility::HitTestInvisible)
            .Clipping(EWidgetClipping::ClipToBounds)
        ]
    ];
}

void SCppEditorViewport::SetDiagnostics(const TArray<FCliceDiagnostic>& NewDiagnostics)
{
    Diagnostics = NewDiagnostics;
    HitAreas.Reset();
    Invalidate(EInvalidateWidgetReason::Paint);
}

float SCppEditorViewport::GetGutterWidth() const
{
    using namespace CppViewport;
    const TSharedPtr<FSlateTextLayout> Layout = LayoutCapture->Get();
    if (!Layout || !FSlateApplication::IsInitialized())
    {
        return 42.f;
    }
    const int32 DigitCount = FMath::Max(3, FString::FromInt(FirstLine + Layout->GetLineModels().Num()).Len());
    const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
    const FSlateFontInfo& Font = Layout->GetDefaultTextStyle().Font;
    const FVector2f NumberSize = Measure->Measure(FString::ChrN(DigitCount, TEXT('9')), Font);
    return FMath::CeilToFloat(NumberSize.X + MarkerPadding + MarkerWidth + 2.f * GutterPadding);
}

int32 SCppEditorViewport::PaintDecorations(const FGeometry& Geometry, FSlateWindowElementList& Elements,
    int32 Layer, bool bEnabled) const
{
    using namespace CppViewport;
    HitAreas.Reset();
    const TSharedPtr<FSlateTextLayout> Layout = LayoutCapture->Get();
    if (!Layout || Layout->GetScale() <= 0.f || !FSlateApplication::IsInitialized())
    {
        return Layer;
    }

    const FGeometry& CodeGeometry = CodeText->GetPaintSpaceGeometry();
    const FVector2f CodeOrigin = Geometry.AbsoluteToLocal(CodeGeometry.LocalToAbsolute(FVector2f::ZeroVector));
    const FVector2f CodeSize = CodeGeometry.GetLocalSize();
    if (CodeOrigin.X <= 0.f || CodeSize.Y <= 0.f)
    {
        return Layer;
    }

    const ESlateDrawEffect Effects = bEnabled ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect;
    const float GutterWidth = CodeOrigin.X;
    const float ClipBottom = CodeOrigin.Y + CodeSize.Y;
    const float ClipRight = CodeOrigin.X + CodeSize.X;
    PaintRect(Elements, Layer, Geometry, FVector2f(0.f, CodeOrigin.Y), FVector2f(GutterWidth, CodeSize.Y),
        Effects, FLinearColor(FColor(0xff21252b)));
    PaintRect(Elements, Layer + 1, Geometry, FVector2f(GutterWidth - 1.f, CodeOrigin.Y), FVector2f(1.f, CodeSize.Y),
        Effects, FLinearColor(FColor(0xff3b4048)));

    const float Scale = Layout->GetScale();
    const float VerticalOffset = Layout->GetVerticalDisplayOffset();
    const float HorizontalOffset = CodeOrigin.X + Layout->GetMargin().Left - Layout->GetScaledScrollOffset().X / Scale;
    const FSlateFontInfo& Font = Layout->GetDefaultTextStyle().Font;
    const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
    const int32 CaretLine = CodeText->GetCursorLocation().GetLineIndex();

    const TArray<FTextLayout::FLineView>& Views = Layout->GetLineViews();
    const TArray<FTextLayout::FLineModel>& Models = Layout->GetLineModels();
    const int32 FirstVisible = Algo::UpperBoundBy(Views, -VerticalOffset, [](const FTextLayout::FLineView& View)
    {
        return View.GetBottomOffset();
    });

    for (int32 ViewIndex = FirstVisible; ViewIndex < Views.Num(); ++ViewIndex)
    {
        const FTextLayout::FLineView& View = Views[ViewIndex];
        const float Top = CodeOrigin.Y + (View.OffsetY + VerticalOffset) / Scale;
        if (Top >= ClipBottom)
        {
            break;
        }
        if (!Models.IsValidIndex(View.ModelIndex))
        {
            continue;
        }
        const float TextHeight = View.TextHeight / Scale;
        const float Bottom = FMath::Min(ClipBottom, Top + View.Size.Y / Scale);
        const float HitTop = FMath::Max(Top, CodeOrigin.Y);
        const int32 LineLength = Models[View.ModelIndex].Text->Len();
        const bool bFirstView = View.Range.BeginIndex == 0;
        // Match Slate's InvariantLeft offset for a line whose visual left edge is a right-to-left run.
        const float LineHorizontalOffset = !View.Blocks.IsEmpty() &&
            View.Blocks[0]->GetTextContext().TextDirection == TextBiDi::ETextDirection::RightToLeft
            ? HorizontalOffset - (View.Size.X - View.JustificationWidth) / Scale
            : HorizontalOffset;

        if (bFirstView)
        {
            const FString Number = FString::FromInt(FirstLine + View.ModelIndex + 1);
            const FVector2f NumberSize = FVector2f(Measure->Measure(Number, Font, Scale)) / Scale;
            const FVector2f Position(GutterWidth - GutterPadding - NumberSize.X, Top + (TextHeight - NumberSize.Y) * 0.5f);
            const FLinearColor NumberColor = FLinearColor(FColor(
                View.ModelIndex == CaretLine ? 0xffd5d9e2 : 0xff8a93a4));
            FSlateDrawElement::MakeText(Elements, Layer + 2,
                Geometry.ToPaintGeometry(NumberSize, FSlateLayoutTransform(Position)), Number, Font, Effects, NumberColor);
        }

        int32 MarkerIndex = INDEX_NONE;
        for (int32 Index = 0; Index < Diagnostics.Num(); ++Index)
        {
            const FCliceDiagnostic& Diagnostic = Diagnostics[Index];
            if (bFirstView && Diagnostic.Line == View.ModelIndex)
            {
                HitAreas.Add({FSlateRect(0.f, HitTop, GutterWidth, Bottom), Index});
                if (MarkerIndex == INDEX_NONE || SeverityRank(Diagnostic.Severity) < SeverityRank(Diagnostics[MarkerIndex].Severity))
                {
                    MarkerIndex = Index;
                }
            }
            FTextRange Range;
            const float SquiggleY = Top + TextHeight - 1.5f;
            if (SquiggleY < CodeOrigin.Y + 1.5f || SquiggleY >= ClipBottom ||
                !IntersectDiagnostic(Diagnostic, View, LineLength, Range))
            {
                continue;
            }

            const FLinearColor Color = DiagnosticColor(Diagnostic.Severity);
            const auto PaintRange = [&](float Start, float End)
            {
                const float Left = FMath::Max(FMath::Min(Start, End), CodeOrigin.X);
                const float Right = FMath::Min(FMath::Max(Start, End), ClipRight);
                if (Left < Right)
                {
                    PaintSquiggle(Elements, Layer + 3, Geometry, Left, Right, SquiggleY, Effects, Color);
                    HitAreas.Add({FSlateRect(Left, HitTop, Right, Bottom), Index});
                }
            };
            const bool bPoint = Range.IsEmpty();
            bool bPaintedPoint = false;
            for (const TSharedRef<ILayoutBlock>& Block : View.Blocks)
            {
                const FTextRange& BlockRange = Block->GetTextRange();
                const int32 Start = FMath::Max(Range.BeginIndex, BlockRange.BeginIndex);
                const int32 End = FMath::Min(Range.EndIndex, BlockRange.EndIndex);
                if (Start > End || (Start == End && !bPoint))
                {
                    continue;
                }
                const float StartX = LineHorizontalOffset + Block->GetRun()->GetLocationAt(Block, Start - BlockRange.BeginIndex, Scale).X / Scale;
                if (bPoint)
                {
                    PaintRange(StartX, StartX + MinPointWidth);
                    bPaintedPoint = true;
                    break;
                }
                const float EndX = LineHorizontalOffset + Block->GetRun()->GetLocationAt(Block, End - BlockRange.BeginIndex, Scale).X / Scale;
                PaintRange(StartX, EndX);
            }
            if (bPoint && !bPaintedPoint)
            {
                PaintRange(LineHorizontalOffset, LineHorizontalOffset + MinPointWidth);
            }
        }

        if (MarkerIndex != INDEX_NONE)
        {
            const float MarkerTop = FMath::Max(HitTop, Top + TextHeight * 0.2f);
            const float MarkerHeight = FMath::Min(Bottom, Top + TextHeight * 0.8f) - MarkerTop;
            if (MarkerHeight > 0.f)
            {
                PaintRect(Elements, Layer + 2, Geometry, FVector2f(MarkerPadding, MarkerTop),
                    FVector2f(MarkerWidth, MarkerHeight), Effects, DiagnosticColor(Diagnostics[MarkerIndex].Severity));
            }
        }
    }
    return Layer + 3;
}

TSharedPtr<IToolTip> SCppEditorViewport::GetToolTip()
{
    if (HitAreas.IsEmpty() || !FSlateApplication::IsInitialized())
    {
        return SCompoundWidget::GetToolTip();
    }
    const FVector2f Cursor = GetCachedGeometry().AbsoluteToLocal(FSlateApplication::Get().GetCursorPos());
    TArray<int32, TInlineAllocator<4>> IncludedDiagnostics;
    FString Message;
    for (const FDiagnosticHitArea& Area : HitAreas)
    {
        if (Area.Bounds.ContainsPoint(Cursor) && !IncludedDiagnostics.Contains(Area.DiagnosticIndex))
        {
            const FCliceDiagnostic& Diagnostic = Diagnostics[Area.DiagnosticIndex];
            if (!Message.IsEmpty())
            {
                Message += TEXT("\n");
            }
            Message += FString::Printf(TEXT("%s: %s"), CppViewport::SeverityLabel(Diagnostic.Severity), *Diagnostic.Message);
            IncludedDiagnostics.Add(Area.DiagnosticIndex);
        }
    }
    if (Message.IsEmpty())
    {
        return SCompoundWidget::GetToolTip();
    }
    if (!DiagnosticToolTip || !LastToolTipText.Equals(Message, ESearchCase::CaseSensitive))
    {
        LastToolTipText = MoveTemp(Message);
        DiagnosticToolTip = FSlateApplication::Get().MakeToolTip(FText::AsCultureInvariant(LastToolTipText));
    }
    return DiagnosticToolTip;
}
