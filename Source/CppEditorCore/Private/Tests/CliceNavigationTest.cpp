#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS

#include "CliceClient.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"

namespace
{
const FString FixtureSource =
    TEXT("#include \"Fixture.h\"\n")
    TEXT("int Run() {\n")
    TEXT("    FProbe Probe;\n")
    TEXT("    return Probe.Value();\n")
    TEXT("}\n");

const FString IncludePrefix = TEXT("#include \"Probe/Ex");
const FString IndexedPrefix = TEXT("void Consume() { UECppIndexedPro");

// Cursor positions count from zero. The completion is requested just after the dot.
constexpr int32 IncludeCharacter = 10;
constexpr int32 UseLine = 3;
constexpr int32 MemberCharacter = 17;
constexpr int32 DefinitionLine = 2;
constexpr double RequestTimeout = 30.0;

bool WriteUtf8(const FString& Text, const FString& Path)
{
    return FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}

bool WriteFixture(const FString& Directory, const FString& Source, const FString& Header, const FString& Compiler)
{
    const FString ProbeDirectory = Directory / TEXT("Probe");
    const FString Provider = Directory / TEXT("Provider.cpp");
    if (!IFileManager::Get().MakeDirectory(*ProbeDirectory, true)
        || !WriteUtf8(FixtureSource, Source)
        || !WriteUtf8(TEXT("#pragma once\nstruct FProbe {\n    int Value() const { return 4; }\n};\n"), Header)
        || !WriteUtf8(TEXT("#pragma once\nstruct UECppIndexedProbe { int Value; };\n"),
            ProbeDirectory / TEXT("ExternalProbe.hpp"))
        || !WriteUtf8(TEXT("#include \"Probe/ExternalProbe.hpp\"\nUECppIndexedProbe ExportProbe() { return {}; }\n"),
            Provider)
        || !WriteUtf8(TEXT("[workers]\nbackground_delay_ms = 0\n\n[[rules]]\nbackground_index = true\n"),
            Directory / TEXT("clice.toml")))
    {
        return false;
    }

    TArray<TSharedPtr<FJsonValue>> Entries;
    for (const FString& File : {Source, Provider})
    {
        const TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("directory"), Directory);
        Entry->SetStringField(TEXT("file"), File);
        Entry->SetArrayField(TEXT("arguments"), {
            MakeShared<FJsonValueString>(Compiler),
            MakeShared<FJsonValueString>(TEXT("/nologo")),
            MakeShared<FJsonValueString>(TEXT("/std:c++20")),
            MakeShared<FJsonValueString>(TEXT("/I") + Directory),
            MakeShared<FJsonValueString>(TEXT("/c")),
            MakeShared<FJsonValueString>(File)
        });
        Entries.Add(MakeShared<FJsonValueObject>(Entry));
    }
    FString Database;
    const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Database);
    return FJsonSerializer::Serialize(Entries, Writer)
        && WriteUtf8(Database, Directory / TEXT("compile_commands.json"));
}

class FRunCliceNavigation final : public IAutomationLatentCommand
{
public:
    FRunCliceNavigation(FAutomationTestBase& InTest, FString InExecutable, FString InDirectory, FString InSource,
        FString InHeader)
        : Test(InTest)
        , Executable(MoveTemp(InExecutable))
        , Directory(MoveTemp(InDirectory))
        , Source(MoveTemp(InSource))
        , Header(MoveTemp(InHeader))
    {
        Client.OnStatus.BindLambda([this](const FString& Status) { LastStatus = Status; });
        Client.OnDocumentLinks.BindLambda([this](const TArray<FCliceDocumentLink>& Results) { Links = Results; });
        Client.OnDefinitions.BindLambda([this](const TArray<FCliceLocation>& Results)
        {
            Definitions = Results;
            ++DefinitionReplies;
        });
        Client.OnCompletions.BindLambda([this](const TArray<FCliceCompletion>& Results) { Completions = Results; });
    }

