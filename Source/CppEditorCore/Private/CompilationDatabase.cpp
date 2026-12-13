#include "CompilationDatabase.h"

#include "Async/Async.h"
#include "Containers/StringConv.h"
#include "Dom/JsonObject.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Logging/LogMacros.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
#include "Misc/AutomationTest.h"
#endif

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogCppEditorDatabase, Log, All);

#if PLATFORM_WINDOWS
namespace
{
const TCHAR* DatabaseName = TEXT("compile_commands.json");
const TCHAR* ConfigName = TEXT(".uecppeditor.json");
const TCHAR* MarkerSuffix = TEXT(".uecppeditor");

FString FullPath(const FString& Base, const FString& Path)
{
    FString Full = FPaths::ConvertRelativePathToFull(Base, Path);
    FPaths::NormalizeFilename(Full);
    FPaths::CollapseRelativeDirectories(Full);
    return Full;
}

FString FileHash(const FString& Path)
{
    const FMD5Hash Hash = FMD5Hash::HashFile(*Path);
    return Hash.IsValid() ? LexToString(Hash) : FString();
}

FString TextHash(const FString& Text)
{
    const FTCHARToUTF8 Bytes(*Text, Text.Len());
    return FMD5::HashBytes(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length());
}

TSharedPtr<FJsonObject> ReadObject(const FString& Path)
{
    FString Text;
    TSharedPtr<FJsonObject> Object;
    if (FFileHelper::LoadFileToString(Text, *Path, FFileHelper::EHashOptions::None, FILEREAD_Silent))
    {
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Object);
    }
    return Object;
}

FString Field(const FJsonObject& Object, const TCHAR* Name, const TCHAR* Default = TEXT(""))
{
    FString Value;
    return Object.TryGetStringField(Name, Value) ? Value : FString(Default);
}

