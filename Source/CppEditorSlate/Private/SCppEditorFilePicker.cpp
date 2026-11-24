#include "SCppEditorFilePicker.h"

#include "Algo/Sort.h"
#include "Containers/Set.h"
#include "CoreMinimal.h"
#include "Framework/Application/IMenu.h"
#include "Framework/Application/MenuStack.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "InputCoreTypes.h"
#include "Layout/WidgetPath.h"
#include "Misc/Paths.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "CppEditorFilePicker"

namespace
{
constexpr float PickerWidth = 580.f;
constexpr int32 MaxDirectories = 4000;
constexpr int32 MaxDirectoryDepth = 24;
constexpr int32 MaxEntries = 150000;
constexpr int32 MaxFiles = 25000;
constexpr int32 MaxShownResults = 120;
constexpr double ScanSliceSeconds = 0.003;
constexpr double QueryDebounceSeconds = 0.075;

const TCHAR* const CodeDirectories[] = { TEXT("Source"), TEXT("Plugins"), TEXT("Scripts"), TEXT("Tests"), TEXT("Programs") };

bool IsCodeDirectory(const FString& Name)
{
    for (const TCHAR* CodeDirectory : CodeDirectories)
    {
        if (Name.Equals(CodeDirectory, ESearchCase::IgnoreCase))
        {
            return true;
        }
    }
    return false;
}

bool ShouldDescendInto(const FString& Name)
{
    return !Name.StartsWith(TEXT(".")) && !Name.Equals(TEXT("Binaries"), ESearchCase::IgnoreCase) &&
        !Name.Equals(TEXT("Build"), ESearchCase::IgnoreCase) && !Name.Equals(TEXT("Content"), ESearchCase::IgnoreCase) &&
        !Name.Equals(TEXT("DerivedDataCache"), ESearchCase::IgnoreCase) && !Name.Equals(TEXT("Intermediate"), ESearchCase::IgnoreCase) &&
        !Name.Equals(TEXT("Saved"), ESearchCase::IgnoreCase) && !Name.Equals(TEXT("node_modules"), ESearchCase::IgnoreCase);
}

bool IsSourceFile(const FString& Filename)
{
    if (Filename.EndsWith(TEXT(".generated.h"), ESearchCase::IgnoreCase) || Filename.EndsWith(TEXT(".gen.cpp"), ESearchCase::IgnoreCase))
    {
        return false;
    }

    static const TSet<FString> SourceExtensions = {
        TEXT("c"), TEXT("cc"), TEXT("cpp"), TEXT("cxx"), TEXT("h"), TEXT("hh"), TEXT("hpp"), TEXT("hxx"),
        TEXT("inl"), TEXT("ipp"), TEXT("tpp"), TEXT("ixx"), TEXT("cppm"), TEXT("m"), TEXT("mm")
    };
    return SourceExtensions.Contains(FPaths::GetExtension(Filename).ToLower());
}

int32 MatchScore(const FString& Needle, const FString& Candidate)
{
    const int32 SubstringIndex = Candidate.Find(Needle, ESearchCase::CaseSensitive);
    if (SubstringIndex == 0)
    {
        return Candidate.Len() == Needle.Len() ? 700 : 500;
    }
    if (SubstringIndex != INDEX_NONE)
    {
        return 400 - FMath::Min(SubstringIndex, 100);
    }

    int32 Matched = 0;
    int32 FirstMatch = INDEX_NONE;
    for (int32 Index = 0; Index < Candidate.Len(); ++Index)
    {
        if (Candidate[Index] == Needle[Matched])
        {
            if (FirstMatch == INDEX_NONE)
            {
                FirstMatch = Index;
            }
            if (++Matched == Needle.Len())
            {
                const int32 Gaps = Index - FirstMatch + 1 - Matched;
                return 200 - FMath::Min(FirstMatch, 60) - FMath::Min(Gaps, 100);
            }
        }
    }
    return INDEX_NONE;
}

struct FIndexedFile
{
    FString AbsolutePath;
    FString RelativePath;
    FString Name;
    FString SearchPath;
    FString SearchName;
};

using FFileItem = TSharedPtr<FIndexedFile>;

struct FPendingDirectory
{
    FString Path;
    int32 Depth;
};

class SCppEditorFilePicker : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SCppEditorFilePicker) {}
        SLATE_ARGUMENT(FString, WorkspaceRoot)
        SLATE_ARGUMENT(TFunction<void(const FString&)>, OnFileChosen)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs)
    {
        Root = FPaths::ConvertRelativePathToFull(InArgs._WorkspaceRoot);
        FPaths::NormalizeDirectoryName(Root);
        if (!Root.EndsWith(TEXT("/")))
        {
            Root += TEXT('/');
        }
        ChooseFile = InArgs._OnFileChosen;
        Status = LOCTEXT("Indexing", "Indexing C++ files…");

        ChildSlot
        [
            SNew(SBorder).Padding(8.f)
            [
                SNew(SBox).WidthOverride(PickerWidth).HeightOverride(390.f)
                [
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight()
                    [
                        SAssignNew(SearchBox, SEditableTextBox)
                        .HintText(LOCTEXT("SearchFiles", "Find a C++ file"))
                        .OnTextChanged(this, &SCppEditorFilePicker::OnQueryChanged)
                    ]
                    + SVerticalBox::Slot().FillHeight(1.f).Padding(0.f, 5.f)
                    [
                        SAssignNew(ResultList, SListView<FFileItem>)
                        .ListItemsSource(&Results)
                        .SelectionMode(ESelectionMode::Single)
                        .OnGenerateRow(this, &SCppEditorFilePicker::GenerateRow)
                        .OnMouseButtonDoubleClick(this, &SCppEditorFilePicker::ActivateFile)
                    ]
                    + SVerticalBox::Slot().AutoHeight()
                    [
                        SNew(STextBlock).Text(this, &SCppEditorFilePicker::GetStatus)
                    ]
                ]
            ]
        ];

        IFileManager& Files = IFileManager::Get();
        if (Files.DirectoryExists(*Root))
        {
            for (const TCHAR* CodeDirectory : CodeDirectories)
            {
                const FString Directory = Root / CodeDirectory;
                bFilterRootDirectories |= Files.DirectoryExists(*Directory);
            }
            PendingDirectories.Add({Root, 0});
            EnsureTimer();
        }
        else
        {
            Status = LOCTEXT("WorkspaceMissing", "Workspace folder was not found");
            SearchBox->SetEnabled(false);
        }
    }

    void AttachMenu(const TSharedPtr<IMenu>& InMenu)
    {
        Menu = InMenu;
        if (SearchBox->IsEnabled())
        {
            FSlateApplication::Get().SetKeyboardFocus(SearchBox);
        }
    }

    FReply OnPreviewKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override
    {
        const FKey Key = Event.GetKey();
        if (Key == EKeys::Escape)
        {
            Dismiss();
            return FReply::Handled();
        }
        if (Key != EKeys::Up && Key != EKeys::Down && Key != EKeys::Enter)
        {
            return SCompoundWidget::OnPreviewKeyDown(Geometry, Event);
        }

        // A fast Enter or arrow key acts on the current query even during the debounce period.
        if (bNeedsRefresh)
        {
            RefreshResults();
        }
        if (!Results.IsEmpty())
        {
            const TArray<FFileItem> Selection = ResultList->GetSelectedItems();
            const int32 CurrentIndex = Selection.IsEmpty() ? INDEX_NONE : Results.IndexOfByKey(Selection[0]);
            if (Key == EKeys::Enter)
            {
                ActivateFile(Results[CurrentIndex == INDEX_NONE ? 0 : CurrentIndex]);
            }
            else
            {
                const int32 Delta = Key == EKeys::Up ? -1 : 1;
                const int32 NewIndex = CurrentIndex == INDEX_NONE ? 0 : FMath::Clamp(CurrentIndex + Delta, 0, Results.Num() - 1);
                ResultList->SetSelection(Results[NewIndex], ESelectInfo::OnNavigation);
                ResultList->RequestScrollIntoView(Results[NewIndex], Event.GetUserIndex());
            }
        }
        return FReply::Handled();
    }