    virtual bool Update() override
    {
        if (Phase == EPhase::Start)
        {
            Client.OpenDocument(Source, FixtureSource);
            if (!Client.Start(Executable, Directory))
            {
                return Fail(TEXT("Could not start clice"));
            }
            WaitFor(EPhase::Initialize);
            return false;
        }

        Client.Tick();
        if (Phase == EPhase::Stop && !Client.IsRunning())
        {
            return true;
        }
        if (!Client.IsRunning())
        {
            return Fail(TEXT("clice stopped before the navigation checks finished"));
        }
        if (FPlatformTime::Seconds() >= Deadline && Phase != EPhase::DrainObsoleteReply)
        {
            return Fail(TEXT("Timed out waiting for clice"));
        }

        switch (Phase)
        {
        case EPhase::Initialize:
            if (Client.IsReady())
            {
                if (!Client.SupportsDocumentLinks() || !Client.RequestDocumentLinks())
                {
                    return Fail(TEXT("Could not request document links"));
                }
                WaitFor(EPhase::Links);
            }
            break;

        case EPhase::Links:
            if (Links.IsSet())
            {
                const bool bFound = Links->ContainsByPredicate([this](const FCliceDocumentLink& Link)
                {
                    return FPaths::IsSamePath(Link.Target.Path, Header)
                        && Link.Source.Line == 0 && Link.Source.EndLine == 0
                        && Link.Source.Character <= IncludeCharacter && Link.Source.EndCharacter > IncludeCharacter;
                });
                if (!Test.TestTrue(TEXT("The include links to Fixture.h and covers its spelling"), bFound))
                {
                    return true;
                }
                if (!Client.RequestDefinition(UseLine, MemberCharacter))
                {
                    return Fail(TEXT("Could not request the Value definition"));
                }
                WaitFor(EPhase::Definition);
            }
            break;

        case EPhase::Definition:
            if (Definitions.IsSet())
            {
                const bool bFound = Definitions->ContainsByPredicate([this](const FCliceLocation& Location)
                {
                    return FPaths::IsSamePath(Location.Path, Header) && Location.Range.Line == DefinitionLine;
                });
                if (!Test.TestTrue(TEXT("Probe.Value() resolves to Value in Fixture.h"), bFound))
                {
                    return true;
                }

                // Queue another query but change the snapshot before pumping any replies.
                if (!Client.RequestDefinition(UseLine, MemberCharacter))
                {
                    return Fail(TEXT("Could not queue the definition that will become obsolete"));
                }
                Client.ChangeDocument(FixtureSource.Replace(TEXT("Probe.Value()"), TEXT("Probe.")));
                Completions.Reset();
                if (!Client.IsCompletionTriggerCharacter(TEXT("."))
                    || !Client.RequestCompletion(UseLine, MemberCharacter, ECliceCompletionTrigger::TriggerCharacter, TEXT(".")))
                {
                    return Fail(TEXT("Could not request completion triggered by the dot"));
                }
                WaitFor(EPhase::Completion);
            }
            break;

        case EPhase::Completion:
            if (Completions.IsSet())
            {
                const bool bFound = Completions->ContainsByPredicate([](const FCliceCompletion& Completion)
                {
                    return Completion.Label == TEXT("Value") && Completion.InsertText.StartsWith(TEXT("Value"));
                });
                Test.TestTrue(TEXT("Dot-triggered completion offers Value for the unsaved draft"), bFound);
                WaitFor(EPhase::DrainObsoleteReply, 0.25);
            }
            break;

        case EPhase::DrainObsoleteReply:
            if (FPlatformTime::Seconds() >= Deadline)
            {
                Test.TestEqual(TEXT("The obsolete definition reply is not delivered"), DefinitionReplies, 1);
                Client.ChangeDocument(IncludePrefix + TEXT("\nvoid Consume() {}\n"));
                Completions.Reset();
                if (!Client.RequestCompletion(0, IncludePrefix.Len()))
                {
                    return Fail(TEXT("Could not request quoted include completion"));
                }
                WaitFor(EPhase::IncludeCompletion);
            }
            break;

        case EPhase::IncludeCompletion:
            if (Completions.IsSet())
            {
                const bool bFound = Completions->ContainsByPredicate([](const FCliceCompletion& Completion)
                {
                    return Completion.Label == TEXT("ExternalProbe.hpp")
                        && Completion.InsertText == TEXT("ExternalProbe.hpp\"")
                        && Completion.Replacement.IsSet() && Completion.Replacement->Line == 0
                        && Completion.Replacement->Character == IncludePrefix.Len() - 2
                        && Completion.Replacement->EndLine == 0
                        && Completion.Replacement->EndCharacter == IncludePrefix.Len();
                });
                Test.TestTrue(TEXT("Quoted header completion replaces Ex and inserts the closing quote"), bFound);

                Client.ChangeDocument(IndexedPrefix + TEXT("; }\n"));
                if (!RequestIndexedCompletion())
                {
                    return Fail(TEXT("Could not request indexed symbol completion"));
                }
                WaitFor(EPhase::IndexedCompletion);
            }
            break;

        case EPhase::IndexedCompletion:
            if (Completions.IsSet())
            {
                const FCliceCompletion* Indexed = Completions->FindByPredicate([](const FCliceCompletion& Completion)
                {
                    return Completion.Label == TEXT("UECppIndexedProbe");
                });
                if (Indexed)
                {
                    Test.TestEqual(TEXT("Indexed completion inserts the external symbol"), Indexed->InsertText,
                        FString(TEXT("UECppIndexedProbe")));
                    const bool bHasInclude = Indexed->AdditionalEdits.ContainsByPredicate([](const FCliceTextEdit& Edit)
                    {
                        return Edit.Line == 0 && Edit.Character == 0 && Edit.EndLine == 0 && Edit.EndCharacter == 0
                            && Edit.Text == TEXT("#include \"Probe/ExternalProbe.hpp\"\n");
                    });
                    Test.TestTrue(TEXT("Indexed completion decodes the additional include edit at 0:0"), bHasInclude);
                    Client.Stop();
                    WaitFor(EPhase::Stop);
                }
                else if (FPlatformTime::Seconds() >= NextIndexedRequestAt && !RequestIndexedCompletion())
                {
                    return Fail(TEXT("Could not retry completion while clice indexes Provider.cpp"));
                }
            }
            break;

        default:
            break;
        }
        return false;
    }

private:
    enum class EPhase
    {
        Start,
        Initialize,
        Links,
        Definition,
        Completion,
        DrainObsoleteReply,
        IncludeCompletion,
        IndexedCompletion,
        Stop
    };