bool WriteObject(const FJsonObject& Object, const FString& File)
{
    FString Text;
    const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
        TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
    return FJsonSerializer::Serialize(MakeShared<FJsonObject>(Object), Writer)
        && FFileHelper::SaveStringToFile(Text, *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}

bool ReplaceFile(const FString& Source, const FString& Destination, bool bReplace)
{
    FString NativeSource = Source;
    FString NativeDestination = Destination;
    FPaths::MakePlatformFilename(NativeSource);
    FPaths::MakePlatformFilename(NativeDestination);
    const DWORD Flags = MOVEFILE_WRITE_THROUGH | (bReplace ? MOVEFILE_REPLACE_EXISTING : 0);
    return ::MoveFileExW(*NativeSource, *NativeDestination, Flags) != 0;
}

FString FindUbt(const FString& EngineRoot)
{
    if (EngineRoot.IsEmpty())
    {
        return {};
    }
    return EngineRoot / TEXT("Engine/Binaries/DotNET/UnrealBuildTool/UnrealBuildTool.exe");
}

FString RegisteredEngine(const FString& Association)
{
    FString Path;
    if (Association.IsEmpty())
    {
        return Path;
    }
    if (FPlatformMisc::QueryRegKey(HKEY_CURRENT_USER, TEXT("Software\\Epic Games\\Unreal Engine\\Builds"),
            *Association, Path))
    {
        return Path;
    }
    const FString Key = TEXT("SOFTWARE\\EpicGames\\Unreal Engine\\") + Association;
    if (FPlatformMisc::QueryRegKey(HKEY_LOCAL_MACHINE, *Key, TEXT("InstalledDirectory"), Path))
    {
        return Path;
    }
    const FString ProgramData = FPlatformMisc::GetEnvironmentVariable(TEXT("ProgramData"));
    const TSharedPtr<FJsonObject> Launcher =
        ReadObject(ProgramData / TEXT("Epic/UnrealEngineLauncher/LauncherInstalled.dat"));
    const TArray<TSharedPtr<FJsonValue>>* Installations = nullptr;
    if (Launcher && Launcher->TryGetArrayField(TEXT("InstallationList"), Installations))
    {
        for (const TSharedPtr<FJsonValue>& Item : *Installations)
        {
            const TSharedPtr<FJsonObject>* Entry = nullptr;
            if (Item->TryGetObject(Entry) && Field(**Entry, TEXT("AppName")) == TEXT("UE_") + Association)
            {
                return Field(**Entry, TEXT("InstallLocation"));
            }
        }
    }
    return {};
}

FString ResolveEngine(const FString& Workspace, const FString& Project, const FJsonObject& Descriptor,
    const FString& ExplicitRoot, const FString& HostProject, const FString& HostEngine)
{
    if (!ExplicitRoot.IsEmpty())
    {
        return FullPath(Workspace, ExplicitRoot);
    }
    if (!HostProject.IsEmpty() && FPaths::IsSamePath(Project, HostProject) && FPaths::FileExists(FindUbt(HostEngine)))
    {
        return HostEngine;
    }
    const FString Installed = RegisteredEngine(Field(Descriptor, TEXT("EngineAssociation")));
    if (FPaths::FileExists(FindUbt(Installed)))
    {
        return FullPath(Workspace, Installed);
    }
    for (FString Directory = FPaths::GetPath(Project); !Directory.IsEmpty();)
    {
        if (FPaths::FileExists(FindUbt(Directory)))
        {
            return Directory;
        }
        const FString Parent = FPaths::GetPath(Directory);
        if (Parent == Directory)
        {
            break;
        }
        Directory = Parent;
    }
    return {};
}

FString FindTarget(const FString& ProjectDir)
{
    TArray<FString> Files;
    IFileManager::Get().FindFilesRecursive(Files, *(ProjectDir / TEXT("Source")), TEXT("*.Target.cs"), true, false);
    TArray<FString> Editors;
    for (const FString& File : Files)
    {
        const FString Name = FPaths::GetCleanFilename(File).LeftChop(10);
        if (Name.EndsWith(TEXT("Editor")))
        {
            Editors.Add(Name);
        }
    }
    if (Editors.Num() == 1)
    {
        return Editors[0];
    }
    return Files.Num() == 1 ? FPaths::GetCleanFilename(Files[0]).LeftChop(10) : FString();
}

bool IsBuildArgument(const FString& Value)
{
    if (Value.IsEmpty())
    {
        return false;
    }
    for (TCHAR Character : Value)
    {
        if (!FChar::IsAlnum(Character) && Character != TEXT('_'))
        {
            return false;
        }
    }
    return true;
}

struct FBuildContext
{
    FString Project;
    FString Engine;
    FString Ubt;
    FString Target;
    FString Platform;
    FString Configuration;
    FString Compiler;
    TArray<FString> PluginDirs;
};

bool ReadContext(const FString& Workspace, const FJsonObject& Config, const FString& HostProject,
    const FString& HostEngine, FBuildContext& Context, FString& Error)
{
    const FString Project = Field(Config, TEXT("project"));
    if (Project.IsEmpty())
    {
        TArray<FString> Projects;
        IFileManager::Get().FindFiles(Projects, *(Workspace / TEXT("*.uproject")), true, false);
        if (Projects.IsEmpty())
        {
            return false; // A non-UE workspace can still use clice normally.
        }
        if (Projects.Num() != 1)
        {
            Error = TEXT("Several UE projects found. Set project in .uecppeditor.json.");
            return false;
        }
        Context.Project = FullPath(Workspace, Projects[0]);
    }
    else
    {
        Context.Project = FullPath(Workspace, Project);
    }
    const TSharedPtr<FJsonObject> Descriptor = ReadObject(Context.Project);
    if (!Descriptor || !FPaths::GetExtension(Context.Project).Equals(TEXT("uproject"), ESearchCase::IgnoreCase))
    {
        Error = FString::Printf(TEXT("Could not read UE project %s."), *Context.Project);
        return false;
    }

    const FString ProjectDir = FPaths::GetPath(Context.Project);
    Context.Engine = ResolveEngine(Workspace, Context.Project, *Descriptor, Field(Config, TEXT("engineRoot")),
        HostProject, HostEngine);
    Context.Ubt = FindUbt(Context.Engine);
    if (!FPaths::FileExists(Context.Ubt))
    {
        Error = TEXT("UnrealBuildTool was not found. Set engineRoot in .uecppeditor.json.");
        return false;
    }
    Context.Target = Field(Config, TEXT("target"));
    if (Context.Target.IsEmpty())
    {
        Context.Target = FindTarget(ProjectDir);
    }
    Context.Platform = Field(Config, TEXT("platform"), TEXT("Win64"));
    Context.Configuration = Field(Config, TEXT("configuration"), TEXT("Development"));
    Context.Compiler = Field(Config, TEXT("compiler"), TEXT("VisualStudio2022"));
    if (!IsBuildArgument(Context.Target) || !IsBuildArgument(Context.Platform) || !IsBuildArgument(Context.Configuration)
        || !IsBuildArgument(Context.Compiler))
    {
        Error = TEXT("Choose an unambiguous target, platform, configuration and compiler in .uecppeditor.json.");
        return false;
    }
    Context.PluginDirs.Add(ProjectDir / TEXT("Plugins"));
    const TArray<TSharedPtr<FJsonValue>>* ExtraDirs = nullptr;
    if (Descriptor->TryGetArrayField(TEXT("AdditionalPluginDirectories"), ExtraDirs))
    {
        for (const TSharedPtr<FJsonValue>& Value : *ExtraDirs)
        {
            FString Directory;
            if (Value->TryGetString(Directory) && !Directory.IsEmpty())
            {
                Context.PluginDirs.AddUnique(FullPath(ProjectDir, Directory));
            }
        }
    }
    return true;
}

void CollectInputs(const FString& Directory, TMap<FString, bool>& Files, const TAtomic<bool>& Cancelled)
{
    IFileManager::Get().IterateDirectory(*Directory, [&Files, &Cancelled](const TCHAR* File, bool bDirectory)
    {
        if (Cancelled.Load())
        {
            return false;
        }
        const FString Path(File);
        const FString Name = FPaths::GetCleanFilename(Path);
        if (bDirectory)
        {
            const DWORD Attributes = ::GetFileAttributesW(File);
            if (Attributes != INVALID_FILE_ATTRIBUTES && !(Attributes & FILE_ATTRIBUTE_REPARSE_POINT)
                && !Name.StartsWith(TEXT(".")) && Name != TEXT("Intermediate") && Name != TEXT("Binaries")
                && Name != TEXT("Saved") && Name != TEXT("Content") && Name != TEXT("Resources"))
            {
                CollectInputs(Path, Files, Cancelled);
            }
        }
        else if (Name.EndsWith(TEXT(".Build.cs")) || Name.EndsWith(TEXT(".Target.cs"))
            || Name.EndsWith(TEXT(".uplugin")) || Name.EndsWith(TEXT(".ini")) || Name == TEXT("BuildConfiguration.xml"))
        {
            Files.Add(Path, true);
        }
        else
        {
            const FString Extension = FPaths::GetExtension(Name).ToLower();
            if (Extension == TEXT("cpp") || Extension == TEXT("c") || Extension == TEXT("h")
                || Extension == TEXT("hpp") || Extension == TEXT("cc") || Extension == TEXT("cxx")
                || Extension == TEXT("ixx") || Extension == TEXT("cppm") || Extension == TEXT("inl"))
            {
                Files.Add(Path, false);
            }
        }
        return true;
    });
}

FString BuildFingerprint(const FString& Workspace, const FBuildContext& Context, const TAtomic<bool>& Cancelled)
{
    const FString ProjectDir = FPaths::GetPath(Context.Project);
    TMap<FString, bool> Files;
    for (const FString& Directory : {ProjectDir / TEXT("Source"), ProjectDir / TEXT("Config"), ProjectDir / TEXT("Build")})
    {
        CollectInputs(Directory, Files, Cancelled);
    }
    for (const FString& Directory : Context.PluginDirs)
    {
        CollectInputs(Directory, Files, Cancelled);
    }
    Files.Add(Context.Project, true);
    Files.Add(Workspace / ConfigName, true);
    Files.Add(Context.Engine / TEXT("Engine/Build/Build.version"), true);
    Files.Add(Context.Ubt, true);
    Files.Add(FPaths::ChangeExtension(Context.Ubt, TEXT("dll")), true);
    Files.Add(FPaths::GetPath(Context.Ubt) / TEXT("UnrealBuildTool.runtimeconfig.json"), true);
    Files.Add(Context.Engine / TEXT("Engine/Saved/UnrealBuildTool/BuildConfiguration.xml"), true);
    Files.Add(ProjectDir / TEXT("Saved/UnrealBuildTool/BuildConfiguration.xml"), true);
    Files.Add(FPlatformMisc::GetEnvironmentVariable(TEXT("APPDATA"))
        / TEXT("Unreal Engine/UnrealBuildTool/BuildConfiguration.xml"), true);

    TArray<FString> Paths;
    Files.GetKeys(Paths);
    Paths.Sort();
    const TArray<FString> ContextFields = {Context.Engine, Context.Target, Context.Platform, Context.Configuration,
        Context.Compiler};
    FString Input = FString::Join(ContextFields, TEXT("\n"));
    for (const FString& Path : Paths)
    {
        if (Cancelled.Load())
        {
            return {};
        }
        Input += TEXT("\n") + Path;
        if (Files.FindChecked(Path))
        {
            Input += TEXT("\n") + FileHash(Path);
        }
    }
    return TextHash(Input);
}

// UBT emits Windows command lines for cl.exe and clang-cl. The same rules apply to their response files.
bool SplitArguments(const FString& Command, TArray<FString>& Arguments)
{
    const TCHAR* Cursor = *Command;
    while (*Cursor)
    {
        if (FChar::IsWhitespace(*Cursor))
        {
            ++Cursor;
            continue;
        }
        FString& Argument = Arguments.AddDefaulted_GetRef();
        bool bQuoted = false;
        while (*Cursor && (bQuoted || !FChar::IsWhitespace(*Cursor)))
        {
            const TCHAR* Slashes = Cursor;
            while (*Cursor == TEXT('\\'))
            {
                ++Cursor;
            }
            const int32 Count = static_cast<int32>(Cursor - Slashes);
            if (*Cursor == TEXT('"'))
            {
                Argument.AppendChars(Slashes, Count / 2);
                ++Cursor;
                if (Count % 2 != 0 || (bQuoted && *Cursor == TEXT('"')))
                {
                    Argument.AppendChar(TEXT('"'));
                    if (Count % 2 == 0)
                    {
                        ++Cursor;
                    }
                }
                else
                {
                    bQuoted = !bQuoted;
                }
                continue;
            }
            Argument.AppendChars(Slashes, Count);
            if (*Cursor && (bQuoted || !FChar::IsWhitespace(*Cursor)))
            {
                Argument.AppendChar(*Cursor++);
            }
        }
        if (bQuoted)
        {
            return false;
        }
    }
    return true;
}

FString QuoteArgument(const FString& Argument)
{
    FString Quoted(TEXT("\""));
    int32 Slashes = 0;
    for (TCHAR Character : Argument)
    {
        if (Character == TEXT('\\'))
        {
            ++Slashes;
            continue;
        }
        const int32 Count = Character == TEXT('"') ? Slashes * 2 + 1 : Slashes;
        Quoted += FString::ChrN(Count, TEXT('\\'));
        Quoted.AppendChar(Character);
        Slashes = 0;
    }
    Quoted += FString::ChrN(Slashes * 2, TEXT('\\'));
    Quoted.AppendChar(TEXT('"'));
    return Quoted;
}

class FResponseFiles
{
public:
    explicit FResponseFiles(FString InDirectory) : Directory(MoveTemp(InDirectory)) {}

    bool Capture(FString& Argument, const FString& WorkingDirectory, int32 Depth = 0)
    {
        if (!Argument.StartsWith(TEXT("@")))
        {
            return true;
        }
        const FString Path = FullPath(WorkingDirectory, Argument.Mid(1));
        if (const FString* FrozenPath = Captured.Find(Path))
        {
            Argument = TEXT("@") + *FrozenPath;
            return true;
        }
        if (Argument.Len() == 1 || Expanding.Contains(Path) || Depth >= 32)
        {
            Error = FString::Printf(TEXT("Invalid or cyclic response file reference: %s."), *Argument);
            return false;
        }
        Expanding.Add(Path);
        ON_SCOPE_EXIT { Expanding.Remove(Path); };

        TArray<uint8> Bytes;
        if (!FFileHelper::LoadFileToArray(Bytes, *Path, FILEREAD_Silent))
        {
            Error = FString::Printf(TEXT("Could not read response file %s."), *Path);
            return false;
        }
        const FString OriginalHash = FMD5::HashBytes(Bytes.GetData(), Bytes.Num());
        FString Text;
        if (!Bytes.IsEmpty())
        {
            FFileHelper::BufferToString(Text, Bytes.GetData(), Bytes.Num());
        }
        TArray<FString> Arguments;
        if (!SplitArguments(Text, Arguments))
        {
            Error = FString::Printf(TEXT("Could not parse response file %s."), *Path);
            return false;
        }
        const bool bNested = Arguments.ContainsByPredicate([](const FString& Value)
        {
            return Value.StartsWith(TEXT("@"));
        });
        if (bNested)
        {
            FString Rewritten;
            for (FString& Value : Arguments)
            {
                if (!Capture(Value, WorkingDirectory, Depth + 1))
                {
                    return false;
                }
                Rewritten += QuoteArgument(Value) + TEXT("\n");
            }
            const FTCHARToUTF8 Utf8(*Rewritten, Rewritten.Len());
            Bytes.Reset();
            Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
        }

        const FString Hash = bNested ? FMD5::HashBytes(Bytes.GetData(), Bytes.Num()) : OriginalHash;
        const FString FrozenPath = Directory / (Hash + TEXT(".rsp"));
        if (!Frozen->HasField(FrozenPath) && FileHash(FrozenPath) != Hash)
        {
            IFileManager::Get().MakeDirectory(*Directory, true);
            const FString Temporary = FrozenPath + TEXT(".tmp");
            ON_SCOPE_EXIT { IFileManager::Get().Delete(*Temporary, false, false, true); };
            if (!FFileHelper::SaveArrayToFile(Bytes, *Temporary) || !ReplaceFile(Temporary, FrozenPath, true))
            {
                Error = FString::Printf(TEXT("Could not snapshot response file %s."), *Path);
                return false;
            }
        }
        Original->SetStringField(Path, OriginalHash);
        Frozen->SetStringField(FrozenPath, Hash);
        Captured.Add(Path, FrozenPath);
        Argument = TEXT("@") + FrozenPath;
        return true;
    }

    TSharedRef<FJsonObject> Original = MakeShared<FJsonObject>();
    TSharedRef<FJsonObject> Frozen = MakeShared<FJsonObject>();
    FString Error;

private:
    FString Directory;
    TMap<FString, FString> Captured;
    TSet<FString> Expanding;
};

bool PrepareDatabase(const FString& Export, const FString& Output, FResponseFiles& Responses,
    const TAtomic<bool>& Cancelled, FString& Error)
{
    FString Text;
    TArray<TSharedPtr<FJsonValue>> Entries;
    if (!FFileHelper::LoadFileToString(Text, *Export)
        || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Entries) || Entries.IsEmpty())
    {
        Error = TEXT("UBT did not produce a valid, non-empty compilation database.");
        return false;
    }
    for (const TSharedPtr<FJsonValue>& Value : Entries)
    {
        if (Cancelled.Load())
        {
            return false;
        }
        const TSharedPtr<FJsonObject>* Entry = nullptr;
        TArray<FString> Arguments;
        if (!Value->TryGetObject(Entry) || Field(**Entry, TEXT("file")).IsEmpty()
            || Field(**Entry, TEXT("directory")).IsEmpty()
            || !SplitArguments(Field(**Entry, TEXT("command")), Arguments) || Arguments.IsEmpty())
        {
            Error = TEXT("UBT exported an invalid compilation command.");
            return false;
        }
        const FString Directory = FullPath(FPaths::GetPath(Export), Field(**Entry, TEXT("directory")));
        TArray<TSharedPtr<FJsonValue>> JsonArguments;
        for (int32 Index = 0; Index < Arguments.Num(); ++Index)
        {
            if (Index > 0 && !Responses.Capture(Arguments[Index], Directory))
            {
                Error = Responses.Error;
                return false;
            }
            JsonArguments.Add(MakeShared<FJsonValueString>(MoveTemp(Arguments[Index])));
        }
        (*Entry)->SetStringField(TEXT("directory"), Directory);
        (*Entry)->RemoveField(TEXT("command"));
        (*Entry)->SetArrayField(TEXT("arguments"), MoveTemp(JsonArguments));
    }

    Text.Reset();
    const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
        TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
    if (!FJsonSerializer::Serialize(Entries, Writer)
        || !FFileHelper::SaveStringToFile(Text, *Output, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    {
        Error = TEXT("Could not stage the compilation database for publication.");
        return false;
    }
    return true;
}

bool FilesMatch(const FJsonObject& Record, const TCHAR* Key, const TAtomic<bool>& Cancelled)
{
    const TSharedPtr<FJsonObject>* Files = nullptr;
    if (!Record.TryGetObjectField(Key, Files))
    {
        return false;
    }
    for (const auto& Pair : (*Files)->Values)
    {
        FString Hash;
        if (Cancelled.Load() || !Pair.Value->TryGetString(Hash) || Hash.IsEmpty() || FileHash(FString(*Pair.Key)) != Hash)
        {
            return false;
        }
    }
    return true;
}

TSharedPtr<FJsonObject> OwnedRecord(const FString& MarkerFile, const FString& DatabaseHash)
{
    const TSharedPtr<FJsonObject> Marker = DatabaseHash.IsEmpty() ? nullptr : ReadObject(MarkerFile);
    if (!Marker || Field(*Marker, TEXT("version")) != TEXT("1"))
    {
        return {};
    }
    for (const TCHAR* Key : {TEXT("current"), TEXT("previous")})
    {
        const TSharedPtr<FJsonObject>* Record = nullptr;
        if (Marker->TryGetObjectField(Key, Record) && Field(**Record, TEXT("database")) == DatabaseHash
            && !Field(**Record, TEXT("generation")).IsEmpty())
        {
            return *Record;
        }
    }
    return {};
}

FString BundledDotNet(const FBuildContext& Context)
{
    const TSharedPtr<FJsonObject> Config = ReadObject(FPaths::GetPath(Context.Ubt) / TEXT("UnrealBuildTool.runtimeconfig.json"));
    const TSharedPtr<FJsonObject>* Options = nullptr;
    if (!Config || !Config->TryGetObjectField(TEXT("runtimeOptions"), Options))
    {
        return {};
    }
    const FString Tfm = Field(**Options, TEXT("tfm"));
    if (!Tfm.StartsWith(TEXT("net")))
    {
        return {};
    }
    const FString DotNet = Context.Engine / TEXT("Engine/Binaries/ThirdParty/DotNet") / Tfm.Mid(3)
        / TEXT("win-x64/dotnet.exe");
    return FPaths::FileExists(DotNet) ? DotNet : FString();
}

bool RunUbt(const FBuildContext& Context, const FString& Export, const FString& Log, const TAtomic<bool>& Cancelled)
{
    const FString DotNet = BundledDotNet(Context);
    const FString Exe = DotNet.IsEmpty() ? Context.Ubt : DotNet;
    const FString Prefix = DotNet.IsEmpty() ? FString() : QuoteArgument(FPaths::ChangeExtension(Context.Ubt, TEXT("dll"))) + TEXT(" ");
    const FString Arguments = Prefix + FString::Printf(
        TEXT("-Mode=GenerateClangDatabase %s %s %s -Project=%s -Compiler=%s -MaxParallelActions=4 -WaitMutex")
        TEXT(" -OutputDir=%s -OutputFilename=%s -Log=%s"),
        *Context.Target, *Context.Platform, *Context.Configuration, *QuoteArgument(Context.Project), *Context.Compiler,
        *QuoteArgument(FPaths::GetPath(Export)), *QuoteArgument(FPaths::GetCleanFilename(Export)), *QuoteArgument(Log));
    const FString EngineSource = Context.Engine / TEXT("Engine/Source");
    FProcHandle Process = FPlatformProcess::CreateProc(*Exe, *Arguments, false, true, true, nullptr, 0, *EngineSource,
        nullptr);
    if (!Process.IsValid())
    {
        return false;
    }
    ON_SCOPE_EXIT { FPlatformProcess::CloseProc(Process); };

    const double Deadline = FPlatformTime::Seconds() + 600.0;
    int32 Code = 0;
    while (!FPlatformProcess::GetProcReturnCode(Process, &Code))
    {
        if (Cancelled.Load() || FPlatformTime::Seconds() >= Deadline)
        {
            FPlatformProcess::TerminateProc(Process, false);
            return false;
        }
        FPlatformProcess::SleepNoStats(0.05f);
    }
    return Code == 0;
}

FCompilationDatabase::FResult Refresh(const FString& Workspace, const FString& HostProject,
    const FString& HostEngine, const TAtomic<bool>& Cancelled)
{
    const FString ConfigPath = Workspace / ConfigName;
    TSharedPtr<FJsonObject> Config = ReadObject(ConfigPath);
    if (!Config && FPaths::FileExists(ConfigPath))
    {
        return {{}, TEXT("Could not read .uecppeditor.json. Existing compilation database kept.")};
    }
    if (!Config)
    {
        Config = MakeShared<FJsonObject>();
    }
    const FString Mode = Field(*Config, TEXT("mode"), TEXT("auto"));
    if (Mode == TEXT("manual") || Cancelled.Load())
    {
        return {};
    }
    if (Mode != TEXT("auto"))
    {
        return {{}, TEXT("Set mode to auto or manual in .uecppeditor.json.")};
    }

    const FString Database = Workspace / DatabaseName;
    const FString Marker = Database + MarkerSuffix;
    FSystemWideCriticalSection Lock(TEXT("UECppEditorDatabase-") + TextHash(Workspace.ToLower()));
    if (!Lock.IsValid())
    {
        return {{}, {}, true}; // Another host is refreshing this workspace.
    }
    const bool bDatabaseExists = FPaths::FileExists(Database);
    const FString ExistingHash = bDatabaseExists ? FileHash(Database) : FString();
    const TSharedPtr<FJsonObject> Existing = OwnedRecord(Marker, ExistingHash);
    if (bDatabaseExists && !Existing)
    {
        return {}; // Only replace a database previously published by this manager.
    }
    const FString PreviousGeneration = Existing ? Field(*Existing, TEXT("generation")) : FString();
    FBuildContext Context;
    FString Error;
    if (!ReadContext(Workspace, *Config, HostProject, HostEngine, Context, Error))
    {
        return {PreviousGeneration, MoveTemp(Error)};
    }
    const FString InputHash = BuildFingerprint(Workspace, Context, Cancelled);
    if (Cancelled.Load() || (Existing && Field(*Existing, TEXT("inputs")) == InputHash
        && FilesMatch(*Existing, TEXT("responses"), Cancelled)
        && FilesMatch(*Existing, TEXT("snapshots"), Cancelled)))
    {
        return {PreviousGeneration, {}};
    }

    const FString Generation = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    const FString WorkDir = Workspace / TEXT("Intermediate/UECppEditor");
    const FString Export = WorkDir / (Generation + TEXT(".json"));
    const FString Stage = WorkDir / (Generation + TEXT(".database.tmp"));
    const FString NewMarker = WorkDir / (Generation + TEXT(".marker.tmp"));
    const FString Log = Workspace / TEXT("Saved/Logs/UECppEditorDatabase.log");
    IFileManager::Get().MakeDirectory(*WorkDir, true);
    IFileManager::Get().MakeDirectory(*FPaths::GetPath(Log), true);
    ON_SCOPE_EXIT
    {
        IFileManager::Get().Delete(*Export, false, false, true);
        IFileManager::Get().Delete(*Stage, false, false, true);
        IFileManager::Get().Delete(*NewMarker, false, false, true);
    };
    if (Cancelled.Load() || !RunUbt(Context, Export, Log, Cancelled))
    {
        return {PreviousGeneration, Cancelled.Load() ? FString()
            : FString::Printf(TEXT("Compilation database export failed. See %s"), *Log)};
    }
    FResponseFiles Responses(WorkDir / TEXT("Responses"));
    if (!PrepareDatabase(Export, Stage, Responses, Cancelled, Error))
    {
        return {PreviousGeneration, MoveTemp(Error)};
    }
    if (Cancelled.Load())
    {
        return {};
    }
    if (BuildFingerprint(Workspace, Context, Cancelled) != InputHash
        || FPaths::FileExists(Database) != bDatabaseExists || FileHash(Database) != ExistingHash)
    {
        return {{}, TEXT("Build inputs or compilation database changed during export. Will recheck."), true};
    }

    const TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
    Record->SetStringField(TEXT("generation"), Generation);
    Record->SetStringField(TEXT("database"), FileHash(Stage));
    Record->SetStringField(TEXT("inputs"), InputHash);
    Record->SetObjectField(TEXT("responses"), Responses.Original);
    Record->SetObjectField(TEXT("snapshots"), Responses.Frozen);
    const TSharedRef<FJsonObject> Journal = MakeShared<FJsonObject>();
    Journal->SetStringField(TEXT("version"), TEXT("1"));
    Journal->SetObjectField(TEXT("current"), Record);
    if (Existing)
    {
        Journal->SetObjectField(TEXT("previous"), Existing);
    }
    // The previous record still matches the live database if replacing it fails or the host exits here.
    if (Field(*Record, TEXT("database")).IsEmpty() || !WriteObject(*Journal, NewMarker)
        || !ReplaceFile(NewMarker, Marker, true) || !ReplaceFile(Stage, Database, bDatabaseExists))
    {
        return {PreviousGeneration, TEXT("Could not publish the new compilation database.")};
    }
    UE_LOG(LogCppEditorDatabase, Display, TEXT("Published compilation database %s for %s (%s %s)"),
        *Generation, *Context.Target, *Context.Platform, *Context.Configuration);
    return {Generation, {}};
}
}
#endif

FCompilationDatabase::FCompilationDatabase(const FString& InWorkspace)
    : Workspace(InWorkspace)
    , Cancelled(MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false))
{
    if (FPaths::IsProjectFilePathSet())
    {
        HostProject = FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
    }
    FString EngineDirectory = FPaths::ConvertRelativePathToFull(FPaths::EngineDir());
    FPaths::NormalizeDirectoryName(EngineDirectory);
    HostEngine = FPaths::GetPath(EngineDirectory);
    FParse::Value(FCommandLine::Get(), TEXT("-CppEditorDatabasePollSeconds="), PollInterval);
    PollInterval = FMath::Clamp(PollInterval, 1.0, 3600.0);
}

