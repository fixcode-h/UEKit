// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Run/GameTestRunSnapshot.h"

#include "Core/GameTestRunConfig.h"
#include "Shot/GameTestShot.h"
#include "GameTestCompat.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"

namespace GameTestRunSnapshotImpl
{
	/** 一个文件拷进快照：成功返回 {path, sha1, bytes}，跳过时写原因。 */
	TSharedPtr<FJsonObject> CopyOne(const FString& InScenarioRoot, const FString& InRelative, const FString& InSnapshotDir, FString& OutSkipped)
	{
		const FString Source = FPaths::Combine(InScenarioRoot, InRelative);
		const int64 Size = IFileManager::Get().FileSize(*Source);
		if (Size < 0)
		{
			OutSkipped = FString::Printf(TEXT("%s：读不到"), *InRelative);
			return nullptr;
		}
		if (Size > GameTestRunSnapshot::MaxFileBytes)
		{
			OutSkipped = FString::Printf(TEXT("%s：超过 1 MB，没拷"), *InRelative);
			return nullptr;
		}
		TArray<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *Source))
		{
			OutSkipped = FString::Printf(TEXT("%s：读不到"), *InRelative);
			return nullptr;
		}
		const FString Target = FPaths::Combine(InSnapshotDir, InRelative);
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Target), /*Tree=*/true);
		if (!FFileHelper::SaveArrayToFile(Bytes, *Target))
		{
			OutSkipped = FString::Printf(TEXT("%s：写不进 run 目录"), *InRelative);
			return nullptr;
		}
		FSHAHash Hash;
		FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num(), Hash.Hash);
		const TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetStringField(TEXT("path"), InRelative);
		Entry->SetStringField(TEXT("sha1"), Hash.ToString().ToLower());
		Entry->SetNumberField(TEXT("bytes"), static_cast<double>(Bytes.Num()));
		return Entry;
	}
}

const TCHAR* GameTestRunSnapshot::DirName()
{
	return TEXT("scenario");
}

TSharedPtr<FJsonObject> GameTestRunSnapshot::Save(const FString& InScenarioRoot, const FString& InScenario, const TArray<FString>& InCalled, const FString& InRunDir)
{
	if (InScenarioRoot.IsEmpty() || InScenario.IsEmpty() || InRunDir.IsEmpty() || !FPaths::IsRelative(InScenario) || InScenario.Contains(TEXT("..")))
	{
		return nullptr;
	}
	if (!IFileManager::Get().FileExists(*FPaths::Combine(InScenarioRoot, InScenario)))
	{
		return nullptr;
	}

	// 场景本身、被 call 的子脚本、运行配置（守护、前置步骤也影响这次跑出来的结果），去重
	TArray<FString> Files;
	Files.Add(InScenario.Replace(TEXT("\\"), TEXT("/")));
	for (const FString& Called : InCalled)
	{
		Files.AddUnique(Called.Replace(TEXT("\\"), TEXT("/")));
	}
	if (IFileManager::Get().FileExists(*FPaths::Combine(InScenarioRoot, GameTestRunConfig::FileName())))
	{
		Files.AddUnique(GameTestRunConfig::FileName());
	}

	const FString SnapshotDir = FPaths::Combine(InRunDir, DirName());
	TArray<TSharedPtr<FJsonValue>> Copied;
	TArray<TSharedPtr<FJsonValue>> Skipped;
	for (int32 Index = 0; Index < Files.Num(); ++Index)
	{
		if (Index >= MaxFiles)
		{
			Skipped.Add(MakeShared<FJsonValueString>(FString::Printf(TEXT("还有 %d 个文件超过上限 %d，没拷"), Files.Num() - MaxFiles, MaxFiles)));
			break;
		}
		FString Reason;
		const TSharedPtr<FJsonObject> Entry = GameTestRunSnapshotImpl::CopyOne(InScenarioRoot, Files[Index], SnapshotDir, Reason);
		if (Entry.IsValid())
		{
			Copied.Add(MakeShared<FJsonValueObject>(Entry));
		}
		else
		{
			Skipped.Add(MakeShared<FJsonValueString>(Reason));
		}
	}
	if (Copied.Num() == 0)
	{
		return nullptr;
	}
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	// 相对项目根（面板按它读快照、和现在的文件比）
	Json->SetStringField(TEXT("dir"), GameTestShot::ToProjectRelative(SnapshotDir));
	Json->SetArrayField(TEXT("files"), Copied);
	if (Skipped.Num() > 0)
	{
		Json->SetArrayField(TEXT("skipped"), Skipped);
	}
	return Json;
}
