// Included by SCppEditor.cpp so that the tests can assert the actual document
// sent to clice without exposing private editor state through the plugin ABI.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppEditorFragmentTest, "UECppEditor.Slate.Fragment.Boundaries",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppEditorFragmentTest::RunTest(const FString&)
{
    const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
    const FString File = Root / (FGuid::NewGuid().ToString() + TEXT(".cpp"));
    auto Host = MakeShared<FCppEditorHost>();
    auto Fragment = MakeShared<FCppEditorFragment>();
    bool bLocked = false;
    FString Written;
    int32 ContextCalls = 0, Jump = INDEX_NONE, Changes = 0;
    Fragment->IsReadOnly.BindLambda([&] { return bLocked; });
    Fragment->BuildContext.BindLambda([&](FString& Before, FString& After)
    {
        ++ContextCalls;
        Before = TEXT("struct Script {\r\nint Evaluate() {");
        After = TEXT("}\r\nint Score;\r\n};");
    });
    Fragment->OnContextLocation.BindLambda([&](int32 Line, int32) { Jump = Line; return true; });
    Host->OnTextChanged.BindLambda([&](const FText& Text) { Written = Text.ToString(); ++Changes; });
    auto View = SNew(SCppEditor).WorkspaceRoot(Root).Host(Host).Fragment(Fragment);
    const FString Draft = TEXT("return Sco;");
    View->ShowHostBuffer(File, Draft, Draft);
    TestEqual(TEXT("No eager context for invisible cells"), ContextCalls, 0);
    TestEqual(TEXT("Loading never writes the asset"), Changes, 0);
    TestFalse(TEXT("Loading never starts clice"), View->State->Service().IsRunning());
    View->RefreshFragmentContext();
    View->ShowHostBuffer(File, Draft, Draft);
    TestEqual(TEXT("Line breaks normalized at both boundaries"), View->State->Document.GetText(),
        FString(TEXT("struct Script {\nint Evaluate() {\nreturn Sco;\n}\nint Score;\n};")));
    TestEqual(TEXT("No wrapper in text widget"), View->CodeText->GetText().ToString(), Draft);
    TestEqual(TEXT("First visible line is local"), View->State->FirstLabel(), 0);
    TestTrue(TEXT("Line mapping for F12"), View->State->ToDocument(FTextLocation(0, 8)) == FTextLocation(2, 8));
    TestTrue(TEXT("Jump outside fragment delegated"), View->NavigateTo(File, 4, 4) && Jump == 4);
    TestTrue(TEXT("Jump inside fragment stays local"), View->NavigateTo(File, 2, 3) &&
        View->CodeText->GetCursorLocation() == FTextLocation(0, 3));
    FCliceDiagnostic Before, Inside, After;
    Before.Line = Before.EndLine = 1;
    Inside.Line = Inside.EndLine = 2;
    After.Line = After.EndLine = 3;
    View->OnDiagnostics({Before, Inside, After});
    TestTrue(TEXT("Only visible diagnostics"), View->State->Diagnostics.Num() == 1 && View->State->Diagnostics[0]->Line == 2);
    auto Completion = MakeShared<FCliceCompletion>();
    Completion->InsertText = TEXT("Score");
    Completion->Replacement = FCliceRange{2, 7, 2, 10};
    auto& Extra = Completion->AdditionalEdits.AddDefaulted_GetRef();
    Extra.Line = Extra.EndLine = 0;
    Extra.Text = TEXT("// prelude\n");
    const auto TryApply = [&]
    {
        View->CodeText->GoTo(FTextLocation(0, 10));
        View->State->Completions = { Completion };
        View->State->CompletionLocation = FTextLocation(0, 10);
        View->ApplyCompletion(Completion);
    };
    TryApply();
    TestEqual(TEXT("Additional edit in prefix rejects entire completion"), Changes, 0);
    Extra.Line = Extra.EndLine = 4;
    TryApply();
    TestEqual(TEXT("Additional edit in suffix rejects entire completion"), Changes, 0);
    Completion->AdditionalEdits.Reset();
    bLocked = true;
    View->CodeText->UpdateAllAttributes();
    TryApply();
    TestTrue(TEXT("Read only guard applies to text and completion"), View->CodeText->IsTextReadOnly() && Changes == 0);
    bLocked = false;
    View->CodeText->UpdateAllAttributes();
    TryApply();
    TestEqual(TEXT("Only the completed visible text is published"), Written, FString(TEXT("return Score;")));
    TestEqual(TEXT("No hidden text lost"), View->State->Document.GetText(),
        FString(TEXT("struct Script {\nint Evaluate() {\nreturn Score;\n}\nint Score;\n};")));
    const FString Existing = TEXT("return Credit (7);");
    View->CodeText->SetText(FText::FromString(Existing));
    const FTextLocation Middle(0, 9);
    View->CodeText->GoTo(Middle);
    const auto Call = MakeShared<FCliceCompletion>();
    Call->Label = TEXT("Credit");
    Call->InsertText = TEXT("Credit()");
    Call->Parameters = TEXT("(int Points)");
    Call->Replacement = FCliceRange{2, 7, 2, 9};
    View->State->CompletionLocation = Middle;
    View->State->Completions = { Call };
    const int32 BeforeClick = Changes;
    View->ApplyCompletion(Completion);
    TestTrue(TEXT("Click from an older result cannot edit the new list"), Changes == BeforeClick &&
        View->State->Completions.Contains(Call));
    View->ApplyCompletion(Call);
    TestTrue(TEXT("Middle-of-word acceptance preserves whitespace and arguments"),
        View->CodeText->GetText().ToString() == Existing && View->CodeText->GetCursorLocation() == FTextLocation(0, 13));
    View->CodeText->SetText(INVTEXT("return Cr;"));
    View->CodeText->GoTo(Middle);
    View->State->CompletionLocation = Middle;
    View->State->Completions = { Call };
    View->ApplyCompletion(Call);
    TestTrue(FString::Printf(TEXT("Argument placeholder stays local to the body without inserting UI text (%s, column %d)"),
        *Written, View->CodeText->GetCursorLocation().GetOffset()),
        Written == TEXT("return Credit();") && View->CodeText->GetCursorLocation() == FTextLocation(0, 14));
    const FModifierKeysState Ctrl(false, false, true, false, false, false, false, false, false);
    TestFalse(TEXT("Asset toolkit owns Ctrl+S"),
        View->OnCodeKeyDown(FGeometry(), FKeyEvent(EKeys::S, Ctrl, 0u, false, 0, 0)).IsEventHandled());
    TestFalse(TEXT("Virtual source has no save action"), View->SaveDocument());
    TestFalse(TEXT("No generated cpp file"), FPaths::FileExists(File));
    return !HasAnyErrors();
}