private:
    FString Root;
    TFunction<void(const FString&)> ChooseFile;
    TWeakPtr<IMenu> Menu;
    TWeakPtr<FActiveTimerHandle> Timer;
    TSharedPtr<SEditableTextBox> SearchBox;
    TSharedPtr<SListView<FFileItem>> ResultList;
    TArray<FPendingDirectory> PendingDirectories;
    TArray<FFileItem> Index;
    TArray<FFileItem> Results;
    TArray<FString> SearchTerms;
    FText Status;
    int32 NextDirectory = 0;
    int32 EntriesVisited = 0;
    double RefreshAfter = 0.0;
    bool bFilterRootDirectories = false;
    bool bIndexTruncated = false;
    bool bIndexAborted = false;
    bool bNeedsRefresh = false;
    bool bQueryChanged = false;

    bool IsIndexing() const { return !bIndexAborted && NextDirectory < PendingDirectories.Num(); }
    FText GetStatus() const { return Status; }

    void EnsureTimer()
    {
        if (!Timer.IsValid())
        {
            Timer = RegisterActiveTimer(0.025f, FWidgetActiveTimerDelegate::CreateSP(this, &SCppEditorFilePicker::TickPicker));
        }
    }

    void OnQueryChanged(const FText& NewText)
    {
        FString Query = NewText.ToString().ToLower();
        Query.ReplaceInline(TEXT("\\"), TEXT("/"), ESearchCase::CaseSensitive);
        Query.ParseIntoArrayWS(SearchTerms);
        bQueryChanged = true;
        bNeedsRefresh = true;
        RefreshAfter = FPlatformTime::Seconds() + QueryDebounceSeconds;
        EnsureTimer();
    }

    EActiveTimerReturnType TickPicker(double CurrentTime, float)
    {
        if (IsIndexing())
        {
            const int32 Before = Index.Num();
            const double Deadline = FPlatformTime::Seconds() + ScanSliceSeconds;
            do
            {
                IndexDirectory();
            }
            while (IsIndexing() && FPlatformTime::Seconds() < Deadline);
            bNeedsRefresh |= Index.Num() != Before || !IsIndexing();
        }

        if (bNeedsRefresh && CurrentTime >= RefreshAfter)
        {
            RefreshResults();
            RefreshAfter = CurrentTime + QueryDebounceSeconds;
        }
        if (!IsIndexing() && !bNeedsRefresh)
        {
            Timer.Reset();
            return EActiveTimerReturnType::Stop;
        }
        return EActiveTimerReturnType::Continue;
    }

    void IndexDirectory()
    {
        const FPendingDirectory Directory = MoveTemp(PendingDirectories[NextDirectory++]);
        IFileManager::Get().IterateDirectory(*Directory.Path, [this, &Directory](const TCHAR* Path, bool bIsDirectory)
        {
            if (++EntriesVisited > MaxEntries || Index.Num() >= MaxFiles)
            {
                bIndexAborted = true;
                bIndexTruncated = true;
                return false;
            }

            const FString Name = FPaths::GetCleanFilename(Path);
            if (bIsDirectory)
            {
                if (ShouldDescendInto(Name) && (Directory.Depth != 0 || !bFilterRootDirectories || IsCodeDirectory(Name)))
                {
                    if (PendingDirectories.Num() < MaxDirectories && Directory.Depth < MaxDirectoryDepth)
                    {
                        PendingDirectories.Add({Path, Directory.Depth + 1});
                    }
                    else
                    {
                        bIndexTruncated = true;
                    }
                }
            }
            else if (IsSourceFile(Name))
            {
                FString AbsolutePath(Path);
                FPaths::NormalizeFilename(AbsolutePath);
                const FString RelativePath = AbsolutePath.StartsWith(Root, ESearchCase::IgnoreCase)
                    ? AbsolutePath.RightChop(Root.Len()) : AbsolutePath;
                Index.Add(MakeShared<FIndexedFile>(FIndexedFile{
                    MoveTemp(AbsolutePath), RelativePath, Name, RelativePath.ToLower(), Name.ToLower()
                }));
            }
            return true;
        });
    }

    void RefreshResults()
    {
        struct FMatch
        {
            FFileItem File;
            int32 Score;
        };

        TArray<FMatch> Matches;
        for (const FFileItem& File : Index)
        {
            int32 Score = 0;
            for (const FString& Term : SearchTerms)
            {
                const int32 NameScore = MatchScore(Term, File->SearchName);
                const int32 PathScore = MatchScore(Term, File->SearchPath);
                if (NameScore == INDEX_NONE && PathScore == INDEX_NONE)
                {
                    Score = INDEX_NONE;
                    break;
                }
                Score += FMath::Max(NameScore == INDEX_NONE ? INDEX_NONE : NameScore + 100, PathScore);
            }
            if (Score != INDEX_NONE)
            {
                Matches.Add({File, Score});
            }
        }

        Algo::Sort(Matches, [](const FMatch& Left, const FMatch& Right)
        {
            if (Left.Score != Right.Score)
            {
                return Left.Score > Right.Score;
            }
            return Left.File->RelativePath.Compare(Right.File->RelativePath, ESearchCase::IgnoreCase) < 0;
        });

        const TArray<FFileItem> Selection = ResultList->GetSelectedItems();
        const int32 Count = FMath::Min(Matches.Num(), MaxShownResults);
        Results.Reset(Count);
        for (int32 MatchIndex = 0; MatchIndex < Count; ++MatchIndex)
        {
            Results.Add(MoveTemp(Matches[MatchIndex].File));
        }
        ResultList->RequestListRefresh();
        if (Results.IsEmpty())
        {
            ResultList->ClearSelection();
        }
        else if (bQueryChanged || Selection.IsEmpty() || !Results.Contains(Selection[0]))
        {
            ResultList->SetSelection(Results[0]);
            ResultList->RequestScrollIntoView(Results[0]);
        }

        if (IsIndexing())
        {
            Status = LOCTEXT("Indexing", "Indexing C++ files…");
        }
        else if (bIndexTruncated)
        {
            Status = FText::Format(LOCTEXT("Truncated", "{0} matches in the available index. Index limit reached."), Matches.Num());
        }
        else if (Matches.IsEmpty())
        {
            Status = LOCTEXT("NoMatches", "No matching C++ files");
        }
        else
        {
            Status = FText::Format(LOCTEXT("Matches", "Showing {0} of {1} matches"), Count, Matches.Num());
        }
        bQueryChanged = false;
        bNeedsRefresh = false;
    }

    TSharedRef<ITableRow> GenerateRow(FFileItem Item, const TSharedRef<STableViewBase>& Owner)
    {
        return SNew(STableRow<FFileItem>, Owner)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot().AutoWidth().Padding(4.f, 3.f, 10.f, 3.f)
            [
                SNew(STextBlock).Text(FText::AsCultureInvariant(Item->Name))
            ]
            + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(0.f, 3.f, 4.f, 3.f)
            [
                SNew(STextBlock)
                .Text(FText::AsCultureInvariant(FPaths::GetPath(Item->RelativePath)))
                .ColorAndOpacity(FLinearColor(FColor(0xFFABB2BF)))
                .OverflowPolicy(ETextOverflowPolicy::Ellipsis)
                .ToolTipText(FText::AsCultureInvariant(Item->AbsolutePath))
            ]
        ];
    }

    void Dismiss()
    {
        if (const TSharedPtr<IMenu> ActiveMenu = Menu.Pin())
        {
            ActiveMenu->Dismiss();
        }
    }

    void ActivateFile(FFileItem Item)
    {
        if (Item && ChooseFile)
        {
            const FString Path = Item->AbsolutePath;
            TFunction<void(const FString&)> Chosen = MoveTemp(ChooseFile);
            Dismiss();
            Chosen(Path);
        }
    }
};
}

void OpenCppEditorFilePicker(const TSharedRef<SWidget>& Anchor, const FString& WorkspaceRoot,
    TFunction<void(const FString&)> OnFileChosen)
{
    FSlateApplication& Slate = FSlateApplication::Get();
    FWidgetPath OwnerPath;
    if (!Slate.GeneratePathToWidgetUnchecked(Anchor, OwnerPath))
    {
        return;
    }

    const TSharedRef<SCppEditorFilePicker> Picker = SNew(SCppEditorFilePicker)
        .WorkspaceRoot(WorkspaceRoot)
        .OnFileChosen(MoveTemp(OnFileChosen));
    const FGeometry& AnchorGeometry = Anchor->GetCachedGeometry();
    const FVector2D Position = AnchorGeometry.LocalToAbsolute(
        FVector2D(FMath::Max(0.0, (AnchorGeometry.GetLocalSize().X - PickerWidth) * 0.5), 12.0));
    const TSharedPtr<IMenu> Menu = Slate.PushMenu(Anchor, OwnerPath, Picker, Position,
        FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
    if (Menu)
    {
        Picker->AttachMenu(Menu);
    }
}

#undef LOCTEXT_NAMESPACE
