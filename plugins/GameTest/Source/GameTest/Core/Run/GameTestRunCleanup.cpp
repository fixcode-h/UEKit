// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Run/GameTestRunCleanup.h"

#include "Core/GameTestHistory.h"
#include "Core/GameTestJson.h"
#include "GameTest.h"

#include "Async/Async.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"

#include <atomic>

namespace GameTestRunCleanupImpl
{
	/** 没有 report.json 的目录放满这么多天才算没人要：可能是另一个编辑器正在跑的。 */
	constexpr double GCleanupUnfinishedDays = 3.0;

	/** 后台那一遍还在跑。 */
	std::atomic<bool> GCleanupRunning{ false };

	/** 从 InFrom 起正好是 InCount 个数字。 */
	bool AreDigits(const FString& InText, int32 InFrom, int32 InCount)
	{
		if (InFrom < 0 || InFrom + InCount > InText.Len())
		{
			return false;
		}
		for (int32 Index = InFrom; Index < InFrom + InCount; ++Index)
		{
			if (!FChar::IsDigit(InText[Index]))
			{
				return false;
			}
		}
		return true;
	}

	/** `-` + 8 位日期 + `-` + 6 位时间 从 InAt 开始。 */
	bool IsStampAt(const FString& InText, int32 InAt)
	{
		return InAt >= 0 && InAt + 16 <= InText.Len() && InText[InAt] == TEXT('-') && AreDigits(InText, InAt + 1, 8)
			&& InText[InAt + 9] == TEXT('-') && AreDigits(InText, InAt + 10, 6);
	}

	/**
	 * 自己写的返回文件：`<label>-年月日-时分秒-毫秒.json`，或按 run 覆盖的 `report-<runId>.json`。
	 * OutStamp 是名字里的时间（本地时间）；按 run 覆盖的名字里没有，返回空，由调用方拿文件时间补。
	 */
	bool ParseResponseName(const FString& InFileName, FString& OutStamp)
	{
		OutStamp.Reset();
		if (!InFileName.EndsWith(TEXT(".json")))
		{
			return false;
		}
		const FString Stem = InFileName.LeftChop(5);
		// 「-毫秒」是最后 4 个字
		const int32 At = Stem.Len() - 20;
		if (At > 0 && IsStampAt(Stem, At) && Stem[At + 16] == TEXT('-') && AreDigits(Stem, At + 17, 3))
		{
			OutStamp = Stem.Mid(At + 1);
			return true;
		}
		// runId 都以「-序号」结尾；不带序号的 report-xxx.json 是用户自己放的
		int32 Dash = INDEX_NONE;
		return Stem.StartsWith(TEXT("report-")) && Stem.FindLastChar(TEXT('-'), Dash) && Dash > 6 && Dash + 1 < Stem.Len() && AreDigits(Stem, Dash + 1, Stem.Len() - Dash - 1);
	}
}

bool GameTestRunCleanup::ParseRunDirName(const FString& InDirName, FString& OutStamp)
{
	using namespace GameTestRunCleanupImpl;
	// 从后往前去掉「-数字」（运行序号、重名时接的 -2），直到末尾正好是时间；旧版本的目录名就以时间结尾。
	// 时分秒本身也是「-数字」，所以每次先看末尾是不是时间，再去掉一段。
	FString Text = InDirName;
	for (int32 Round = 0; Round < 3; ++Round)
	{
		const int32 At = Text.Len() - 16;
		if (At > 0 && IsStampAt(Text, At))
		{
			OutStamp = Text.Mid(At + 1);
			return true;
		}
		int32 Dash = INDEX_NONE;
		if (!Text.FindLastChar(TEXT('-'), Dash) || Dash <= 0 || Dash == Text.Len() - 1 || !AreDigits(Text, Dash + 1, Text.Len() - Dash - 1))
		{
			return false;
		}
		Text = Text.Left(Dash);
	}
	return false;
}

