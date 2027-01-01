// Included by SCppEditor.cpp so that the tests can assert the actual document
// sent to clice without exposing private editor state through the plugin ABI.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppEditorFragmentTest, "UECppEditor.Slate.Fragment.Boundaries",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppEditorFragmentTest::RunTest(const FString&)
{
    FCppEditorDocument Mixed;
    Mixed.SetText(TEXT("\r\none\rtwo\nthree\r\r\nfour\r"));
    TestEqual(TEXT("Normalize mixed line breaks, preserving blank lines"), Mixed.GetText(),
        FString(TEXT("\none\ntwo\nthree\n\nfour\n")));
    Mixed.SetText(TEXT("plain\n"));
    TestEqual(TEXT("LF document stays intact"), Mixed.GetText(), FString(TEXT("plain\n")));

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
    FCliceDiagnostic Second = Inside;
    Inside.Character = 1;
    Second.Character = 8;
    View->OnDiagnostics({After, Second, Before, Inside});
    View->OnCodeKeyDown(FGeometry(), FKeyEvent(EKeys::F8, FModifierKeysState(), 0u, false, 0, 0));
    TestTrue(TEXT("Next diagnostic uses visible coordinates"), View->CodeText->GetCursorLocation() == FTextLocation(0, 8));
    const FModifierKeysState Shift(true, false, false, false, false, false, false, false, false);
    View->OnCodeKeyDown(FGeometry(), FKeyEvent(EKeys::F8, Shift, 0u, false, 0, 0));
    TestTrue(TEXT("Previous diagnostic ignores hidden context"), View->CodeText->GetCursorLocation() == FTextLocation(0, 1));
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

    // Drive Slate's input method context without a desktop keyboard or language pack.
    const auto Input = StaticCastSharedPtr<SCppCodeText>(View->CodeText);
    const auto IME = Input->InputMethod();
    View->CodeText->SetText(INVTEXT("a"));
    View->CodeText->GoTo(FTextLocation(0, 1));
    IME->BeginComposition();
    IME->SetTextInRange(1, 0, TEXT("n"));
    IME->SetTextInRange(1, 1, TEXT("ni"));
    IME->SetTextInRange(1, 2, TEXT("\u4f60"));
    IME->EndComposition();
    TestEqual(TEXT("IME commit"), Written, FString(TEXT("a\u4f60")));
    View->OnCodeKeyDown(FGeometry(), FKeyEvent(EKeys::Z, Ctrl, 0u, false, 0, 0));
    TestEqual(TEXT("One undo removes the entire composition"), Written, FString(TEXT("a")));
    View->OnCodeKeyDown(FGeometry(), FKeyEvent(EKeys::Y, Ctrl, 0u, false, 0, 0));
    TestEqual(TEXT("Redo restores just the committed text"), Written, FString(TEXT("a\u4f60")));
    auto Hints = MakeShared<FCppCompletionHintsV1>();
    Hints->Entries.Add({TEXT("SNew"), TEXT("(WidgetType, ...)"), TEXT("Widgets/DeclarativeSyntaxSupport.h")});
    Hints->Entries.Add({TEXT("SAssignNew"), TEXT("(ExposeAs, WidgetType, ...)"), {}});
    Hints->Entries.Add({TEXT("BuildPanel"), TEXT("(Owner, ChildType, ...)"), {}});
    Hints->Entries.Add({TEXT("SButton"), {}, TEXT("Widgets/Input/SButton.h")});
    View->CodeText->AddMetadata(Hints);
    const auto CheckHint = [&](FStringView Line, int32 First, const TCHAR* Expected)
    {
        TArray<FCliceCompletion> Rows;
        bool bType = false;
        CollectHostHints(View->State->GetVocabulary(*View->CodeText), *View->CodeText,
            *View->State->SyntaxMarshaller, Line, First, Rows, bType);
        TestTrue(*FString(Line), Expected ? Rows.Num() == 1 &&
            Rows[0].InsertText.Equals(Expected, ESearchCase::CaseSensitive) : Rows.IsEmpty());
    };
    CheckHint(TEXT("SNEW"), 0, TEXT("SNew()"));
    CheckHint(TEXT("SNew(SB"), 5, TEXT("SButton"));
    CheckHint(TEXT("SNew(S"), 5, TEXT("SButton"));
    CheckHint(TEXT("Other(S"), 6, nullptr);
    CheckHint(TEXT("SNew(SN"), 5, nullptr);
    View->ShowHostBuffer(File, TEXT("return SNe"), TEXT("return SNe"));
    TestFalse(TEXT("Legacy data is imported without attaching it to a replacement input"),
        View->CodeText->GetMetaData<FCppCompletionHintsV1>().IsValid());
    CheckHint(TEXT("return SNe"), 7, TEXT("SNew()"));
    CheckHint(TEXT("SNew(SBu"), 5, TEXT("SButton"));
    CheckHint(TEXT("S"), 0, nullptr);
    CheckHint(TEXT("Value. SNe"), 7, nullptr);
    CheckHint(TEXT("this->SNe"), 6, nullptr);
    CheckHint(TEXT("Outer::SNe"), 7, nullptr);
    CheckHint(TEXT("// SNe"), 3, nullptr);
    CheckHint(TEXT("\"SNe"), 1, nullptr);
    CheckHint(TEXT("#define SNe"), 8, nullptr);

    CheckHint(TEXT("SNew("), 5, TEXT("SButton"));
    CheckHint(TEXT("SAssignNew(Get(A,B), SB"), 21, TEXT("SButton"));
    CheckHint(TEXT("SAssignNew(SB"), 11, nullptr);
    CheckHint(TEXT("BuildPanel(Get(A,B), SB"), 21, TEXT("SButton"));
    CheckHint(TEXT("BuildPanel(SB"), 11, nullptr);
    CheckHint(TEXT("FooSNew(S"), 8, nullptr);
    CheckHint(TEXT("Obj.SNew(S"), 9, nullptr);

    using EKind = FCppCompletionEntry::EKind;
    IHostedCppEditor& PublicEditor = *View;
    TArray<FCppCompletionEntry> Entries{
        {TEXT("MakePanel"), EKind::Macro, TEXT("(Owner, Child)"), TEXT("Panel.h"), 1},
        {TEXT("NotASlot"), EKind::Function, TEXT("(ChildType)"), {}},
        {TEXT("CustomPanel"), EKind::Type, {}, TEXT("Custom.h")},
        {TEXT("CustomPanel"), EKind::Type, {}, TEXT("Custom.h")},
        {TEXT("OwnerName"), EKind::Identifier, {}, {}}
    };
    TestTrue(TEXT("Vocabulary API on hosted editor"), PublicEditor.SetCompletionVocabulary(Entries));
    Entries.Reset();
    CheckHint(TEXT("SNe"), 0, nullptr);
    CheckHint(TEXT("Ma"), 0, TEXT("MakePanel()"));
    CheckHint(TEXT("No"), 0, TEXT("NotASlot()"));
    CheckHint(TEXT("Ow"), 0, TEXT("OwnerName"));
    CheckHint(TEXT("MakePanel(C"), 10, nullptr);
    CheckHint(TEXT("MakePanel(Owner, C"), 17, TEXT("CustomPanel"));
    CheckHint(TEXT("NotASlot(C"), 9, nullptr);
    View->ShowHostBuffer(File, TEXT("changed"), TEXT("changed"));
    CheckHint(TEXT("MakePanel(Owner, C"), 17, TEXT("CustomPanel"));
    auto Other = SNew(SCppEditor).WorkspaceRoot(Root).Host(MakeShared<FCppEditorHost>());
    TestTrue(TEXT("No vocabulary leaks between editors"), Other->State->GetVocabulary(*Other->CodeText).IsEmpty());
    Entries.Add({TEXT("AnotherName"), EKind::Identifier, {}, {}});
    Entries.Add({TEXT("AnotherName"), EKind::Identifier, {}, {}});
    Entries.Add({TEXT("ANOTHERNAME"), EKind::Identifier, {}, {}});
    TestTrue(TEXT("Independent file vocabulary"), Other->SetCompletionVocabulary(Entries));
    TestEqual(TEXT("Duplicates collapse, case variants survive"), Other->State->GetVocabulary(*Other->CodeText).Num(), 2);
    View->State->HostHints.AddDefaulted();
    View->State->CompletionLocation = FTextLocation();
    TestTrue(TEXT("Clearing is supported"), PublicEditor.SetCompletionVocabulary({}));
    TestTrue(TEXT("Removing a vocabulary invalidates outstanding rows"),
        View->State->HostHints.IsEmpty() && !View->State->CompletionLocation.IsSet());
    CheckHint(TEXT("Cus"), 0, nullptr);
    CheckHint(TEXT("SNe"), 0, nullptr);
    TestEqual(TEXT("Clearing a fragment leaves the other file alone"), Other->State->GetVocabulary(*Other->CodeText).Num(), 2);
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

// Measure the visible run, not just the LSP reply. The unattached fragment has
// no painting or automatic widget ticks, so pump it at the editor's poll period.
class FCppHighlightScenario final : public IAutomationLatentCommand
{
public:
    FCppHighlightScenario(FAutomationTestBase& InTest, const FString& Root, const FString& Exe)
        : Test(InTest), ShowSemantic(CppSyntax::FHighlightSettings::Get().bSemantic, true)
    {
        auto Fragment = MakeShared<FCppEditorFragment>();
        FString Prelude;
        const FString Header = Root / TEXT("HighlightPrefix.inc");
        if (FPaths::FileExists(Header)) FFileHelper::LoadFileToString(Prelude, *Header);
        Fragment->BuildContext.BindLambda([Prelude](FString& Before, FString& After)
        {
            Before = Prelude + TEXT("struct Script {\nint Bonus;\nint Evaluate(int Value) {\n");
            After = TEXT("\n}\n};\n");
        });
        View = SNew(SCppEditor).WorkspaceRoot(Root).CliceExecutable(Exe)
            .Host(MakeShared<FCppEditorHost>()).Fragment(Fragment);
        View->ShowHostBuffer(Root / TEXT("Highlight.cpp"), TEXT("return Value;"), TEXT("return Value;"));
        Field = View->GetTextWidget();
        Field->UpdateAllAttributes();
        Layout = Field->GetMetaData<FCppCompletionLayoutV1>()->Layout.Pin();
        Keyword = Style(*Layout, 0);
        Plain = Style(*Layout, 7);
        Parameter = Expected(TEXT("parameter"));
        Member = Expected(TEXT("field"));
        Test.TestTrue(TEXT("Distinct lexical and semantic styles"),
            Keyword != Plain && Parameter != Plain && Member != Parameter && Member != Plain);
        Start = FPlatformTime::Seconds();
        static_cast<SWidget&>(*Field).OnFocusReceived(FGeometry(), FFocusEvent(EFocusCause::SetDirectly, 0u));
    }

    bool Update() override
    {
        const double Now = FPlatformTime::Seconds();
        if (Now < NextPoll) return false;
        NextPoll = Now + PollPeriodSeconds;
        View->TickLanguageServerForAutomation();
        const double Elapsed = (FPlatformTime::Seconds() - Start) * 1000.;
        const FString Actual = Style(*Layout, 7);
        if (Elapsed > (Sample ? 20000. : 60000.))
        {
            Test.AddError(FString::Printf(TEXT("Highlight timeout at %d, got %s, status %s"),
                Sample, *Actual, *View->GetServerStatus().ToString()));
            return true;
        }
        if (Sample == EditCount + 2)
        {
            // Change the text back after one poll, while the request for Bonus
            // can still be in flight. A late field result must not color Value.
            ++Sample;
            ReplaceName(TEXT("Value"));
            Start = FPlatformTime::Seconds();
            return false;
        }
        const bool bExpectField = Sample <= EditCount && Sample % 2;
        if (Actual != (bExpectField ? Member : Parameter))
        {
            if (Sample && Actual != Plain)
            {
                Test.AddError(TEXT("A stale style reached the new identifier"));
                return true;
            }
            return false;
        }

        Test.AddInfo(FString::Printf(TEXT("HIGHLIGHT sample=%d ms=%.2f style=%s"), Sample, Elapsed, *Actual));
        if (++Sample > EditCount + 3) return true;
        Start = FPlatformTime::Seconds();
        ReplaceName(Sample % 2 || Sample > EditCount ? TEXT("Bonus") : TEXT("Value"));
        // Undo a change before another poll, leaving the server text unmodified.
        if (Sample == EditCount + 1) ReplaceName(TEXT("Value"));
        Test.TestTrue(TEXT("Keyword stays colored and changed identifier loses its old style synchronously"),
            Style(*Layout, 0) == Keyword && Style(*Layout, 7) == Plain);
        return false;
    }
private:
    static constexpr int32 EditCount = 8;
    void ReplaceName(const TCHAR* Name)
    {
        Field->SelectText(FTextLocation(0, 7), FTextLocation(0, 12));
        Field->InsertTextAtCursor(Name);
    }

    static FString Style(const FSlateTextLayout& InLayout, int32 Column)
    {
        for (const auto& Run : InLayout.GetLineModels()[0].Runs)
        {
            const FTextRange Range = Run.GetTextRange();
            if (Column >= Range.BeginIndex && Column < Range.EndIndex) return Run.GetRun()->GetRunInfo().Name;
        }
        return {};
    }

    FString Expected(const TCHAR* Type) const
    {
        auto Reference = FSlateTextLayout::Create(Field.Get(), Layout->GetDefaultTextStyle());
        FCppSyntaxMarshaller Syntax;
        FCliceSemanticToken Token;
        Token.Type = Type;
        Token.Character = 7;
        Token.Length = 5;
        const FString Source = TEXT("return Value;");
        Syntax.SetSemanticTokens({Token}, Source);
        Syntax.SetText(Source, *Reference);
        return Style(*Reference, 7);
    }

    FAutomationTestBase& Test;
    TSharedPtr<SCppEditor> View;
    TSharedPtr<SMultiLineEditableText> Field;
    TSharedPtr<FSlateTextLayout> Layout;
    TGuardValue<bool> ShowSemantic;
    FString Keyword, Plain, Parameter, Member;
    int32 Sample = 0;
    double Start = 0, NextPoll = 0;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppHighlightTest, "UECppEditor.Slate.Fragment.Highlight",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppHighlightTest::RunTest(const FString&)
{
    const FString Root = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_TEST_HIGHLIGHT_WORKSPACE"));
    const FString Exe = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_TEST_CLICE"));
    if (Root.IsEmpty())
    {
        AddInfo(TEXT("Set UECPPEDITOR_TEST_HIGHLIGHT_WORKSPACE and UECPPEDITOR_TEST_CLICE to test semantic styles."));
        return true;
    }
    if (!TestTrue(TEXT("Isolated highlighting workspace and clice"), FPaths::FileExists(Root / TEXT("compile_commands.json")) &&
        !FPaths::FileExists(Root / TEXT("Highlight.cpp")) && FPaths::FileExists(Exe))) return false;
    FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FCppHighlightScenario>(*this, Root, Exe));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppHighlightPreferencesTest, "UECppEditor.Slate.HighlightPreferences",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppHighlightPreferencesTest::RunTest(const FString&)
{
    using namespace CppSyntax;
    const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
    const FString Ini = Root / TEXT("UECppEditorAutomation") / (FGuid::NewGuid().ToString() + TEXT(".ini"));
    AddInfo(TEXT("Highlighting settings folder: ") + FPaths::GeneratedConfigDir() / FPlatformProperties::PlatformName());
    FHighlightSettings Custom;
    constexpr int32 Keyword = static_cast<int32>(ESyntax::Keyword);
    Custom.Styles[Keyword] = {0xff112233, BoldItalic};
    Custom.SyncDelayMs = 125;
    Custom.bSemantic = false;
    TestTrue(TEXT("Write preferences"), Custom.Save(Ini));
    FHighlightSettings Reloaded;
    Reloaded.Load(Ini);
    TestTrue(TEXT("Named styles, display and delay survive a reload"),
        Reloaded.Styles[Keyword].Color == 0xff112233 && Reloaded.Styles[Keyword].Emphasis == BoldItalic &&
        !Reloaded.bSemantic && Reloaded.SyncDelayMs == 125);
    TestTrue(TEXT("Save defaults over custom settings"), FHighlightSettings().Save(Ini));
    Reloaded.Load(Ini);
    TestTrue(TEXT("No stale overrides after reset"), Reloaded.Styles[Keyword].Color == 0xffc678dd &&
        Reloaded.Styles[Keyword].Emphasis == Regular && Reloaded.bSemantic && Reloaded.SyncDelayMs == 40);
    FFileHelper::SaveStringToFile(TEXT("[Highlighting]\nKeyword=QQQQQQ,Bold\nSyncDelayMs=999\n"), *Ini);
    Reloaded.Load(Ini);
    TestTrue(TEXT("Bad colors ignored and delay bounded"), Reloaded.Styles[Keyword].Color == 0xffc678dd &&
        Reloaded.SyncDelayMs == FHighlightSettings::MaxDelayMs);
    IFileManager::Get().Delete(*Ini);

    // Keep the user's settings file untouched. Exercise the same change signal as the UI.
    const FHighlightSettings Original = FHighlightSettings::Get();
    FHighlightSettings::Get() = FHighlightSettings();
    const TSharedRef<SWidget> Panel = MakeCppHighlightSettingsPanel();
    Panel->SlatePrepass(1.f);
    TestTrue(TEXT("Shared preferences panel has content"), Panel->GetDesiredSize().Y > 0.f);
    int32 Writes = 0;
    const auto Host = MakeShared<FCppEditorHost>();
    Host->OnTextChanged.BindLambda([&](const FText&) { ++Writes; });
    const auto View = SNew(SCppEditor).WorkspaceRoot(Root).Host(Host).Fragment(MakeShared<FCppEditorFragment>());
    const FString Draft = TEXT("return Value;");
    View->ShowHostBuffer(Root / TEXT("ColorTest.cpp"), Draft, TEXT("return 0;"));
    const auto Text = StaticCastSharedRef<SCppCodeText>(View->GetTextWidget().ToSharedRef());
    Text->UpdateAllAttributes();
    const auto Layout = Text->EditingLayout.Pin();
    FCliceSemanticToken Token;
    Token.Type = TEXT("parameter");
    Token.Character = 7;
    Token.Length = 5;
    Text->Syntax->SetSemanticTokens({Token}, Draft);
    Text->Refresh();
    Text->SelectText(FTextLocation(0, 7), FTextLocation(0, 12));
    const auto Cursor = Text->GetCursorLocation();
    const auto KeywordRun = Layout->GetLineModels()[0].Runs[0].GetRun();
    const auto IdentifierStyle = [&]
    {
        for (const auto& Run : Layout->GetLineModels()[0].Runs)
            if (Run.GetTextRange().BeginIndex <= 7 && Run.GetTextRange().EndIndex > 7) return Run.GetRun()->GetRunInfo().Name;
        return FString();
    };
    const FString Parameter = IdentifierStyle();
    TestEqual(TEXT("Parameter initially visible"), Parameter, FString::Printf(TEXT("cpp.%d"), static_cast<int32>(ESyntax::Parameter)));
    FHighlightSettings::Get() = Custom;
    FHighlightSettings::OnStylesChanged().Broadcast();
    TestTrue(TEXT("Keyword run rebuilt even with the same token category"),
        Layout->GetLineModels()[0].Runs[0].GetRun() != KeywordRun);
    TestTrue(TEXT("Semantic color hidden"), IdentifierStyle() != Parameter);
    FHighlightSettings::Get().bSemantic = true;
    FHighlightSettings::OnStylesChanged().Broadcast();
    TestEqual(TEXT("Re-enabling reuses the existing tokens"), IdentifierStyle(), Parameter);
    TestEqual(TEXT("Unchanged draft"), Text->GetText().ToString(), Draft);
    TestEqual(TEXT("Selection preserved"), Text->GetSelectedText().ToString(), FString(TEXT("Value")));
    TestTrue(TEXT("Cursor preserved"), Text->GetCursorLocation() == Cursor);
    TestEqual(TEXT("No host writes"), Writes, 0);
    FHighlightSettings::Get() = Original;
    FHighlightSettings::OnStylesChanged().Broadcast();
    return true;
}