    void WaitFor(EPhase NextPhase, double Seconds = RequestTimeout)
    {
        Phase = NextPhase;
        Deadline = FPlatformTime::Seconds() + Seconds;
    }

    bool RequestIndexedCompletion()
    {
        // The server only offers the external symbol after the provider enters its index.
        Completions.Reset();
        NextIndexedRequestAt = FPlatformTime::Seconds() + 0.25;
        return Client.RequestCompletion(0, IndexedPrefix.Len());
    }

    bool Fail(const FString& Reason)
    {
        Test.AddError(FString::Printf(TEXT("%s. Last server status: %s. Fixture: %s"),
            *Reason, *LastStatus, *Directory));
        return true;
    }

    FAutomationTestBase& Test;
    FString Executable;
    FString Directory;
    FString Source;
    FString Header;
    FString LastStatus;
    FCliceClient Client;
    TOptional<TArray<FCliceDocumentLink>> Links;
    TOptional<TArray<FCliceLocation>> Definitions;
    TOptional<TArray<FCliceCompletion>> Completions;
    EPhase Phase = EPhase::Start;
    double Deadline = 0.0;
    double NextIndexedRequestAt = 0.0;
    int32 DefinitionReplies = 0;
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCliceNavigationTest, "UECppEditor.Core.CliceNavigation",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCliceNavigationTest::RunTest(const FString& Parameters)
{
    const FString Executable = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_TEST_CLICE"));
    const FString Compiler = FPlatformMisc::GetEnvironmentVariable(TEXT("UECPPEDITOR_TEST_COMPILER"));
    if (Executable.IsEmpty() && Compiler.IsEmpty())
    {
        AddInfo(TEXT("Skipping clice integration. Set UECPPEDITOR_TEST_CLICE and UECPPEDITOR_TEST_COMPILER to run it."));
        return true;
    }

    const FString CompilerName = FPaths::GetCleanFilename(Compiler);
    if (!TestTrue(TEXT("UECPPEDITOR_TEST_CLICE is an absolute path to clice.exe"),
            FPaths::GetCleanFilename(Executable) == TEXT("clice.exe")
            && !FPaths::IsRelative(Executable) && FPaths::FileExists(Executable))
        || !TestTrue(TEXT("UECPPEDITOR_TEST_COMPILER is an absolute path to cl.exe or clang-cl.exe"),
            (CompilerName == TEXT("cl.exe") || CompilerName == TEXT("clang-cl.exe"))
            && !FPaths::IsRelative(Compiler) && FPaths::FileExists(Compiler)))
    {
        return false;
    }

    const FString Directory = FPaths::ConvertRelativePathToFull(
        FPaths::ProjectSavedDir() / TEXT("UECppEditorAutomation") / FGuid::NewGuid().ToString());
    const FString Source = Directory / TEXT("Fixture.cpp");
    const FString Header = Directory / TEXT("Fixture.h");
    if (!TestTrue(TEXT("The isolated clice fixture and compilation database were written"),
            WriteFixture(Directory, Source, Header, Compiler)))
    {
        return false;
    }
    AddInfo(FString::Printf(TEXT("Running clice integration in %s"), *Directory));
    FAutomationTestFramework::Get().EnqueueLatentCommand(
        MakeShared<FRunCliceNavigation>(*this, Executable, Directory, Source, Header));
    return true;
}

#endif
