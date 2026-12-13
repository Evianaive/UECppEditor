// Included with SCppEditor to exercise its file switching and delayed synchronization.
class FCppEditorDraftRefreshScenario final : public IAutomationLatentCommand
{
public:
    FCppEditorDraftRefreshScenario(FAutomationTestBase& InTest, const FString& Workspace, const FString& Executable)
        : Test(InTest)
        , Rules(Workspace / TEXT("Source/CppEdDraftLab/CppEdDraftLab.Build.cs"))
        , Database(Workspace / TEXT("compile_commands.json"))
        , Files{Workspace / TEXT("Source/CppEdDraftLab/Private/DraftA.h"),
            Workspace / TEXT("Source/CppEdDraftLab/Private/DraftB.cpp"),
            Workspace / TEXT("Source/CppEdDraftLab/Private/DraftC.cpp")}
        , Editor(SNew(SCppEditor).WorkspaceRoot(Workspace).CliceExecutable(Executable).InitialFile(Files[0]))
    {
        Editor->State->Client.OnStatus.BindLambda([this](const FString& Status)
        {
            Editor->OnServerStatus(Status);
            if (Status == TEXT("clice connected."))
            {
                ++Connections;
            }
            bExportFailed |= Status.StartsWith(TEXT("Compilation database export failed."));
        });
        Editor->State->Client.OnDefinitions.BindLambda([this](const TArray<FCliceLocation>& Locations)
        {
            bFoundDefinition |= Locations.ContainsByPredicate([this](const FCliceLocation& Location)
            {
                return FPaths::IsSamePath(Location.Path, Files[QueryIndex]) && Location.Range.Line == 2;
            });
        });
    }

    ~FCppEditorDraftRefreshScenario() override
    {
        Editor->State->Client.OnStatus.Unbind();
        Editor->State->Client.OnDefinitions.Unbind();
        Editor->State->Client.Stop();
    }

    bool Update() override
    {
        Editor->TickLanguageServer(0.0, 0.0f);
        const double Now = FPlatformTime::Seconds();
        if (Now >= Deadline)
        {
            Test.AddError(FString::Printf(TEXT("Draft refresh timed out in phase %d, document %d. clice status: %s"),
                static_cast<int32>(Phase), QueryIndex, *Editor->State->ServerMessage.ToString()));
            return true;
        }

        if (Phase == EPhase::Initial && Connections == 1)
        {
            return !CreateDrafts();
        }
        if (Phase == EPhase::FailedExport && bExportFailed)
        {
            FString Current;
            if (!Test.TestTrue(TEXT("A rejected Build.cs update leaves the old database and server usable"),
                FFileHelper::LoadFileToString(Current, *Database) && Current.Equals(OriginalDatabase, ESearchCase::CaseSensitive)
                    && Connections == 1 && Editor->State->Client.IsReady()))
            {
                return true;
            }
            if (!WriteRules(UpdatedRules))
            {
                return true;
            }
            Test.AddInfo(TEXT("Rejected Build.cs export preserved the original database and clice session."));
            WaitFor(EPhase::Reconnect);
        }
        if (Phase == EPhase::Reconnect && Connections == 2)
        {
            if (!Test.TestTrue(TEXT("All three files are still unsaved"), Editor->HasUnsavedChanges()
                && Editor->State->RetainedDocuments.Num() == 2 && Editor->IsCurrentDocumentDirty()))
            {
                return true;
            }
            Test.AddInfo(TEXT("clice reconnected after publishing the replacement compilation database."));
            return !OpenForQuery(0);
        }
        if (Phase == EPhase::Query)
        {
            if (bFoundDefinition)
            {
                FString DiskText;
                Test.TestTrue(TEXT("The draft-only definition resolves with the new macro while the disk file is unchanged"),
                    FFileHelper::LoadFileToString(DiskText, *Files[QueryIndex])
                        && DiskText.Equals(OriginalFiles[QueryIndex], ESearchCase::CaseSensitive));
                Test.AddInfo(FString::Printf(TEXT("Restored draft-only definition in %s with UECPPEDITOR_DB_PROBE=2."),
                    *FPaths::GetCleanFilename(Files[QueryIndex])));
                return QueryIndex + 1 == UE_ARRAY_COUNT(Files) || !OpenForQuery(QueryIndex + 1);
            }
            if (Now >= NextQuery)
            {
                const FString Call = FString::Printf(TEXT("int UseDraft%d() { return "), QueryIndex);
                Editor->State->Client.RequestDefinition(3, Call.Len() + 2);
                NextQuery = Now + 0.5;
            }
        }
        return false;
    }

private:
    enum class EPhase { Initial, FailedExport, Reconnect, Query };

