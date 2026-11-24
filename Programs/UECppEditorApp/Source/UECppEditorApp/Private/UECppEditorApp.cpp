#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "SCppEditor.h"
#include "StandaloneRenderer.h"
#include "Widgets/SWindow.h"
#include "Windows/WindowsHWrapper.h"

#include "RequiredProgramMainCPPInclude.h"

IMPLEMENT_APPLICATION(UECppEditorApp, "UECppEditorApp");

#define LOCTEXT_NAMESPACE "UECppEditorApp"

namespace
{
FString MakeEngineCommandLine(const TCHAR* CommandLine, const FString& LaunchDirectory)
{
    FString ProjectFile;
    if (FParse::Value(CommandLine, TEXT("-Project="), ProjectFile))
    {
        ProjectFile = FPaths::ConvertRelativePathToFull(LaunchDirectory, ProjectFile);
    }
    else
    {
        ProjectFile = FPaths::ConvertRelativePathToFull(
            FPlatformProcess::BaseDir(), TEXT("../../UECppEditorProgram.uproject"));
        if (!IFileManager::Get().FileExists(*ProjectFile))
        {
            return CommandLine;
        }
    }

    FPlatformMisc::SetOverrideProjectDir(FPaths::GetPath(ProjectFile) + TEXT("/"));
    return FString::Printf(TEXT("-Project=\"%s\" %s"), *ProjectFile, CommandLine);
}

void RunEditorWindow(const FString& WorkspaceRoot, const FString& CliceExecutable, const FString& InitialFile)
{
    FSlateApplication::InitHighDPI(true);
    FSlateApplication::InitializeAsStandaloneApplication(GetStandardStandaloneRenderer());

    {
        TSharedRef<SCppEditor> Editor = SNew(SCppEditor)
            .WorkspaceRoot(WorkspaceRoot)
            .CliceExecutable(CliceExecutable)
            .InitialFile(InitialFile);

        TSharedRef<SWindow> Window = SNew(SWindow)
            .Title(LOCTEXT("WindowTitle", "C++ Editor"))
            .ClientSize(FVector2D(1200, 800))
            .SupportsMaximize(true)
            .SupportsMinimize(true)
            [ Editor ];

        Window->SetRequestDestroyWindowOverride(FRequestDestroyWindowOverride::CreateLambda(
            [WeakEditor = TWeakPtr<SCppEditor>(Editor)](const TSharedRef<SWindow>& ClosingWindow)
            {
                const TSharedPtr<SCppEditor> PinnedEditor = WeakEditor.Pin();
                if (!PinnedEditor || PinnedEditor->ConfirmClose())
                {
                    FSlateApplication::Get().RequestDestroyWindow(ClosingWindow);
                }
            }));

        Window->SetOnWindowClosed(FOnWindowClosed::CreateLambda([](const TSharedRef<SWindow>&)
        {
            RequestEngineExit(TEXT("C++ Editor window closed"));
        }));

        FSlateApplication& Slate = FSlateApplication::Get();
        Slate.AddWindow(Window);

        double LastTick = FPlatformTime::Seconds();
        while (!IsEngineExitRequested())
        {
            const double TickStart = FPlatformTime::Seconds();
            Slate.PumpMessages();
            FTSTicker::GetCoreTicker().Tick(static_cast<float>(TickStart - LastTick));
            Slate.Tick();
            LastTick = TickStart;

            const double TimeRemaining = (1.0 / 60.0) - (FPlatformTime::Seconds() - TickStart);
            if (TimeRemaining > 0.0)
            {
                FPlatformProcess::SleepNoStats(static_cast<float>(TimeRemaining));
            }
        }

        Slate.CloseAllWindowsImmediately();
    }

    FSlateApplication::Shutdown();
}
}

int32 WINAPI wWinMain(HINSTANCE Instance, HINSTANCE, PWSTR CommandLine, int32)
{
    hInstance = Instance;

    const FString LaunchDirectory = FPlatformProcess::GetCurrentWorkingDirectory();
    FString WorkspaceRoot;
    FString CliceExecutable;
    FString InitialFile;
    FParse::Value(CommandLine, TEXT("-Workspace="), WorkspaceRoot);
    FParse::Value(CommandLine, TEXT("-Clice="), CliceExecutable);
    FParse::Value(CommandLine, TEXT("-File="), InitialFile);
    WorkspaceRoot = WorkspaceRoot.IsEmpty() ? LaunchDirectory : FPaths::ConvertRelativePathToFull(LaunchDirectory, WorkspaceRoot);

    const FString EngineCommandLine = MakeEngineCommandLine(CommandLine, LaunchDirectory);
    const int32 ExitCode = GEngineLoop.PreInit(*EngineCommandLine);
    if (ExitCode == 0)
    {
        RunEditorWindow(WorkspaceRoot, CliceExecutable, InitialFile);
        FEngineLoop::AppPreExit();
        FModuleManager::Get().UnloadModulesAtShutdown();
    }

    FEngineLoop::AppExit();
    return ExitCode;
}

#undef LOCTEXT_NAMESPACE
