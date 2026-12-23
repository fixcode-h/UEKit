// Copyright Epic Games, Inc. All Rights Reserved.

#include "CQTest.h"

#include "Core/GameTestJson.h"
#include "Core/Run/GameTestRunCleanup.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_AUTOMATION_WORKER

TEST_CLASS_WITH_FLAGS(GameTestRunCleanupTest, "GameTest.RunCleanup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
{
	FString Root;

	BEFORE_EACH()
	{
		Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("GameTestRunCleanupTest"));
		IFileManager::Get().DeleteDirectory(*Root, /*RequireExists=*/false, /*Tree=*/true);
		IFileManager::Get().MakeDirectory(*Root, /*Tree=*/true);
	}

	AFTER_EACH()
	{
		IFileManager::Get().DeleteDirectory(*Root, /*RequireExists=*/false, /*Tree=*/true);
	}

	void WriteFile(const FString& InRelative, const FString& InText)
	{
		const FString Path = FPaths::Combine(Root, InRelative);
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), /*Tree=*/true);
		FFileHelper::SaveStringToFile(InText, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	bool HasDir(const FString& InName) const
	{
		return IFileManager::Get().DirectoryExists(*FPaths::Combine(Root, InName));
	}

	bool HasFile(const FString& InRelative) const
	{
		return IFileManager::Get().FileExists(*FPaths::Combine(Root, InRelative));
	}

	int32 CountFiles(const FString& InDir) const
	{
		TArray<FString> Names;
		IFileManager::Get().FindFiles(Names, *FPaths::Combine(Root, InDir, TEXT("*")), /*Files=*/true, /*Directories=*/false);
		return Names.Num();
	}

	/** 新旧两种目录名都认得；基线、录制截图、用户改过名的不认（就不会清）。 */
	TEST_METHOD(ParseRunDirName_OldAndNewNames)
	{
		FString Stamp;
		ASSERT_THAT(IsTrue(GameTestRunCleanup::ParseRunDirName(TEXT("登录-20261223-010203"), Stamp) && Stamp == TEXT("20261223-010203"), *Stamp));
		ASSERT_THAT(IsTrue(GameTestRunCleanup::ParseRunDirName(TEXT("登录-账号A-20261223-010203-17"), Stamp) && Stamp == TEXT("20261223-010203"), *Stamp));
		ASSERT_THAT(IsTrue(GameTestRunCleanup::ParseRunDirName(TEXT("第-2-关-20261223-010203-17-2"), Stamp) && Stamp == TEXT("20261223-010203"), *Stamp));
		for (const TCHAR* Name : { TEXT("baselines"), TEXT("responses"), TEXT("shots"), TEXT("登录-20261223-010203-7-留着"), TEXT("登录-7"), TEXT("20261223-010203"), TEXT("登录-20261223") })
		{
			ASSERT_THAT(IsFalse(GameTestRunCleanup::ParseRunDirName(Name, Stamp), Name));
		}
	}

	TEST_METHOD(PickStale_OldestFirstAndKeepsReferenced)
	{
		const TArray<FString> Names = { TEXT("b-20261203-000000-1"), TEXT("a-20261201-000000"), TEXT("baselines"), TEXT("c-20261204-000000-1"), TEXT("a-20261202-000000-9") };
		const TArray<FString> Stale = GameTestRunCleanup::PickStale(Names, { TEXT("a-20261202-000000-9") }, 1);
		ASSERT_THAT(AreEqual(2, Stale.Num()));
		ASSERT_THAT(IsTrue(Stale[0] == TEXT("a-20261201-000000") && Stale[1] == TEXT("b-20261203-000000-1")));
		ASSERT_THAT(AreEqual(0, GameTestRunCleanup::PickStale(Names, {}, 4).Num()));
		ASSERT_THAT(AreEqual(0, GameTestRunCleanup::PickStale(Names, {}, 0).Num(), TEXT("0 = 不清理")));
	}

	/** 真删一遍：只删「旧的、跑完了、历史没引用」的 run 目录。 */
	TEST_METHOD(PruneRuns_KeepsReferencedRunningAndUserFiles)
	{
		const FString Now = FDateTime::UtcNow().ToString(TEXT("%Y%m%d-%H%M%S"));
		const FString Running = FString::Printf(TEXT("running-%s-1"), *Now);
		WriteFile(TEXT("old-20250101-000000/report.json"), TEXT("{}"));
		WriteFile(TEXT("old-20250101-000000/failures/step-1.png"), TEXT("x"));
		WriteFile(TEXT("old-20250102-000000-3/report.json"), TEXT("{}"));
		WriteFile(TEXT("kept-20250101-000000/report.json"), TEXT("{}"));
		WriteFile(TEXT("crashed-20250101-000000-1/step.png"), TEXT("x"));
		WriteFile(Running + TEXT("/step.png"), TEXT("x"));
		WriteFile(TEXT("zz-29990101-000000-1/report.json"), TEXT("{}"));
		WriteFile(TEXT("old-20250101-000000-留着/report.json"), TEXT("{}"));
		WriteFile(TEXT("baselines/login.png"), TEXT("x"));
		WriteFile(TEXT("我的笔记/a.txt"), TEXT("x"));
		WriteFile(TEXT("history.json"), TEXT("{\"version\":1,\"scenarios\":{\"场景/登录.json\":[{\"runId\":\"kept-1\",\"outputDir\":\"Saved/GameTest/kept-20250101-000000\"}]}}"));

		const int32 Removed = GameTestRunCleanup::PruneRuns(Root, FPaths::Combine(Root, TEXT("history.json")), 1);
		ASSERT_THAT(AreEqual(3, Removed));
		ASSERT_THAT(IsFalse(HasDir(TEXT("old-20250101-000000")) || HasDir(TEXT("old-20250102-000000-3")) || HasDir(TEXT("crashed-20250101-000000-1"))));
		ASSERT_THAT(IsTrue(HasFile(TEXT("kept-20250101-000000/report.json")), TEXT("历史还引用着")));
		ASSERT_THAT(IsTrue(HasDir(Running), TEXT("没有 report.json 的可能正在跑")));
		ASSERT_THAT(IsTrue(HasDir(TEXT("zz-29990101-000000-1")) && HasFile(TEXT("baselines/login.png")) && HasFile(TEXT("我的笔记/a.txt")) && HasDir(TEXT("old-20250101-000000-留着"))));
	}

	/** 历史文件读不出来就不知道哪些还引用着：这一次什么都不删。 */
	TEST_METHOD(PruneRuns_UnreadableHistoryRemovesNothing)
	{
		WriteFile(TEXT("a-20250101-000000/report.json"), TEXT("{}"));
		WriteFile(TEXT("b-20250102-000000/report.json"), TEXT("{}"));
		WriteFile(TEXT("history.json"), TEXT("{\"scenarios\":{"));
		const FString History = FPaths::Combine(Root, TEXT("history.json"));
		ASSERT_THAT(AreEqual(0, GameTestRunCleanup::PruneRuns(Root, History, 1)));
		IFileManager::Get().Delete(*History);
		ASSERT_THAT(AreEqual(1, GameTestRunCleanup::PruneRuns(Root, History, 1), TEXT("还没有历史文件时照常清")));
		ASSERT_THAT(IsTrue(HasDir(TEXT("b-20250102-000000"))));
	}

	/** 等一个作业要读几十遍快照：只有一份文件，内容是最新的。 */
	TEST_METHOD(Responses_FixedNameOverwrites)
	{
		const FString Dir = FPaths::Combine(Root, TEXT("responses"));
		FString Path;
		for (int32 Index = 0; Index < 30; ++Index)
		{
			Path = GameTestResponseFiles::Save(Dir, FString::Printf(TEXT("{\"n\":%d}"), Index), TEXT("job"), TEXT("job"), 5);
		}
		ASSERT_THAT(IsTrue(FPaths::GetCleanFilename(Path) == TEXT("job.json"), *Path));
		ASSERT_THAT(AreEqual(1, CountFiles(TEXT("responses"))));
		FString Text;
		ASSERT_THAT(IsTrue(FFileHelper::LoadFileToString(Text, *Path) && Text == TEXT("{\"n\":29}"), *Text));
	}

	/** 每次一个文件的只留最近几份；旧版本写的一起清，用户自己放的不动。 */
	TEST_METHOD(Responses_KeepsRecentAndUserFiles)
	{
		const FString Dir = FPaths::Combine(Root, TEXT("responses"));
		for (int32 Index = 0; Index < 8; ++Index)
		{
			WriteFile(FString::Printf(TEXT("responses/job-2025010%d-000000-123.json"), Index + 1), TEXT("{}"));
		}
		// 按 run 覆盖的名字里没有时间，按文件时间算：刚写的，比上面那些新
		WriteFile(TEXT("responses/report-login-7.json"), TEXT("{}"));
		WriteFile(TEXT("responses/我存的.json"), TEXT("{}"));
		WriteFile(TEXT("responses/report-给策划看.json"), TEXT("{}"));
		WriteFile(TEXT("responses/runs.json"), TEXT("{}"));

		const FString Path = GameTestResponseFiles::Save(Dir, TEXT("{}"), TEXT("dump"), FString(), 3);
		ASSERT_THAT(IsTrue(FPaths::GetCleanFilename(Path).StartsWith(TEXT("dump-")), *Path));
		ASSERT_THAT(AreEqual(6, CountFiles(TEXT("responses")), TEXT("留 3 份（刚写的两份 + 最近的一份旧的）加 3 个不归它清的")));
		ASSERT_THAT(IsTrue(HasFile(TEXT("responses/job-20250108-000000-123.json")) && HasFile(TEXT("responses/report-login-7.json"))));
		ASSERT_THAT(IsTrue(HasFile(TEXT("responses/我存的.json")) && HasFile(TEXT("responses/report-给策划看.json")) && HasFile(TEXT("responses/runs.json"))));
		ASSERT_THAT(AreEqual(0, GameTestResponseFiles::Prune(Dir, 0), TEXT("0 = 不清理")));
	}

	/** 写不进去时返回空串，调用方就不会把一个不存在（或内容是旧的）的路径交出去。 */
	TEST_METHOD(Responses_WriteFailureReturnsEmpty)
	{
		WriteFile(TEXT("responses"), TEXT("占位"));
		ASSERT_THAT(IsTrue(GameTestResponseFiles::Save(FPaths::Combine(Root, TEXT("responses")), TEXT("{}"), TEXT("job"), TEXT("job"), 5).IsEmpty()));
	}
};

#endif
