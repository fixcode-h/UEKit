// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/ForgeManifest.h"
#include "Core/ForgeJsonText.h"

#include "Misc/DateTime.h"

namespace ForgeManifest
{

namespace
{
	const TCHAR* const GFieldEntries = TEXT("entries");
	const TCHAR* const GFieldConfigPath = TEXT("configPath");
	const TCHAR* const GFieldContentHash = TEXT("contentHash");
	const TCHAR* const GFieldAssetPath = TEXT("assetPath");
	const TCHAR* const GFieldImportedAt = TEXT("importedAtUtc");
	const TCHAR* const GFieldAssetMTime = TEXT("assetMTimeUtc");
}

bool Load(const FString& InManifestPath, TMap<FString, FManifestEntry>& OutEntries, FString& OutError)
{
	OutEntries.Reset();

	// 清单不存在是正常状态（第一次运行），不是错误。
	if (!FPaths::FileExists(InManifestPath))
	{
		return true;
	}

	TSharedPtr<FJsonObject> Json;
	if (!ForgeJsonText::LoadObject(InManifestPath, Json, OutError))
	{
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
	if (!Json->TryGetArrayField(GFieldEntries, Entries))
	{
		return true;
	}

	for (const TSharedPtr<FJsonValue>& Value : *Entries)
	{
		const TSharedPtr<FJsonObject>* EntryObject = nullptr;
		if (!Value.IsValid() || !Value->TryGetObject(EntryObject) || !EntryObject->IsValid())
		{
			continue;
		}

		FManifestEntry Entry;
		(*EntryObject)->TryGetStringField(GFieldConfigPath, Entry.ConfigPath);
		(*EntryObject)->TryGetStringField(GFieldContentHash, Entry.ContentHash);
		(*EntryObject)->TryGetStringField(GFieldAssetPath, Entry.AssetPath);
		(*EntryObject)->TryGetStringField(GFieldImportedAt, Entry.ImportedAtUtc);
		(*EntryObject)->TryGetStringField(GFieldAssetMTime, Entry.AssetMTimeUtc);

		if (!Entry.ConfigPath.IsEmpty())
		{
			OutEntries.Add(Entry.ConfigPath, MoveTemp(Entry));
		}
	}

	return true;
}

bool Save(const FString& InManifestPath, const TMap<FString, FManifestEntry>& InEntries, FString& OutError)
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();

	TArray<TSharedPtr<FJsonValue>> Entries;
	Entries.Reserve(InEntries.Num());

	// 按键排序后写出：清单是要入库的文本，顺序稳定才能让 diff 只显示真正的变化。
	TArray<FString> SortedKeys;
	InEntries.GetKeys(SortedKeys);
	SortedKeys.Sort();

	for (const FString& Key : SortedKeys)
	{
		const FManifestEntry& Entry = InEntries[Key];

		const TSharedPtr<FJsonObject> EntryObject = MakeShared<FJsonObject>();
		EntryObject->SetStringField(GFieldConfigPath, Entry.ConfigPath);
		EntryObject->SetStringField(GFieldContentHash, Entry.ContentHash);
		EntryObject->SetStringField(GFieldAssetPath, Entry.AssetPath);
		EntryObject->SetStringField(GFieldImportedAt, Entry.ImportedAtUtc);

		// 老条目（还没重新导入过）没有这个字段：不写空值——它们继续走 dry-run 精判。
		if (!Entry.AssetMTimeUtc.IsEmpty())
		{
			EntryObject->SetStringField(GFieldAssetMTime, Entry.AssetMTimeUtc);
		}
		Entries.Add(MakeShared<FJsonValueObject>(EntryObject));
	}

	Json->SetArrayField(GFieldEntries, Entries);
	return ForgeJsonText::SaveObject(InManifestPath, Json, OutError);
}

} // namespace ForgeManifest