class FCppEditorFragmentScenario final : public IAutomationLatentCommand
{
public:
    FCppEditorFragmentScenario(FAutomationTestBase& InTest, const FString& Root, const FString& Exe)
        : Test(InTest)
    {
        for (int32 I = 0; I < 2; ++I)
        {
            const auto Fragment = MakeShared<FCppEditorFragment>();
            Fragment->bCompact = I == 1;
            Fragment->BuildContext.BindLambda([I](FString& Before, FString& After)
            {
                Before = FString::Printf(TEXT("struct Script%d {\nint Evaluate(int Value) {\n"), I);
                After = TEXT("\n}\nint ApplyBonus(int X) { return X * 3; }\n")
                    TEXT("int ApplyBoost();\nint ApplyBuff();\nint ApplyBlock();\n};\n");
            });
            Fragment->OnContextLocation.BindLambda([this, I](int32 Row, int32 Column)
            {
                if (I == Current && Row == 4 && Column == 4) bFound = true;
                return bFound;
            });
            const auto View = SNew(SCppEditor).WorkspaceRoot(Root).CliceExecutable(Exe)
                .Host(MakeShared<FCppEditorHost>()).Fragment(Fragment);
            const FString File = Root / (I ? TEXT("FragmentB.cpp") : TEXT("FragmentA.cpp"));
            const FString Body = TEXT("return ApplyBonus(Value);");
            View->ShowHostBuffer(File, Body, Body);
            Views.Add(View);
        }
        Test.TestTrue(TEXT("One idle service per workspace"), Views[0]->State->Session == Views[1]->State->Session &&
            Views[0]->State->Session && !Views[0]->State->Session->Client.IsRunning());
        Views[0]->RequestDefinition(FTextLocation(0, 9));
        Test.TestTrue(TEXT("The first F12 starts the client and is queued"), Views[0]->State->DeferredDefinition.IsSet());
    }

    ~FCppEditorFragmentScenario() override
    {
        for (const auto& View : Views)
        {
            View->State->Fragment->OnContextLocation.Unbind();
            View->State->Host->OnTextChanged.Unbind();
        }
        if (Window) Window->RequestDestroyWindow();
    }

