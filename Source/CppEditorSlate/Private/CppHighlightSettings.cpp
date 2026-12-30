#include "CppHighlightSettings.h"

#include "CppEditorHighlighting.h"
#include "Algo/AllOf.h"
#include "InputCoreTypes.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Colors/SColorPicker.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Paths.h"

namespace CppSyntax
{
namespace
{
constexpr const TCHAR* Section = TEXT("Highlighting");

FString SettingsPath()
{
    return FPaths::GeneratedConfigDir() / FPlatformProperties::PlatformName() / TEXT("UECppEditorHighlighting.ini");
}

// Preserve the original One Dark palette. Persist readable keys, never enum ordinals.
static constexpr const TCHAR* Weights[] = { TEXT("Regular"), TEXT("Bold"), TEXT("Italic"), TEXT("BoldItalic") };
struct FStyleDefinition
{
    const TCHAR* Key;
    FSyntaxStyle Default;
};

constexpr FStyleDefinition Definitions[] {
    {TEXT("Plain"), {0xFFABB2BF}},
    {TEXT("Keyword"), {0xFFC678DD}},
    {TEXT("Directive"), {0xFF78C5DD}},
    {TEXT("LineComment"), {0xFF5C6370}},
    {TEXT("BlockComment"), {0xFF9F9F9F, Bold}},
    {TEXT("Literal"), {0xFF98C379}},
    {TEXT("Escape"), {0xFF56B6C2}},
    {TEXT("Number"), {0xFFD19A66}},
    {TEXT("GlobalVariable"), {0xFFFF7B7B, BoldItalic}},
    {TEXT("LocalVariable"), {0xFFFF9F9F}},
    {TEXT("Parameter"), {0xFFFF0000}},
    {TEXT("Field"), {0xFFE06C75}},
    {TEXT("StaticField"), {0xFFE06C75, Bold}},
    {TEXT("GlobalFunction"), {0xFF61AFEF, BoldItalic}},
    {TEXT("Method"), {0xFF61AFEF}},
    {TEXT("StaticMethod"), {0xFF61AFEF, Bold}},
    {TEXT("Class"), {0xFFE5C07B}},
    {TEXT("Struct"), {0xFFE5C07B, Bold}},
    {TEXT("Enum"), {0xFF96FF95, Italic}},
    {TEXT("Enumerator"), {0xFF96FF95}},
    {TEXT("Typedef"), {0xFFE5C07B, Italic}},
    {TEXT("Namespace"), {0xFFFFFFFF}},
    {TEXT("TemplateParameter"), {0xFF69F68A, Bold}},
    {TEXT("Macro"), {0xFFA639FF, Bold}},
    {TEXT("MacroParameter"), {0xFFA639FF}},
    {TEXT("OverloadedOperator"), {0xFF4F7AFF, Bold}},
    {TEXT("Attribute"), {0xFFD19A66}},
    {TEXT("Inactive"), {0xFF5C6370}},
    {TEXT("Reflection"), {0xFF93A9A2, Italic}},
};
static_assert(UE_ARRAY_COUNT(Definitions) == StyleCount);
}

FHighlightSettings::FHighlightSettings()
{
    for (int32 I = 0; I < StyleCount; ++I)
        Styles[I] = Definitions[I].Default;
}

FHighlightSettings& FHighlightSettings::Get()
{
    static FHighlightSettings Settings = []
    {
        FHighlightSettings Loaded;
        Loaded.Load(SettingsPath());
        return Loaded;
    }();
    return Settings;
}

FSimpleMulticastDelegate& FHighlightSettings::OnStylesChanged()
{
    static FSimpleMulticastDelegate Event;
    return Event;
}

void FHighlightSettings::Load(const FString& Filename)
{
    *this = FHighlightSettings();
    if (!FPaths::FileExists(Filename)) return;
    FConfigFile Config;
    Config.Read(Filename);
    Config.GetBool(Section, TEXT("Semantic"), bSemantic);
    FString Delay;
    if (Config.GetString(Section, TEXT("SyncDelayMs"), Delay) && Delay.IsNumeric())
        SyncDelayMs = FCString::Atoi(*Delay);
    SyncDelayMs = FMath::Clamp(SyncDelayMs, 0, MaxDelayMs);
    for (int32 I = 0; I < StyleCount; ++I)
    {
        FString Value;
        if (!Config.GetString(Section, Definitions[I].Key, Value)) continue;
        FString Hex, Weight;
        if (!Value.Split(TEXT(","), &Hex, &Weight) || Hex.Len() != 6 ||
            !Algo::AllOf(Hex, [](TCHAR C) { return FChar::IsHexDigit(C); })) continue;
        for (uint8 Flag = 0; Flag < UE_ARRAY_COUNT(Weights); ++Flag)
            if (Weight == Weights[Flag]) Styles[I] = {FColor::FromHex(Hex).ToPackedARGB(), Flag};
    }
}

bool FHighlightSettings::Save(const FString& Filename) const
{
    FConfigFile Config;
    Config.SetBool(Section, TEXT("Semantic"), bSemantic);
    Config.SetInt64(Section, TEXT("SyncDelayMs"), SyncDelayMs);
    for (int32 I = 0; I < StyleCount; ++I)
    {
        const FSyntaxStyle& Value = Styles[I];
        const FSyntaxStyle& Default = Definitions[I].Default;
        if (Value.Color == Default.Color && Value.Emphasis == Default.Emphasis) continue;
        const FString Entry = FString::Printf(TEXT("%06X,%s"), Value.Color & 0xffffff, Weights[Value.Emphasis]);
        Config.SetString(Section, Definitions[I].Key, *Entry);
    }
    return Config.Write(Filename, false);
}

void FHighlightSettings::Apply(bool bRestyle) const
{
    const FString Filename = SettingsPath();
    if (!Save(Filename))
        UE_LOG(LogTemp, Warning, TEXT("Unable to save C++ highlighting settings in %s"), *Filename);
    if (bRestyle) OnStylesChanged().Broadcast();
}

#define LOCTEXT_NAMESPACE "CppEditorHighlightSettings"

namespace
{
TSharedRef<SWidget> EmphasisToggle(int32 Index, EFontEmphasis Flag, const FText& Label)
{
    return SNew(SCheckBox)
        .IsChecked_Lambda([Index, Flag]
        {
            return (FHighlightSettings::Get().Styles[Index].Emphasis & Flag)
                ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
        })
        .OnCheckStateChanged_Lambda([Index, Flag](ECheckBoxState State)
        {
            FHighlightSettings& Settings = FHighlightSettings::Get();
            uint8& Value = Settings.Styles[Index].Emphasis;
            if (State == ECheckBoxState::Checked) Value |= Flag;
            else Value &= ~Flag;
            Settings.Apply();
        })
        [SNew(STextBlock).Text(Label)];
}

TSharedRef<SWidget> StyleRow(int32 Index)
{
    const auto Color = [Index] { return FLinearColor(FColor(FHighlightSettings::Get().Styles[Index].Color)); };
    return SNew(SHorizontalBox)
        + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
        [
            SNew(STextBlock).Text(FText::FromString(FName::NameToDisplayString(Definitions[Index].Key, false)))
        ]
        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(5.f, 0.f)
        [
            SNew(SColorBlock).Size(FVector2D(64, 18)).Color_Lambda(Color)
            .ToolTipText(LOCTEXT("Pick", "Choose a text color"))
            .OnMouseButtonDown_Lambda([Color, Index](const FGeometry&, const FPointerEvent& Event)
            {
                if (Event.GetEffectingButton() != EKeys::LeftMouseButton) return FReply::Unhandled();
                FColorPickerArgs Args(Color(), FOnLinearColorValueChanged::CreateLambda([Index](FLinearColor NewColor)
                {
                    FHighlightSettings& Settings = FHighlightSettings::Get();
                    Settings.Styles[Index].Color = NewColor.ToFColorSRGB().ToPackedARGB() | 0xff000000;
                    Settings.Apply();
                }));
                Args.bClampValue = true;
                Args.bOnlyRefreshOnOk = true;
                OpenColorPicker(Args);
                return FReply::Handled();
            })
        ]
        + SHorizontalBox::Slot().AutoWidth().Padding(6.f, 0.f)
        [EmphasisToggle(Index, Bold, LOCTEXT("Bold", "Bold"))]
        + SHorizontalBox::Slot().AutoWidth().Padding(6.f, 0.f)
        [EmphasisToggle(Index, Italic, LOCTEXT("Italic", "Italic"))]
        + SHorizontalBox::Slot().AutoWidth().Padding(6.f, 0.f)
        [
            SNew(SButton).Text(LOCTEXT("Reset", "Reset"))
            .IsEnabled_Lambda([Index]
            {
                const FSyntaxStyle& Style = FHighlightSettings::Get().Styles[Index];
                const FSyntaxStyle& Default = Definitions[Index].Default;
                return Style.Color != Default.Color || Style.Emphasis != Default.Emphasis;
            })
            .OnClicked_Lambda([Index]
            {
                FHighlightSettings& Settings = FHighlightSettings::Get();
                Settings.Styles[Index] = Definitions[Index].Default;
                Settings.Apply();
                return FReply::Handled();
            })
        ];
}
}
}

