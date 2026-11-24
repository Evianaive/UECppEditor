#include "SCppEditor.h"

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
		FGlobalTabmanager::Get()->RegisterNomadTabSpawner(
			CppEditorTabId, FOnSpawnTab::CreateRaw(this, &FCppEditorEditorModule::SpawnTab))
			.SetDisplayName(LOCTEXT("TabTitle", "C++ Editor"))
			.SetMenuType(ETabSpawnerMenuType::Hidden);

		MenuCallback = UToolMenus::RegisterStartupCallback(
			FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FCppEditorEditorModule::RegisterMenus));
	}

	void ShutdownModule() override
	{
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

	FDelegateHandle MenuCallback;
};

IMPLEMENT_MODULE(FCppEditorEditorModule, CppEditorEditor)

#undef LOCTEXT_NAMESPACE