TArray<FString> GameTestRunCleanup::PickStale(const TArray<FString>& InDirNames, const TSet<FString>& InReferenced, int32 InMaxRuns)
{
	struct FRunDir
	{
		FString Name;
		FString Stamp;
	};
	TArray<FString> Stale;
	if (InMaxRuns <= 0)
	{
		return Stale;
	}
	TArray<FRunDir> Runs;
	for (const FString& Name : InDirNames)
	{
		FRunDir Run;
		if (ParseRunDirName(Name, Run.Stamp))
		{
			Run.Name = Name;
			Runs.Add(MoveTemp(Run));
		}
	}
	if (Runs.Num() <= InMaxRuns)
	{
		return Stale;
	}
	Runs.Sort([](const FRunDir& A, const FRunDir& B) { return A.Stamp < B.Stamp; });
	for (int32 Index = 0; Index < Runs.Num() - InMaxRuns; ++Index)
	{
		if (!InReferenced.Contains(Runs[Index].Name))
		{
			Stale.Add(Runs[Index].Name);
		}
	}
	return Stale;
}

TSet<FString> GameTestRunCleanup::ReferencedDirs(const FJsonObject& InHistory)
{
	TSet<FString> Names;
	const TSharedPtr<FJsonObject> Scenarios = GameTestJson::TryGetObject(InHistory, TEXT("scenarios"));
	if (!Scenarios.IsValid())
	{
		return Names;
	}
	for (const auto& Pair : Scenarios->Values)
	{
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (!Pair.Value.IsValid() || !Pair.Value->TryGetArray(List) || List == nullptr)
		{
			continue;
		}
		for (const TSharedPtr<FJsonValue>& Item : *List)
		{
			const TSharedPtr<FJsonObject>* Entry = nullptr;
			FString Dir;
			if (Item.IsValid() && Item->TryGetObject(Entry) && Entry != nullptr && Entry->IsValid() && GameTestJson::TryGetString(**Entry, TEXT("outputDir"), Dir) && !Dir.IsEmpty())
			{
				Names.Add(FPaths::GetCleanFilename(Dir));
			}
		}
	}
	return Names;
}

int32 GameTestRunCleanup::PruneRuns(const FString& InRoot, const FString& InHistoryFile, int32 InMaxRuns)
{
	if (InRoot.IsEmpty() || InMaxRuns <= 0)
	{
		return 0;
	}
	IFileManager& Files = IFileManager::Get();
	TArray<FString> Names;
	Files.FindFiles(Names, *FPaths::Combine(InRoot, TEXT("*")), /*Files=*/false, /*Directories=*/true);
	if (Names.Num() <= InMaxRuns)
	{
		return 0;
	}

	TSet<FString> Referenced;
	if (Files.FileExists(*InHistoryFile))
	{
		// 历史读不出来（文件坏了、被别的程序占着）就不知道哪些还引用着：这次不清，下次 run 结束再来
		FScopeLock Guard(&GameTestHistory::FileLock());
		FString Error;
		const TSharedPtr<FJsonObject> History = GameTestJson::ParseObjectFromFile(InHistoryFile, Error);
		if (!History.IsValid())
		{
			return 0;
		}
		Referenced = ReferencedDirs(*History);
	}

	const FString UnfinishedBefore = (FDateTime::UtcNow() - FTimespan::FromDays(GameTestRunCleanupImpl::GCleanupUnfinishedDays)).ToString(TEXT("%Y%m%d-%H%M%S"));
	int32 Removed = 0;
	for (const FString& Name : PickStale(Names, Referenced, InMaxRuns))
	{
		if (Removed >= MaxRemovePerPass)
		{
			break;
		}
		const FString Dir = FPaths::Combine(InRoot, Name);
		FString Stamp;
		if (!Files.FileExists(*FPaths::Combine(Dir, TEXT("report.json"))) && (!ParseRunDirName(Name, Stamp) || !(Stamp < UnfinishedBefore)))
		{
			continue;
		}
		if (Files.DeleteDirectory(*Dir, /*RequireExists=*/false, /*Tree=*/true))
		{
			++Removed;
		}
	}
	return Removed;
}

