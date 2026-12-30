#include "SCppEditor.h"

#include "CppEditorHighlighting.h"
#include "ISettingsModule.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "ISettingsCategory.h"
#include "ISettingsContainer.h"
#include "ISettingsSection.h"
#include "Misc/AutomationTest.h"
#endif
#include "Framework/Commands/UIAction.h"
#include "Framework/Docking/TabManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Textures/SlateIcon.h"
#include "ToolMenus.h"
#include "Widgets/Docking/SDockTab.h"

#define LOCTEXT_NAMESPACE "CppEditorEditor"

namespace
{
	const FName CppEditorTabId(TEXT("UECppEditor"));

	void OpenCppEditorTab()
	{
		FGlobalTabmanager::Get()->TryInvokeTab(FTabId(CppEditorTabId));
	}
}

class FCppEditorEditorModule final : public IModuleInterface
{
public:
	void StartupModule() override
	{
		// Settings stores a weak widget reference, including before the first visit.
		HighlightPanel = MakeCppHighlightSettingsPanel();
		FModuleManager::LoadModuleChecked<ISettingsModule>("Settings").RegisterSettings(
			"Editor", "Plugins", "UECppEditorHighlighting",
			LOCTEXT("HighlightingTitle", "C++ Highlighting"),
			LOCTEXT("HighlightingDescription", "Configure colors and semantic highlighting in C++ Editor views."),
			HighlightPanel.ToSharedRef());

		FGlobalTabmanager::Get()->RegisterNomadTabSpawner(
			CppEditorTabId, FOnSpawnTab::CreateRaw(this, &FCppEditorEditorModule::SpawnTab))
			.SetDisplayName(LOCTEXT("TabTitle", "C++ Editor"))
			.SetMenuType(ETabSpawnerMenuType::Hidden);

		MenuCallback = UToolMenus::RegisterStartupCallback(
			FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FCppEditorEditorModule::RegisterMenus));
	}

	void ShutdownModule() override
	{
		if (ISettingsModule* Settings = FModuleManager::GetModulePtr<ISettingsModule>("Settings"))
		{
			Settings->UnregisterSettings("Editor", "Plugins", "UECppEditorHighlighting");
		}
		HighlightPanel.Reset();
		UToolMenus::UnRegisterStartupCallback(MenuCallback);
		UToolMenus::UnregisterOwner(this);
		FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(CppEditorTabId);
	}

	bool SupportsDynamicReloading() override
	{
		return false;
	}

private:
	void RegisterMenus()
	{
		FToolMenuOwnerScoped Owner(this);
		UToolMenu* Menu = UToolMenus::Get()->ExtendMenu("LevelEditor.MainMenu.Window");
		if (Menu != nullptr)
		{
			Menu->FindOrAddSection("DeveloperTools").AddMenuEntry(
				CppEditorTabId,
				LOCTEXT("MenuTitle", "C++ Editor"),
				LOCTEXT("MenuDescription", "Edit a C++ source file with clice diagnostics and completion."),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateStatic(&OpenCppEditorTab)));
		}
	}

	TSharedRef<SDockTab> SpawnTab(const FSpawnTabArgs& Args)
	{
		FString WorkspaceRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
		FString CliceExecutable;
		FString InitialFile;
		FParse::Value(FCommandLine::Get(), TEXT("Workspace="), WorkspaceRoot);
		FParse::Value(FCommandLine::Get(), TEXT("Clice="), CliceExecutable);
		FParse::Value(FCommandLine::Get(), TEXT("File="), InitialFile);

		const TSharedRef<SCppEditor> Editor = SNew(SCppEditor)
			.WorkspaceRoot(WorkspaceRoot)
			.CliceExecutable(CliceExecutable)
			.InitialFile(InitialFile);
		const TWeakPtr<SCppEditor> WeakEditor = Editor;

		return SNew(SDockTab)
			.TabRole(ETabRole::NomadTab)
			.OnCanCloseTab(SDockTab::FCanCloseTab::CreateLambda([WeakEditor]()
			{
				const TSharedPtr<SCppEditor> Pinned = WeakEditor.Pin();
				return !Pinned || Pinned->ConfirmClose();
			}))
			[
				Editor
			];
	}

	TSharedPtr<SWidget> HighlightPanel;
	FDelegateHandle MenuCallback;
};

IMPLEMENT_MODULE(FCppEditorEditorModule, CppEditorEditor)

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppHighlightSectionTest, "UECppEditor.Editor.HighlightSection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCppHighlightSectionTest::RunTest(const FString&)
{
	const auto Editor = FModuleManager::LoadModuleChecked<ISettingsModule>("Settings").GetContainer("Editor");
	const auto Plugins = Editor ? Editor->GetCategory("Plugins") : nullptr;
	const auto Section = Plugins ? Plugins->GetSection("UECppEditorHighlighting") : nullptr;
	return TestTrue(TEXT("Editor Preferences > Plugins > C++ Highlighting has a live panel"),
		Section && Section->GetCustomWidget().IsValid());
}
#endif

#undef LOCTEXT_NAMESPACE
