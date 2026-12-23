// Copyright Epic Games, Inc. All Rights Reserved.

#include "CQTest.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"
#include "Core/Run/GameTestRunFiles.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_AUTOMATION_WORKER

TEST_CLASS_WITH_FLAGS(GameTestRunFilesTest, "GameTest.RunFiles",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
{
	FString Root;
	FDateTime At;

	BEFORE_EACH()
	{
		Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("GameTestRunFilesTest"));
		IFileManager::Get().DeleteDirectory(*Root, /*RequireExists=*/false, /*Tree=*/true);
		At = FDateTime(2026, 12, 23, 1, 2, 3);
	}

	AFTER_EACH()
	{
		IFileManager::Get().DeleteDirectory(*Root, /*RequireExists=*/false, /*Tree=*/true);
	}

	/** 场景名可以随便起：文件系统不认的字符换掉，不多出一层目录，也不会建不出来。 */
	TEST_METHOD(DirName_ReplacesInvalidCharsAndKeepsRowAndSequence)
	{
		const FString Name = GameTestRunFiles::MakeDirName(TEXT("登录/大厅:进入?"), TEXT("账号|A"), At, 7);
		ASSERT_THAT(IsTrue(Name == TEXT("登录_大厅_进入_-账号_A-20261223-010203-7"), *Name));

		const FString Control = GameTestRunFiles::MakeDirName(TEXT("第一行\n第二行\t*"), FString(), At, 1);
		ASSERT_THAT(IsTrue(Control == TEXT("第一行_第二行__-20261223-010203-1"), *Control));

		const FString NoName = GameTestRunFiles::MakeDirName(TEXT("  "), FString(), At, 2);
		ASSERT_THAT(IsTrue(NoName == TEXT("run-20261223-010203-2"), *NoName));
	}

	/** 名字和行名都很长也不顶满路径长度（下面还要放 failures/、截图）。 */
	TEST_METHOD(DirName_LimitsLength)
	{
		const FString Name = GameTestRunFiles::MakeDirName(FString::ChrN(300, TEXT('a')), FString::ChrN(300, TEXT('b')), At, 12);
		ASSERT_THAT(IsTrue(Name == FString::ChrN(GameTestRunFiles::MaxNameChars, TEXT('a')) + TEXT("-") + FString::ChrN(GameTestRunFiles::MaxRowChars, TEXT('b')) + TEXT("-20261223-010203-12"), *Name));
	}

	/** 按表跑、失败自动重跑时，同一秒里跑完的几次各有各的目录；序号也一样（两个编辑器各自从 1 数）时接 -2。 */
	TEST_METHOD(Dir_SameSecondNeverShared)
	{
		TSet<FString> Dirs;
		for (int32 Sequence = 1; Sequence <= 5; ++Sequence)
		{
			Dirs.Add(GameTestRunFiles::MakeDir(Root, TEXT("登录"), FString(), At, Sequence));
		}
		ASSERT_THAT(AreEqual(5, Dirs.Num()));

		const FString First = GameTestRunFiles::MakeDir(Root, TEXT("登录"), TEXT("账号A"), At, 1);
		ASSERT_THAT(IsTrue(IFileManager::Get().MakeDirectory(*First, /*Tree=*/true)));
		const FString Second = GameTestRunFiles::MakeDir(Root, TEXT("登录"), TEXT("账号A"), At, 1);
		ASSERT_THAT(IsTrue(Second == First + TEXT("-2"), *Second));
	}

	/** 目录还没有（第一步就失败，没截过图）时自己建出来。 */
	TEST_METHOD(WriteReport_CreatesDirAndFile)
	{
		FGameTestReport Report;
		Report.RunId = TEXT("login-1");
		Report.Name = TEXT("login");
		Report.bSucceeded = true;
		const FString Dir = FPaths::Combine(Root, TEXT("login-20261223-010203-1"));
		FString Error;
		ASSERT_THAT(IsTrue(GameTestRunFiles::WriteReport(Report, Dir, Error), *Error));
		ASSERT_THAT(IsTrue(Error.IsEmpty()));

		const TSharedPtr<FJsonObject> Json = GameTestJson::ParseObjectFromFile(FPaths::Combine(Dir, TEXT("report.json")), Error);
		ASSERT_THAT(IsTrue(Json.IsValid(), *Error));
		FString RunId;
		ASSERT_THAT(IsTrue(Json->TryGetStringField(TEXT("runId"), RunId) && RunId == TEXT("login-1")));
		ASSERT_THAT(IsFalse(Json->HasField(TEXT("reportError"))));
	}

	/** 报告存不下来：说清楚是哪个目录、怎么办；放进返回里用户才看得到（以前只有一行日志）。 */
	TEST_METHOD(WriteReport_FailureSaysWhy)
	{
		// 该是目录的地方放着一个同名文件，目录就建不出来
		const FString Dir = FPaths::Combine(Root, TEXT("login-20261223-010203-1"));
		ASSERT_THAT(IsTrue(FFileHelper::SaveStringToFile(TEXT("占位"), *Dir, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)));

		FGameTestReport Report;
		Report.RunId = TEXT("login-1");
		Report.bSucceeded = true;
		FString Error;
		ASSERT_THAT(IsFalse(GameTestRunFiles::WriteReport(Report, Dir, Error)));
		ASSERT_THAT(IsTrue(Error.Contains(TEXT("报告没存下来")) && Error.Contains(TEXT("login-20261223-010203-1")), *Error));

		Report.ReportError = Error;
		const TSharedPtr<FJsonObject> Json = Report.ToJson();
		FString Shown;
		ASSERT_THAT(IsTrue(Json.IsValid() && Json->TryGetStringField(TEXT("reportError"), Shown) && Shown == Error));
		bool bSucceeded = false;
		ASSERT_THAT(IsTrue(Json->TryGetBoolField(TEXT("succeeded"), bSucceeded) && bSucceeded, TEXT("报告是证物，存不下不改判结论")));
	}
};

#endif