    bool CreateDrafts()
    {
        FString InitialRules;
        if (!Test.TestTrue(TEXT("First connection has an automatically published database"),
            FPaths::FileExists(Database + TEXT(".uecppeditor"))
                && FFileHelper::LoadFileToString(OriginalDatabase, *Database)
                && FFileHelper::LoadFileToString(InitialRules, *Rules)
                && InitialRules.Contains(TEXT("UECPPEDITOR_DB_PROBE=1"))))
        {
            return false;
        }
        UpdatedRules = InitialRules.Replace(TEXT("UECPPEDITOR_DB_PROBE=1"), TEXT("UECPPEDITOR_DB_PROBE=2"));
        for (int32 Index = 0; Index < UE_ARRAY_COUNT(Files); ++Index)
        {
            if (!Test.TestTrue(TEXT("The test file can be opened"),
                Editor->OpenFile(Files[Index]) && FFileHelper::LoadFileToString(OriginalFiles[Index], *Files[Index])))
            {
                return false;
            }
            Drafts[Index] = FString::Printf(
                TEXT("// UTF-16 draft \U0001F984\n#if UECPPEDITOR_DB_PROBE == 2\n")
                TEXT("int DraftSymbol%d() { return %d; }\nint UseDraft%d() { return DraftSymbol%d(); }\n#endif\n"),
                Index, Index, Index, Index);
            Editor->CodeText->SetText(FText::AsCultureInvariant(Drafts[Index]));
            if (Index == 0 && !Test.TestTrue(TEXT("Failed navigation keeps the pending header edit"),
                !Editor->OpenFile(Files[Index] + TEXT(".missing")) && Editor->State->PendingChangeTime.IsSet()))
            {
                return false;
            }
        }
        Test.AddInfo(TEXT("Edited a header and two source files without saving, switching before the debounce elapsed."));
        Test.AddExpectedError(TEXT("Compilation database export failed."), EAutomationExpectedErrorFlags::Contains, 0, false);
        WaitFor(EPhase::FailedExport);
        return WriteRules(InitialRules + TEXT("\nthis is invalid C# !\n"));
    }

    bool WriteRules(const FString& Text)
    {
        return Test.TestTrue(TEXT("The isolated fixture Build.cs was updated"),
            FFileHelper::SaveStringToFile(Text, *Rules, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));
    }

    bool OpenForQuery(int32 Index)
    {
        QueryIndex = Index;
        bFoundDefinition = false;
        NextQuery = 0.0;
        WaitFor(EPhase::Query, 40.0);
        return Test.TestTrue(TEXT("Reopening the file selects the exact retained draft"),
            Editor->OpenFile(Files[Index]) && Editor->State->Document.GetText().Equals(Drafts[Index], ESearchCase::CaseSensitive));
    }

    void WaitFor(EPhase Next, double Seconds = 150.0)
    {
        Phase = Next;
        Deadline = FPlatformTime::Seconds() + Seconds;
    }

    FAutomationTestBase& Test;
    FString Rules;
    FString Database;
    FString Files[3];
    FString OriginalFiles[3];
    FString Drafts[3];
    TSharedRef<SCppEditor> Editor;
    FString OriginalDatabase;
    FString UpdatedRules;
    double Deadline = FPlatformTime::Seconds() + 150.0;
    double NextQuery = 0.0;
    EPhase Phase = EPhase::Initial;
    int32 Connections = 0;
    int32 QueryIndex = 0;
    bool bExportFailed = false;
    bool bFoundDefinition = false;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppEditorDraftRefreshTest, "UECppEditor.Slate.DraftRefresh",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::ProductFilter)

bool FCppEditorDraftRefreshTest::RunTest(const FString& Parameters)
{
    const FString Workspace = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_TEST_DRAFT_WORKSPACE"));
    if (Workspace.IsEmpty())
    {
        AddInfo(TEXT("Set UECPPEDITOR_TEST_DRAFT_WORKSPACE to run the isolated UBT and clice integration test."));
        return true;
    }
    const FString Executable = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_TEST_CLICE"));
    if (!TestTrue(TEXT("An isolated UE project and clice executable are present"),
        FPaths::FileExists(Workspace / TEXT("CppEdDraftLab.uproject")) && FPaths::FileExists(Executable)))
    {
        return false;
    }
    FAutomationTestFramework::Get().EnqueueLatentCommand(
        MakeShared<FCppEditorDraftRefreshScenario>(*this, Workspace, Executable));
    return true;
}