FCompilationDatabase::~FCompilationDatabase()
{
    Cancelled->Store(true);
    if (Pending.IsValid())
    {
        Pending.Wait();
    }
}

TOptional<FCompilationDatabase::FResult> FCompilationDatabase::Tick()
{
#if PLATFORM_WINDOWS
    if (Pending.IsValid())
    {
        if (!Pending.IsReady())
        {
            return {};
        }
        FResult Result = Pending.Get();
        Pending = {};
        CheckAt = FPlatformTime::Seconds() + (Result.bRetry ? 1.0 : PollInterval);
        if (Result.bRetry)
        {
            UE_CLOG(!Result.Message.IsEmpty(), LogCppEditorDatabase, Display, TEXT("%s"), *Result.Message);
            return {};
        }
        if (!Result.Message.IsEmpty())
        {
            UE_LOG(LogCppEditorDatabase, Warning, TEXT("%s"), *Result.Message);
        }
        return Result;
    }
    if (FPlatformTime::Seconds() >= CheckAt)
    {
        Pending = Async(EAsyncExecution::Thread,
            [Root = Workspace, Project = HostProject, Engine = HostEngine, Cancel = Cancelled]()
            {
                return Refresh(Root, Project, Engine, *Cancel);
            });
    }
    return {};
#else
    return FResult{};
#endif
}

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCppEditorCompilationDatabaseTest, "UECppEditor.Core.CompilationDatabase",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCppEditorCompilationDatabaseTest::RunTest(const FString& Parameters)
{
    const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UECppEditorAutomation")
        / FGuid::NewGuid().ToString(EGuidFormats::Digits));
    const FString SourceDir = Root / TEXT("Source");
    const FString Config = Root / ConfigName;
    const FString Database = Root / DatabaseName;
    const FString Export = Root / TEXT("export.json");
    const FString Published = Root / TEXT("published.json");
    const FString Outer = Root / TEXT("outer.rsp");
    const FString Nested = Root / TEXT("with space.rsp");
    const FString Rule = SourceDir / TEXT("Test.Build.cs");
    const FString Source = SourceDir / TEXT("Test.cpp");
    IFileManager::Get().MakeDirectory(*SourceDir, true);
    auto Save = [](const FString& Path, const FString& Text)
    {
        return FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
    };
    TAtomic<bool> Cancelled(false);
    if (!TestTrue(TEXT("Manual mode and response files can be set up"),
        Save(Config, TEXT("{\"mode\":\"manual\",\"project\":\"missing.uproject\"}"))
        && Save(Outer, TEXT("@\"with space.rsp\"\n/c\n")) && Save(Nested, TEXT("/DORIGINAL=1\n"))
        && Save(Rule, TEXT("// build rule\n")) && Save(Source, TEXT("int value;\n"))))
    {
        return false;
    }
    const auto Manual = Refresh(Root, {}, {}, Cancelled);
    TestTrue(TEXT("Manual mode skips project discovery and generation"),
        Manual.Generation.IsEmpty() && Manual.Message.IsEmpty() && !FPaths::FileExists(Database));
    if (!TestTrue(TEXT("A manually maintained database and auto settings were written"),
        Save(Config, TEXT("{\"project\":\"missing.uproject\"}"))
        && Save(Database, TEXT("[{\"file\":\"my-file.cpp\",\"directory\":\"D:/\",\"arguments\":[\"clang-cl\",\"/c\",\"my-file.cpp\"]}]"))))
    {
        return false;
    }
    const FString ManualHash = FileHash(Database);
    const auto Unowned = Refresh(Root, {}, {}, Cancelled);
    TestTrue(TEXT("Auto mode preserves a database with no ownership record"),
        Unowned.Generation.IsEmpty() && Unowned.Message.IsEmpty() && FileHash(Database) == ManualHash
        && !FPaths::FileExists(Database + MarkerSuffix));

    FBuildContext Context;
    Context.Project = Root / TEXT("Test.uproject");
    const FString OriginalInputs = BuildFingerprint(Root, Context, Cancelled);
    TestTrue(TEXT("Changing ordinary source contents keeps the build fingerprint"),
        Save(Source, TEXT("int changed;\n")) && BuildFingerprint(Root, Context, Cancelled) == OriginalInputs);
    TestTrue(TEXT("Adding a translation unit changes the build fingerprint"),
        Save(SourceDir / TEXT("Added.cpp"), TEXT("int added;\n"))
        && BuildFingerprint(Root, Context, Cancelled) != OriginalInputs);
    const FString BeforeRule = BuildFingerprint(Root, Context, Cancelled);
    TestTrue(TEXT("Changing Build.cs contents changes the build fingerprint"),
        Save(Rule, TEXT("// changed rule\n")) && BuildFingerprint(Root, Context, Cancelled) != BeforeRule);

    const TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
    Entry->SetStringField(TEXT("file"), Source);
    Entry->SetStringField(TEXT("directory"), Root);
    Entry->SetStringField(TEXT("command"), TEXT("\"C:/Program Files/MSVC/cl.exe\" @outer.rsp Test.cpp"));
    FString Json;
    const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
    const TArray<TSharedPtr<FJsonValue>> Entries = {MakeShared<FJsonValueObject>(Entry)};
    FResponseFiles Responses(Root / TEXT("snapshots"));
    FString Error;
    if (!TestTrue(TEXT("A UBT command with quoted compiler and nested response file was snapshotted"),
        FJsonSerializer::Serialize(Entries, Writer) && Save(Export, Json)
        && PrepareDatabase(Export, Published, Responses, Cancelled, Error)))
    {
        AddInfo(Error);
        return false;
    }
    const FString PublishedHash = FileHash(Published);
    FJsonObject Record;
    Record.SetObjectField(TEXT("original"), Responses.Original);
    Record.SetObjectField(TEXT("frozen"), Responses.Frozen);
    TestTrue(TEXT("Both levels of the response graph were captured"),
        Responses.Original->Values.Num() == 2 && FilesMatch(Record, TEXT("original"), Cancelled));
    TestTrue(TEXT("Changing a nested response makes the input stale and leaves its snapshot intact"),
        Save(Nested, TEXT("@outer.rsp\n")) && !FilesMatch(Record, TEXT("original"), Cancelled)
        && FilesMatch(Record, TEXT("frozen"), Cancelled));
    FResponseFiles Invalid(Root / TEXT("snapshots"));
    TestTrue(TEXT("A cyclic response is rejected without changing the prepared database"),
        !PrepareDatabase(Export, Published, Invalid, Cancelled, Error) && Error.Contains(TEXT("cyclic"))
        && FileHash(Published) == PublishedHash);
    return true;
}
#endif