    bool Update() override
    {
        SCppEditor& View = *Views[Current];
        View.TickLanguageServerForAutomation();
        const double Now = FPlatformTime::Seconds();
        if (Now > Deadline || !View.State->Service().IsRunning())
        {
            Test.AddError(FString::Printf(TEXT("Fragment %d query failed. %s %s"), Current,
                *View.GetServerStatus().ToString(), *View.State->DocumentMessage.ToString()));
            return true;
        }
        if (Window)
        {
            if (View.State->Completions.IsEmpty())
            {
                if (View.State->CompletionLocation.IsSet() && View.CodeText->HasKeyboardFocus()) return false;
                Test.AddError(TEXT("No visible completions for the method in the hidden class context."));
                return true;
            }
            auto& State = *View.State;
            if (!Test.TestTrue(TEXT("Compact list opens without stealing focus"),
                State.CompletionAnchor && State.CompletionAnchor->IsOpen() && View.CodeText->HasKeyboardFocus() &&
                View.GetCompletionVisibility() == EVisibility::Visible)) return true;
            if (!FParse::Param(FCommandLine::Get(), TEXT("NullRHI")))
            {
                const double ListHeight = State.CompletionBox->GetCachedGeometry().GetLocalSize().Y;
                if (ListHeight <= 0.) return false;
                const double EditorHeight = View.GetCachedGeometry().GetLocalSize().Y;
                Test.AddInfo(FString::Printf(TEXT("Popup %.0f px, compact input %.0f px, %d items"),
                    ListHeight, EditorHeight, State.Completions.Num()));
                Test.TestTrue(TEXT("Popup is taller than its one-line input"), ListHeight > EditorHeight);
            }
            const auto* Item = View.State->Completions.FindByPredicate([](const auto& Candidate)
            {
                return Candidate->InsertText.StartsWith(TEXT("ApplyBonus"));
            });
            if (!Test.TestNotNull(TEXT("Ctrl+Space suggests ApplyBonus"), Item)) return true;
            const auto Selected = *Item;
            Test.TestTrue(TEXT("clice supplies parameter and result separately from the insertion"),
                Selected->Parameters.Contains(TEXT("int X")) && Selected->Description == TEXT("int") &&
                Selected->InsertText == TEXT("ApplyBonus()"));
            View.ApplyCompletion(Selected);
            Test.TestFalse(TEXT("Accept closes the list"), State.CompletionAnchor->IsOpen());
            Test.AddInfo(FString::Printf(TEXT("Ctrl+Space published '%s'"), *Written));
            Test.TestTrue(TEXT("No hidden context written back to host"),
                Written.StartsWith(TEXT("return ApplyBonus")) && Written == View.CodeText->GetText().ToString() &&
                !Written.Contains(TEXT("struct Script")) && !Written.Contains(TEXT("int ApplyBonus")) &&
                View.State->Document.GetText() == View.State->Prefix + Written + View.State->Suffix);
            return true;
        }
        if (bFound)
        {
            Test.AddInfo(FString::Printf(TEXT("clice found ApplyBonus at 5:5 from fragment %d"), Current));
            if (Current == 1)
            {
                Test.TestFalse(TEXT("Second document exists only in memory"), FPaths::FileExists(View.State->Document.GetPath()));
                // Give the real Slate text input focus. Completion responses
                // are intentionally dropped if focus or the caret has moved.
                Window = SNew(SWindow).ClientSize(FVector2D(720, 280))
                    [SNew(SVerticalBox) + SVerticalBox::Slot().AutoHeight()[Views[Current]]];
                auto& Slate = FSlateApplication::Get();
                Slate.AddWindow(Window.ToSharedRef());
                Slate.SetKeyboardFocus(View.CodeText, EFocusCause::SetDirectly);
                if (!Test.TestTrue(TEXT("Fragment owns keyboard focus"), View.CodeText->HasKeyboardFocus())) return true;
                View.State->Host->OnTextChanged.BindLambda([this](const FText& Text) { Written = Text.ToString(); });
                const FString Draft = TEXT("return ApplyB");
                View.CodeText->SetText(FText::FromString(Draft));
                View.CodeText->GoTo(FTextLocation(0, Draft.Len()));
                const FModifierKeysState Ctrl(false, false, true, false, false, false, false, false, false);
                Test.TestTrue(TEXT("Ctrl+Space requests a real completion"),
                    View.OnCodeKeyDown(FGeometry(), FKeyEvent(EKeys::SpaceBar, Ctrl, 0u, false, 0, 0)).IsEventHandled() &&
                    View.State->CompletionLocation.IsSet());
                return false;
            }
            Current = 1;
            bFound = false;
            Views[1]->RequestDefinition(FTextLocation(0, 9));
            Test.TestTrue(TEXT("Focus reuses ready client and releases old view"), !View.State->bActive &&
                !View.IsLanguageServerReady() && View.State->Prefix.IsEmpty() && Views[1]->IsLanguageServerReady());
            return false;
        }
        return false;
    }
private:
    FAutomationTestBase& Test;
    TArray<TSharedRef<SCppEditor>> Views;
    TSharedPtr<SWindow> Window;
    FString Written;
    int32 Current = 0;
    bool bFound = false;
    double Deadline = FPlatformTime::Seconds() + 60.0;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppEditorFragmentServerTest, "UECppEditor.Slate.Fragment.Clice",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppEditorFragmentServerTest::RunTest(const FString&)
{
    const FString Root = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_TEST_FRAGMENT_WORKSPACE"));
    const FString Exe = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_TEST_CLICE"));
    if (Root.IsEmpty())
    {
        AddInfo(TEXT("Set UECPPEDITOR_TEST_FRAGMENT_WORKSPACE and UECPPEDITOR_TEST_CLICE to exercise real F12 requests."));
        return true;
    }
    if (!TestTrue(TEXT("Isolated workspace and clice"), FPaths::FileExists(Root / TEXT("compile_commands.json")) &&
        !FPaths::FileExists(Root / TEXT("FragmentA.cpp")) && !FPaths::FileExists(Root / TEXT("FragmentB.cpp")) &&
        FPaths::FileExists(Exe))) return false;
    FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FCppEditorFragmentScenario>(*this, Root, Exe));
    return true;
}
