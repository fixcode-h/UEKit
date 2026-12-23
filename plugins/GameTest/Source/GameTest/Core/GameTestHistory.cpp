// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/GameTestHistory.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"
#include "GameTest.h"
#include "GameTestCompat.h"
#include "Shot/GameTestShot.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"

namespace
{
	/** 历史里失败原因的长度：列表的提示里放得下一两句就够，完整的看报告。 */
	constexpr int32 GHistoryMaxMessageChars = 200;
}

FString GameTestHistory::FilePath()
{
	return FPaths::Combine(GameTestShot::GetOutputRootDir(), TEXT("history.json"));
}

FCriticalSection& GameTestHistory::FileLock()
{
	static FCriticalSection Lock;
	return Lock;
}

void GameTestHistory::Append(FJsonObject& InOutAll, const FString& InScenario, const TSharedPtr<FJsonObject>& InEntry)
{
	if (InScenario.IsEmpty() || !InEntry.IsValid())
	{
		return;
	}

	TSharedPtr<FJsonObject> Scenarios = GameTestJson::TryGetObject(InOutAll, TEXT("scenarios"));
	if (!Scenarios.IsValid())
	{
		Scenarios = MakeShared<FJsonObject>();
		InOutAll.SetObjectField(TEXT("scenarios"), Scenarios);
	}

	TArray<TSharedPtr<FJsonValue>> List;
	if (const TArray<TSharedPtr<FJsonValue>>* Old = GameTestJson::TryGetArray(*Scenarios, *InScenario))
	{
		List = *Old;
	}
	List.Insert(MakeShared<FJsonValueObject>(InEntry), 0);
	if (List.Num() > Keep)
	{
		List.SetNum(Keep);
	}
	Scenarios->SetArrayField(InScenario, List);
}

TSharedPtr<FJsonObject> GameTestHistory::MakeEntry(const FGameTestReport& InReport, const FString& InOutputDirRelative)
{
	const TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
	Entry->SetStringField(TEXT("runId"), InReport.RunId);
	if (!InReport.Row.IsEmpty())
	{
		Entry->SetStringField(TEXT("row"), InReport.Row);
	}
	Entry->SetBoolField(TEXT("succeeded"), InReport.bSucceeded);
	Entry->SetStringField(TEXT("startedAtUtc"), InReport.StartedAtUtc);
	Entry->SetNumberField(TEXT("durationMs"), FMath::RoundToDouble(InReport.DurationMs));
	Entry->SetNumberField(TEXT("total"), InReport.Steps.Num());
	Entry->SetNumberField(TEXT("failed"), InReport.CountByStatus(EGameTestStepStatus::Failed));
	if (InReport.Outcome == TEXT("blocked") || InReport.Outcome == TEXT("aborted") || InReport.Outcome == TEXT("flaky"))
	{
		// 前置不满足（2.8.0）、游戏被停止或人为停止（2.10.0 / 2.21.0）：历史里和测试失败分开显示
		Entry->SetStringField(TEXT("outcome"), InReport.Outcome);
		if (!InReport.AbortedReason.IsEmpty())
		{
			Entry->SetStringField(TEXT("abortedReason"), InReport.AbortedReason.Left(200));
		}
	}
	if (!InReport.FailCategory.IsEmpty())
	{
		Entry->SetStringField(TEXT("failCategory"), InReport.FailCategory);
	}
	if (InReport.Attempt > 1)
	{
		Entry->SetStringField(TEXT("firstRunId"), InReport.FirstRunId);
	}
	if (InReport.Revision > 0)
	{
		Entry->SetNumberField(TEXT("revision"), InReport.Revision);
	}
	if (!InOutputDirRelative.IsEmpty())
	{
		Entry->SetStringField(TEXT("outputDir"), InOutputDirRelative);
	}
	if (InReport.bCancelled)
	{
		// 人为停止的（2.21.0）：留一条记录但不算一次失败，也不记「第 N 步失败」——停下那一步记的「已取消」不是测试失败
		Entry->SetBoolField(TEXT("cancelled"), true);
		return Entry;
	}

	for (const FGameTestStepRecord& Record : InReport.Steps)
	{
		if (Record.Status == EGameTestStepStatus::Failed && !Record.bWarn && !Record.bSuperseded)
		{
			// 第几步（从 1 数，和面板、报告里说的一致）和原因
			// 前置步骤失败记成第 0 步：场景本身一步都没跑
			Entry->SetNumberField(TEXT("failedStep"), Record.Step.bSetup ? 0 : Record.Step.Index + 1);
			// 块里的步骤 Index 是它在所在槽里的序号，和顶层的第几步分不开：再记路径（steps.1.do.3），面板按它对到步骤上
			if (!Record.Step.bSetup && !Record.Step.Path.IsEmpty())
			{
				Entry->SetStringField(TEXT("failedPath"), Record.Step.Path);
			}
			Entry->SetStringField(TEXT("message"), Record.Message.Left(GHistoryMaxMessageChars));
			break;
		}
	}
	return Entry;
}