TSharedRef<SWidget> MakeCppHighlightSettingsPanel()
{
    using namespace CppSyntax;
    TSharedRef<SScrollBox> Rows = SNew(SScrollBox);
    for (int32 I = 0; I < StyleCount; ++I)
    {
        FText Group;
        switch (static_cast<ESyntax>(I))
        {
        case ESyntax::Plain: Group = LOCTEXT("Syntax", "Syntax"); break;
        case ESyntax::GlobalVariable: Group = LOCTEXT("Variables", "Variables and fields"); break;
        case ESyntax::GlobalFunction: Group = LOCTEXT("Functions", "Functions"); break;
        case ESyntax::Class: Group = LOCTEXT("Types", "Types and namespaces"); break;
        case ESyntax::Macro: Group = LOCTEXT("Other", "Macros, operators and attributes"); break;
        default: break;
        }
        if (!Group.IsEmpty())
            Rows->AddSlot().Padding(0.f, 12.f, 0.f, 4.f)
            [SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 10)).Text(Group)];
        Rows->AddSlot().Padding(0.f, 2.f)[StyleRow(I)];
    }
    return SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(10.f, 8.f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().FillWidth(1.f)
            [
                SNew(SCheckBox)
                .IsChecked_Lambda([] { return FHighlightSettings::Get().bSemantic ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
                .OnCheckStateChanged_Lambda([](ECheckBoxState State)
                {
                    FHighlightSettings& Settings = FHighlightSettings::Get();
                    Settings.bSemantic = State == ECheckBoxState::Checked;
                    Settings.Apply();
                })
                .ToolTipText(LOCTEXT("SemanticTip", "Show clice colors when available. Local syntax highlighting stays on."))
                [SNew(STextBlock).Text(LOCTEXT("Semantic", "Show semantic highlighting"))]
            ]
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SButton).Text(LOCTEXT("ResetAll", "Restore defaults"))
                .OnClicked_Lambda([]
                {
                    FHighlightSettings& Settings = FHighlightSettings::Get();
                    Settings = FHighlightSettings();
                    Settings.Apply();
                    return FReply::Handled();
                })
            ]
        ]
        + SVerticalBox::Slot().AutoHeight().Padding(10.f, 0.f)
        [
            SNew(SHorizontalBox)
            .ToolTipText(LOCTEXT("SyncHint", "Wait after typing before syncing edits to clice. Default 40 ms. Lower values may send more requests."))
            + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 10.f, 0.f)
            [SNew(STextBlock).Text(LOCTEXT("Delay", "Document sync delay (ms)"))]
            + SHorizontalBox::Slot().AutoWidth()
            [
                SNew(SNumericEntryBox<int32>).MinDesiredValueWidth(64.f)
                .MinValue(0).MaxValue(FHighlightSettings::MaxDelayMs)
                .Value_Lambda([] { return TOptional<int32>(FHighlightSettings::Get().SyncDelayMs); })
                .OnValueCommitted_Lambda([](int32 Value, ETextCommit::Type)
                {
                    FHighlightSettings& Settings = FHighlightSettings::Get();
                    Settings.SyncDelayMs = FMath::Clamp(Value, 0, FHighlightSettings::MaxDelayMs);
                    Settings.Apply(false);
                })
            ]
        ]
        + SVerticalBox::Slot().FillHeight(1.f).Padding(10.f, 4.f)[Rows];
}

#undef LOCTEXT_NAMESPACE
