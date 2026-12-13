#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"

/** A single file buffer. Offsets in the in-memory text use LF separators. */
class CPPEDITORCORE_API FCppEditorDocument
{
public:
	bool Load(const FString& AbsolutePath, FString& Error);
	bool Save(FString& Error);

	void SetText(const FString& NewText);
	const FString& GetText() const { return Text; }
	const FString& GetPath() const { return Path; }
	bool IsDirty() const { return !Text.Equals(SavedText, ESearchCase::CaseSensitive); }

private:
	FString Path;
	FString Text;
	FString SavedText;
	FString LineEnding = TEXT("\n");
	TArray<uint8> SavedBytes;
	bool bHasUtf8Bom = false;
};