void GameTestRunCleanup::PruneRunsInBackground(const FString& InRoot, const FString& InHistoryFile, int32 InMaxRuns)
{
	if (InMaxRuns <= 0 || GameTestRunCleanupImpl::GCleanupRunning.exchange(true))
	{
		return;
	}
	Async(EAsyncExecution::ThreadPool, [Root = InRoot, HistoryFile = InHistoryFile, InMaxRuns]()
	{
		const int32 Removed = PruneRuns(Root, HistoryFile, InMaxRuns);
		if (Removed > 0)
		{
			UE_LOG(LogGameTest, Display, TEXT("清掉了 %d 个旧的 run 产物目录（只留最近 %d 个和运行历史还引用的，项目设置 Game Test 里可以改）"), Removed, InMaxRuns);
		}
		GameTestRunCleanupImpl::GCleanupRunning.store(false);
	});
}

FString GameTestResponseFiles::Save(const FString& InDir, const FString& InText, const FString& InLabel, const FString& InFixedName, int32 InMaxFiles)
{
	IFileManager::Get().MakeDirectory(*InDir, /*Tree=*/true);
	if (!InFixedName.IsEmpty())
	{
		const FString Fixed = FPaths::Combine(InDir, FPaths::MakeValidFileName(InFixedName, TEXT('_')) + TEXT(".json"));
		// 先写旁边的临时文件再换名：面板、Agent 正在读上一份时不会读到写了一半的。
		// 换不过去（Windows 上正被别的程序占着）时不让引擎原地重试——它默认每次睡半秒，游戏线程就卡住了
		const FString Temp = Fixed + TEXT(".tmp");
		if (FFileHelper::SaveStringToFile(InText, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
			&& IFileManager::Get().Move(*Fixed, *Temp, /*Replace=*/true, /*EvenIfReadOnly=*/true, /*Attributes=*/false, /*bDoNotRetryOrError=*/true))
		{
			return Fixed;
		}
		IFileManager::Get().Delete(*Temp, /*RequireExists=*/false, /*EvenReadOnly=*/true, /*Quiet=*/true);
		// 退回带时间的名字，不能把旧内容的路径交出去
	}
	const FString Path = FPaths::Combine(InDir, FString::Printf(TEXT("%s-%s.json"), *InLabel, *FDateTime::Now().ToString(TEXT("%Y%m%d-%H%M%S-%s"))));
	if (!FFileHelper::SaveStringToFile(InText, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		return FString();
	}
	Prune(InDir, InMaxFiles);
	return Path;
}

int32 GameTestResponseFiles::Prune(const FString& InDir, int32 InMaxFiles)
{
	struct FResponse
	{
		FString Path;
		FString Stamp;
	};
	if (InDir.IsEmpty() || InMaxFiles <= 0)
	{
		return 0;
	}
	IFileManager& Files = IFileManager::Get();
	TArray<FString> Names;
	Files.FindFiles(Names, *FPaths::Combine(InDir, TEXT("*.json")), /*Files=*/true, /*Directories=*/false);
	TArray<FResponse> Mine;
	for (const FString& Name : Names)
	{
		FResponse One;
		if (GameTestRunCleanupImpl::ParseResponseName(Name, One.Stamp))
		{
			One.Path = FPaths::Combine(InDir, Name);
			Mine.Add(MoveTemp(One));
		}
	}
	if (Mine.Num() <= InMaxFiles)
	{
		return 0;
	}
	// 文件名里是本地时间，文件时间是 UTC：换到一起再比
	const FTimespan LocalOffset = FDateTime::Now() - FDateTime::UtcNow();
	for (FResponse& One : Mine)
	{
		if (One.Stamp.IsEmpty())
		{
			One.Stamp = (Files.GetTimeStamp(*One.Path) + LocalOffset).ToString(TEXT("%Y%m%d-%H%M%S-%s"));
		}
	}
	Mine.Sort([](const FResponse& A, const FResponse& B) { return A.Stamp < B.Stamp; });
	int32 Removed = 0;
	for (int32 Index = 0; Index < Mine.Num() - InMaxFiles; ++Index)
	{
		if (Files.Delete(*Mine[Index].Path, /*RequireExists=*/false, /*EvenReadOnly=*/false, /*Quiet=*/true))
		{
			++Removed;
		}
	}
	return Removed;
}
