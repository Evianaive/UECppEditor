#include "CppCompletionRanking.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "CliceClient.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppCompletionRankingTest, "UECppEditor.Slate.CompletionRanking",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppCompletionRankingTest::RunTest(const FString&)
{
    using namespace CppCompletion;
    auto Make = [](const TCHAR* Label, int32 Kind = 0)
    {
        FCliceCompletion Item;
        Item.Label = Item.InsertText = Label;
        Item.Kind = Kind;
        return Item;
    };
    auto Macro = Make(TEXT("SNew"), HostMacroKind);
    Macro.InsertText += TEXT("()");
    Macro.Parameters = TEXT("(WidgetType, ...)");
    TArray<FCliceCompletion> Local{Macro};
    TArray<FCliceCompletion> Server{Make(TEXT("SCOPED_NAMED_EVENT_TCHAR")), Make(TEXT("SNewWidget"), 7)};
    TArray<TSharedPtr<FCliceCompletion>> Rows;
    auto First = [&](const TCHAR* Prefix, const TCHAR* Expected, bool bType = false)
    {
        const int32 Selection = MergeAndRank(Prefix, bType, Local, Server, nullptr, Rows);
        TestTrue(*FString::Printf(TEXT("%s -> %s"), Prefix, Expected), Selection == 0 && !Rows.IsEmpty() &&
            Rows[0]->Label.Equals(Expected, ESearchCase::CaseSensitive));
    };
    First(TEXT("SNe"), TEXT("SNew"));
    First(TEXT("SNEW"), TEXT("SNew"));
    const auto Picked = Rows[0];
    Server.Add(Make(TEXT("SNe"), 6));
    First(TEXT("SNe"), TEXT("SNe"));
    TestTrue(TEXT("A manual selection follows the insertion, not its old index"),
        MergeAndRank(TEXT("SNe"), false, Local, Server, Picked, Rows) == 1 && Rows[1]->InsertText == TEXT("SNew()"));
    Swap(Local, Server);
    First(TEXT("SNe"), TEXT("SNe"));

    // A kind is evidence only in context. An exact identifier still wins.
    Local = {Make(TEXT("SBVal"), 6)};
    Server = {Make(TEXT("SButton"), 7)};
    First(TEXT("SB"), TEXT("SBVal"));
    First(TEXT("SB"), TEXT("SButton"), true);
    First(TEXT("SBVal"), TEXT("SBVal"), true);
    Swap(Local, Server);
    First(TEXT("SB"), TEXT("SBVal"));
    First(TEXT("SB"), TEXT("SButton"), true);

    Local = {Make(TEXT("UPROPERTY"), HostMacroKind)};
    Server = {Make(TEXT("UProperty"), 7)};
    First(TEXT("UPRO"), TEXT("UPROPERTY"));
    First(TEXT("UPro"), TEXT("UProperty"));
    First(TEXT("UP"), TEXT("UProperty"), true);
    First(TEXT("UProperty"), TEXT("UProperty"));
    First(TEXT("UPROPERTY"), TEXT("UPROPERTY"));

    Local.Reset();
    Server = {Make(TEXT("AutoWrapText")), Make(TEXT("Text_UObject")), Make(TEXT("Text")), Make(TEXT("Text"))};
    Server[2].Parameters = TEXT("(FText)");
    Server[3].Parameters = TEXT("(FString)");
    First(TEXT("Te"), TEXT("Text"));
    First(TEXT("Text"), TEXT("Text"));
    TestTrue(TEXT("Overload order survives and prefixes precede fuzzy matches"), Rows.Num() == 4 &&
        Rows[0]->Parameters == Server[2].Parameters && Rows[1]->Parameters == Server[3].Parameters &&
        Rows[2]->Label == TEXT("Text_UObject") && Rows[3]->Label == TEXT("AutoWrapText"));
    First(TEXT(""), TEXT("AutoWrapText"));
    First(TEXT("xyz"), TEXT("AutoWrapText"));

    Local = {Macro};
    Server = {Macro, Macro};
    Server[0].Parameters.Reset();
    Server[0].Replacement = FCliceRange{1, 2, 1, 5};
    Server[1].Parameters = TEXT("(OtherType)");
    First(TEXT("SNe"), TEXT("SNew"));
    TestTrue(TEXT("One placeholder enriched with server range, distinct overload kept"), Rows.Num() == 2 &&
        Rows[0]->Replacement.IsSet() && Rows[0]->Parameters == Macro.Parameters &&
        Rows[1]->Parameters == Server[1].Parameters);
    return !HasAnyErrors();
}
#endif
