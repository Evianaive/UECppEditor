#include "SCppEditor.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "CppCompletionPopup.h"
#include "CppSyntaxMarshaller.h"
#include "Misc/AutomationTest.h"
#include "SCppFindBar.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Misc/Paths.h"
#include "InputCoreTypes.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppEditingTest, "UECppEditor.Slate.Editing",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppEditingTest::RunTest(const FString&)
{
    const auto Host = MakeShared<FCppEditorHost>();
    const auto Fragment = MakeShared<FCppEditorFragment>();
    bool bLocked = false, bIntercept = false;
    int32 Changes = 0;
    FString Written;
    Fragment->IsReadOnly.BindLambda([&]{ return bLocked; });
    Host->OnTextChanged.BindLambda([&](const FText& T){ ++Changes; Written = T.ToString(); });
    Host->OnKeyDown.BindLambda([&](const FGeometry&, const FKeyEvent& E){
        return bIntercept && E.GetKey() == EKeys::D ? FReply::Handled() : FReply::Unhandled();
    });
    const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
    const auto View = SNew(SCppEditor).WorkspaceRoot(Root).Host(Host).Fragment(Fragment);
    TSharedPtr<SMultiLineEditableText> W;
    auto Show = [&](const FString& Draft, int32 Row, int32 Col, const TCHAR* File = TEXT("A.cpp"))
    {
        View->ShowHostBuffer(Root / File, Draft, Draft);
        W = View->GetTextWidget();
        W->UpdateAllAttributes();
        W->GoTo(FTextLocation(Row, Col));
    };
    const FModifierKeysState Plain, Ctrl(false,false,true,false,false,false,false,false,false),
        Alt(false,false,false,false,true,false,false,false,false), CtrlShift(true,false,true,false,false,false,false,false,false);
    auto Key = [&](FKey K, const FModifierKeysState& Mods)
    {
        return static_cast<SWidget&>(*W).OnKeyDown(FGeometry(), FKeyEvent(K, Mods, 0u, false, 0, 0)).IsEventHandled();
    };
    auto Type = [&](TCHAR C)
    {
        static_cast<SWidget&>(*W).OnKeyChar(FGeometry(), FCharacterEvent(C, Plain, 0u, false));
    };
    auto Check = [&](const TCHAR* Name, const TCHAR* Expected)
    {
        TestEqual(Name, W->GetText().ToString().Replace(TEXT("\r"),TEXT("")), FString(Expected));
    };
    Show(TEXT("    if (x) "),0,11);
    Type('{');
    Check(TEXT("Paired block"), TEXT("    if (x) {}"));
    Key(EKeys::Enter, Plain);
    Check(TEXT("Split block"), TEXT("    if (x) {\n        \n    }"));
    TestTrue(TEXT("Inner indent"), W->GetCursorLocation() == FTextLocation(1,8));
    TestEqual(TEXT("One host notification per operation"), Changes, 2);
    TestEqual(TEXT("Only visible text reaches the host"), Written.Replace(TEXT("\r"), TEXT("")), W->GetText().ToString().Replace(TEXT("\r"), TEXT("")));
    TestTrue(TEXT("Shared context menu builds"), static_cast<ISlateEditableTextWidget&>(*W).BuildContextMenuContent().IsValid());
    static_cast<SWidget&>(*W).OnFocusLost(FFocusEvent(EFocusCause::Mouse,0u));
    Key(EKeys::Z, Ctrl);
    Check(TEXT("Undo after blur"), TEXT("    if (x) {}"));
    Key(EKeys::Y, Ctrl);
    Check(TEXT("Redo after blur"), TEXT("    if (x) {\n        \n    }"));

    Show(TEXT("\t\tChildSlot"), 0, 11);
    Type('[');
    Key(EKeys::Enter, Plain);
    Check(TEXT("Split a tab-indented Slate slot"), TEXT("\t\tChildSlot[\n\t\t\t\n\t\t]"));
    TestTrue(TEXT("Slot content caret"), W->GetCursorLocation() == FTextLocation(1,3));
    Key(EKeys::Tab, Plain);
    Check(TEXT("Tab stays a tab in a tabbed block"), TEXT("\t\tChildSlot[\n\t\t\t\t\n\t\t]"));
    Key(EKeys::Z, Ctrl);
    Key(EKeys::Z, Ctrl);
    Check(TEXT("One undo per slot operation"), TEXT("\t\tChildSlot[]"));
    Show(TEXT("    [   ];"), 0, 5);
    Key(EKeys::Enter, Plain);
    Check(TEXT("Closing slot stays aligned with suffix intact"), TEXT("    [\n        \n    ];"));
    Show(TEXT("    SNew()"), 0, 9);
    Key(EKeys::Enter, Plain);
    Check(TEXT("Multiline call"), TEXT("    SNew(\n        \n    )"));
    Show(TEXT("    // ["), 0, 8);
    Key(EKeys::Enter, Plain);
    Check(TEXT("No block in a comment"), TEXT("    // [\n    "));

    Show(TEXT("Call"),0,4);
    Type('('); Type('['); Type(']'); Type(')');
    Check(TEXT("Owned closers"),TEXT("Call([])"));
    Show(TEXT("return "),0,7);
    Type('"'); Type('\b');
    Check(TEXT("Erase pair"),TEXT("return "));
    Show(TEXT("// comment "),0,11);
    Type('(');
    Check(TEXT("Line comment"),TEXT("// comment ("));
    Show(TEXT("/*\ncomment"),1,7);
    Type('{');
    Check(TEXT("Multiline comment"),TEXT("/*\ncomment{"));
    Show(TEXT("\"str\""),0,4);
    Type('(');
    Check(TEXT("Inside literal"),TEXT("\"str(\""));
    Show(TEXT("Name"),0,0);
    W->SelectAllText();
    Type('[');
    Check(TEXT("Wrap selection"),TEXT("[Name]"));
    Key(EKeys::Z, Ctrl);
    TestEqual(TEXT("Restore selected text"), W->GetSelectedText().ToString(), FString(TEXT("Name")));

    Show(TEXT("    a\n  b\nc"),0,0);
    W->SelectText(FTextLocation(2,0),FTextLocation(0,0));
    Key(EKeys::Slash,Ctrl);
    Check(TEXT("Comment excludes selection end"),TEXT("  //  a\n  //b\nc"));
    Key(EKeys::Slash,Ctrl);
    Check(TEXT("Comment round trip"),TEXT("    a\n  b\nc"));
    Key(EKeys::Down,Alt);
    Check(TEXT("Move block down"),TEXT("c\n    a\n  b"));
    Key(EKeys::Up,Alt);
    Check(TEXT("Move block up"),TEXT("    a\n  b\nc"));
    Show(TEXT("alpha\nbeta"),1,2);
    Key(EKeys::D,Ctrl);
    Check(TEXT("Duplicate last line"),TEXT("alpha\nbeta\nbeta"));
    Key(EKeys::K,CtrlShift);
    Check(TEXT("Delete last line"),TEXT("alpha\nbeta"));
    Key(EKeys::Z,Ctrl);
    Check(TEXT("Undo delete"),TEXT("alpha\nbeta\nbeta"));

    Show(TEXT("one\n\nthree"),0,1);
    Key(EKeys::K,CtrlShift);
    Check(TEXT("Delete preserves adjacent blank line"), TEXT("\nthree"));
    Key(EKeys::Z,Ctrl);
    Check(TEXT("Undo before blank line"), TEXT("one\n\nthree"));
    Show(TEXT("a"),0,1);
    Type('1');
    Show(TEXT("b"),0,1,TEXT("B.cpp"));
    Type('2');
    Show(TEXT("a1"),0,2);
    Key(EKeys::Z,Ctrl);
    Check(TEXT("Undo retained A"),TEXT("a"));
    Show(TEXT("b2"),0,2,TEXT("B.cpp"));
    Key(EKeys::Z,Ctrl);
    Check(TEXT("Independent B"),TEXT("b"));
    Show(TEXT("a"),0,1);
    Key(EKeys::Z,CtrlShift);
    Check(TEXT("Restore redo across views"),TEXT("a1"));
    Show(TEXT("new revision"),0,1);
    Key(EKeys::Z,Ctrl);
    Check(TEXT("External revision invalidates old edits"),TEXT("new revision"));
    bIntercept = true;
    Key(EKeys::D,Ctrl);
    Check(TEXT("Host command takes priority"),TEXT("new revision"));
    bIntercept = false;
    bLocked = true;
    W->UpdateAllAttributes();
    const int32 BeforeChanges = Changes;
    Type('('); Key(EKeys::D,Ctrl); Key(EKeys::Enter,Plain); Key(EKeys::Slash,Ctrl);
    TestEqual(TEXT("Read-only is silent"),Changes,BeforeChanges);
    bLocked = false;

    Show(TEXT("a a\nA\nother"), 0, 0);
    TestTrue(TEXT("Find routed"), Key(EKeys::F,Ctrl));
    TestTrue(TEXT("Close from code"), Key(EKeys::Escape,Plain));
    const auto Layout = W->GetMetaData<FCppCompletionLayoutV1>()->Layout.Pin();
    auto Bar = SNew(SCppFindBar, W.ToSharedRef(), Layout.ToSharedRef());
    Bar->Open(EKeys::H);
    Bar->Query->SetText(INVTEXT("a"));
    Bar->Replacement->SetText(INVTEXT("ab"));
    const int32 BeforeAll = Changes;
    Bar->Replace(true);
    Check(TEXT("Replace visible matches once"), TEXT("ab ab\nab\nother"));
    TestEqual(TEXT("Publish once for all matches"), Changes, BeforeAll+1);
    Key(EKeys::Z,Ctrl);
    Check(TEXT("Single undo of replace all"), TEXT("a a\nA\nother"));
    Bar->Query->SetText(INVTEXT("other"));
    Bar->Replacement->SetText(FText::GetEmpty());
    Bar->Replace(false);
    Check(TEXT("Empty replacement removes one match"), TEXT("a a\nA\n"));
    Key(EKeys::Z,Ctrl);
    Check(TEXT("Undo replacement at end"), TEXT("a a\nA\nother"));
    bLocked = true;
    W->UpdateAllAttributes();
    Bar->Replace(true);
    Check(TEXT("Find bar respects read-only changes"), TEXT("a a\nA\nother"));
    bLocked = false;
    W->UpdateAllAttributes();
    Bar->Open(EKeys::G);
    Bar->Query->SetText(INVTEXT("2"));
    Bar->Next(false);
    TestTrue(TEXT("Jump uses local one-based lines"), W->GetCursorLocation() == FTextLocation(1,0));

    // Compare styles and ranges against a full rebuild after each edit.
    Show(TEXT("int A;\nUPROPERTY(EditAnywhere)\nint B;\n*/\nreturn;"),0,0);
    auto Compare = [&]
    {
        const auto Live = W->GetMetaData<FCppCompletionLayoutV1>()->Layout.Pin();
        auto Cold = FSlateTextLayout::Create(W.Get(), Live->GetDefaultTextStyle());
        FCppSyntaxMarshaller Fresh;
        Fresh.SetText(W->GetText().ToString(), *Cold);
        const auto& A = Live->GetLineModels();
        const auto& B = Cold->GetLineModels();
        if (A.Num()!=B.Num()) return false;
        for (int32 I=0; I<A.Num(); ++I)
        {
            if (!A[I].Text->Equals(*B[I].Text, ESearchCase::CaseSensitive) || A[I].Runs.Num()!=B[I].Runs.Num()) return false;
            for (int32 J=0; J<A[I].Runs.Num(); ++J)
            {
                const auto X=A[I].Runs[J].GetRun(), Y=B[I].Runs[J].GetRun();
                if (X->GetRunInfo().Name!=Y->GetRunInfo().Name || X->GetTextRange()!=Y->GetTextRange()) return false;
            }
        }
        return true;
    };
    Type('/'); Type('*');
    TestTrue(TEXT("Changed lexical state propagates"),Compare());
    Key(EKeys::Z,Ctrl);
    TestTrue(TEXT("Undo restores downstream highlighting"),Compare());
    Show(TEXT("int A;\nint B;\nint C;\n*/\nreturn;"), 1, 0);
    Type('/'); Type('*');
    TestTrue(TEXT("Incremental patch covers all changed lexer states"), Compare());
    Key(EKeys::Z, Ctrl);
    TestTrue(TEXT("Undo updates the same multiline span"), Compare());
    Show(TEXT("int A;\nUPROPERTY(\nEditAnywhere)\nint B;"), 1, 1);
    Type('X');
    TestTrue(TEXT("Removing a reflection macro clears its downstream styles"), Compare());
    Key(EKeys::Z, Ctrl);
    TestTrue(TEXT("Restoring the reflection macro restyles its arguments"), Compare());
    return !HasAnyErrors();
}
#endif