TSharedPtr<FJsonObject> GameTestHistory::Load()
{
	FString Error;
	TSharedPtr<FJsonObject> All;
	if (FPaths::FileExists(FilePath()))
	{
		All = GameTestJson::ParseObjectFromFile(FilePath(), Error);
		if (!All.IsValid())
		{
			UE_LOG(LogGameTest, Warning, TEXT("history.json 读不了（%s），当作没有历史"), *Error);
		}
	}
	if (!All.IsValid())
	{
		All = MakeShared<FJsonObject>();
	}
	if (!GameTestJson::TryGetObject(*All, TEXT("scenarios")).IsValid())
	{
		All->SetObjectField(TEXT("scenarios"), MakeShared<FJsonObject>());
	}
	return All;
}

void GameTestHistory::Record(const FGameTestReport& InReport, const FString& InOutputDirRelative)
{
	if (InReport.Scenario.IsEmpty())
	{
		return;
	}

	FScopeLock Guard(&FileLock());
	const TSharedPtr<FJsonObject> All = Load();
	// 按表跑的一行单独一条历史（场景#行）：几行参数各有成败，混进脚本自己的历史条会被当成时好时坏
	const FString Key = InReport.Row.IsEmpty() ? InReport.Scenario : FString::Printf(TEXT("%s#%s"), *InReport.Scenario, *InReport.Row);
	Append(*All, Key, MakeEntry(InReport, InOutputDirRelative));

	IFileManager::Get().MakeDirectory(*FPaths::GetPath(FilePath()), /*Tree=*/true);
	if (!FFileHelper::SaveStringToFile(GameTestJson::ToPrettyString(All), *FilePath(), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogGameTest, Warning, TEXT("运行历史写不进 %s（这次 run 的结论不受影响）"), *FilePath());
	}
}

TSharedPtr<FJsonObject> GameTestHistory::Compact(const FJsonObject& InAll)
{
	const TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	const TSharedPtr<FJsonObject> Scenarios = GameTestJson::TryGetObject(InAll, TEXT("scenarios"));
	if (!Scenarios.IsValid())
	{
		return Out;
	}

	for (const auto& Pair : Scenarios->Values)
	{
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (!Pair.Value.IsValid() || !Pair.Value->TryGetArray(List) || List == nullptr)
		{
			continue;
		}
		FString Marks;
		for (const TSharedPtr<FJsonValue>& Item : *List)
		{
			const TSharedPtr<FJsonObject>* Entry = nullptr;
			bool bSucceeded = false;
			FString Outcome;
			if (Item.IsValid() && Item->TryGetObject(Entry) && Entry != nullptr)
			{
				(*Entry)->TryGetBoolField(TEXT("succeeded"), bSucceeded);
				(*Entry)->TryGetStringField(TEXT("outcome"), Outcome);
			}
			// p 通过、f 失败、b 前置不满足、a 游戏被停止（2.10.0）或人为停止（2.21.0）、k 时好时坏（2.13.0，失败后重跑才过）：b、a 不算测试失败，历史条上分开画
			Marks.AppendChar(Outcome == TEXT("blocked") ? TEXT('b') : Outcome == TEXT("aborted") ? TEXT('a') : Outcome == TEXT("flaky") ? TEXT('k') : bSucceeded ? TEXT('p') : TEXT('f'));
		}
		Out->SetStringField(GAMETEST_JSON_KEY(Pair.Key), Marks);
	}
	return Out;
}
