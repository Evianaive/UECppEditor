#include "CppEditorDocument.h"

#include "Containers/StringConv.h"
#include "HAL/FileManager.h"
#include "HAL/UnrealMemory.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

namespace
{
	constexpr uint8 Utf8Bom[] = {0xef, 0xbb, 0xbf};

	void NormalizeLineEndings(FString& Text)
	{
		// Slate may return CRLF on each keystroke. Compact the existing
		// buffer instead of rebuilding the document one line at a time.
		const TCHAR* First = FCString::Strchr(*Text, '\r');
		if (!First) return;
		const int32 Length = Text.Len();
		int32 Write = int32(First - *Text);
		for (int32 Read = Write; Read < Length; ++Read)
		{
			const TCHAR C = Text[Read];
			if (C == '\r' && Read + 1 < Length && Text[Read + 1] == '\n') continue;
			Text[Write++] = C == '\r' ? '\n' : C;
		}
		Text.LeftInline(Write, EAllowShrinking::No);
	}

	const TCHAR* DetectLineEnding(const FString& Text)
	{
		for (int32 Index = 0; Index < Text.Len(); ++Index)
		{
			if (Text[Index] == TEXT('\r'))
			{
				return Index + 1 < Text.Len() && Text[Index + 1] == TEXT('\n')
					? TEXT("\r\n") : TEXT("\r");
			}
			if (Text[Index] == TEXT('\n'))
			{
				break;
			}
		}
		return TEXT("\n");
	}

	bool ReplaceSourceFile(const FString& Source, const FString& Destination)
	{
#if PLATFORM_WINDOWS
		FString NativeSource = Source;
		FString NativeDestination = Destination;
		FPaths::MakePlatformFilename(NativeSource);
		FPaths::MakePlatformFilename(NativeDestination);
		return ::MoveFileExW(*NativeSource, *NativeDestination, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
		return IFileManager::Get().Move(*Destination, *Source, true, false, false, true);
#endif
	}
}

bool FCppEditorDocument::Load(const FString& AbsolutePath, FString& Error)
{
	Error.Reset();
	if (IsDirty())
	{
		Error = TEXT("Save your changes before opening another file.");
		return false;
	}
	if (AbsolutePath.IsEmpty() || FPaths::IsRelative(AbsolutePath))
	{
		Error = TEXT("Enter an absolute source file path.");
		return false;
	}

	FString NewPath = FPaths::ConvertRelativePathToFull(AbsolutePath);
	FPaths::NormalizeFilename(NewPath);
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *NewPath, FILEREAD_Silent))
	{
		Error = FString::Printf(TEXT("Could not read %s"), *NewPath);
		return false;
	}

	const bool bNewBom = Bytes.Num() >= UE_ARRAY_COUNT(Utf8Bom)
		&& FMemory::Memcmp(Bytes.GetData(), Utf8Bom, UE_ARRAY_COUNT(Utf8Bom)) == 0;
	const int32 Offset = bNewBom ? UE_ARRAY_COUNT(Utf8Bom) : 0;
	const int32 ByteCount = Bytes.Num() - Offset;
	FString NewText;
	if (ByteCount > 0)
	{
		const uint8* Data = Bytes.GetData() + Offset;
		if (Bytes.Contains(uint8(0)))
		{
			Error = TEXT("This editor opens UTF-8 text files.");
			return false;
		}
		const FUTF8ToTCHAR Decoded(reinterpret_cast<const UTF8CHAR*>(Data), ByteCount);
		const FTCHARToUTF8 RoundTrip(Decoded.Get(), Decoded.Length());
		if (RoundTrip.Length() != ByteCount || FMemory::Memcmp(RoundTrip.Get(), Data, ByteCount) != 0)
		{
			Error = TEXT("This editor opens UTF-8 text files.");
			return false;
		}
		NewText = FString(Decoded.Length(), Decoded.Get());
	}

	LineEnding = DetectLineEnding(NewText);
	NormalizeLineEndings(NewText);
	Path = MoveTemp(NewPath);
	Text = MoveTemp(NewText);
	SavedText = Text;
	SavedBytes = MoveTemp(Bytes);
	bHasUtf8Bom = bNewBom;
	bHostBuffer = false;
	return true;
}

void FCppEditorDocument::SetHostBuffer(const FString& AbsolutePath, const FString& Draft, const FString& Saved)
{
	Path = AbsolutePath;
	SetText(Draft);
	SavedText = Saved;
	NormalizeLineEndings(SavedText);
	SavedBytes.Reset();
	bHostBuffer = true;
}

bool FCppEditorDocument::Save(FString& Error)
{
	Error.Reset();
	if (bHostBuffer)
	{
		Error = TEXT("Save this draft through its asset editor.");
		return false;
	}
	if (Path.IsEmpty())
	{
		Error = TEXT("Open a source file before saving.");
		return false;
	}
	if (!IsDirty())
	{
		return true;
	}

	const FString FileText = Text.Replace(TEXT("\n"), *LineEnding, ESearchCase::CaseSensitive);
	const FTCHARToUTF8 Encoded(*FileText, FileText.Len());
	TArray<uint8> UpdatedBytes;
	if (bHasUtf8Bom)
	{
		UpdatedBytes.Append(Utf8Bom, UE_ARRAY_COUNT(Utf8Bom));
	}
	if (Encoded.Length() > 0)
	{
		UpdatedBytes.Append(reinterpret_cast<const uint8*>(Encoded.Get()), Encoded.Length());
	}

	const FString Directory = FPaths::GetPath(Path);
	const FString Temporary = FPaths::CreateTempFilename(*Directory, TEXT(".ue-cpp-editor-"));
	ON_SCOPE_EXIT { IFileManager::Get().Delete(*Temporary, false, false, true); };
	if (!FFileHelper::SaveArrayToFile(TArrayView64<const uint8>(UpdatedBytes.GetData(), UpdatedBytes.Num()),
		*Temporary, &IFileManager::Get(), FILEWRITE_NoReplaceExisting | FILEWRITE_Silent))
	{
		Error = FString::Printf(TEXT("Could not write a temporary file in %s"), *Directory);
		return false;
	}

	TArray<uint8> CurrentBytes;
	if (!FFileHelper::LoadFileToArray(CurrentBytes, *Path, FILEREAD_Silent) || CurrentBytes != SavedBytes)
	{
		Error = TEXT("The file changed on disk. Your edits are still open.");
		return false;
	}
	if (!ReplaceSourceFile(Temporary, Path))
	{
		Error = FString::Printf(TEXT("Could not replace %s. Your edits are still open."), *Path);
		return false;
	}

	SavedText = Text;
	SavedBytes = MoveTemp(UpdatedBytes);
	return true;
}

void FCppEditorDocument::SetText(const FString& NewText)
{
	Text = NewText;
	NormalizeLineEndings(Text);
}
