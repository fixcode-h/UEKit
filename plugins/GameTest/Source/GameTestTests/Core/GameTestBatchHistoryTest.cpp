// Copyright Epic Games, Inc. All Rights Reserved.

#include "CQTest.h"

#include "Core/GameTestBatch.h"
#include "Core/GameTestHistory.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#if WITH_AUTOMATION_WORKER

namespace
{
	FGameTestReport MakeBatchReport(const FString& InRunId, bool bInSucceeded)
	{
		FGameTestReport Report;
		Report.RunId = InRunId;
		Report.Name = InRunId;
		Report.bSucceeded = bInSucceeded;
		if (!bInSucceeded)
		{
			FGameTestStepRecord Record;
			Record.Step.Index = 2;
			Record.Status = EGameTestStepStatus::Failed;
			Record.Message = TEXT("没找到按钮");
			Report.Steps.Add(Record);
		}
		return Report;
	}
}

TEST_CLASS_WITH_FLAGS(GameTestBatchTest, "GameTest.Batch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
{
	/** 一个接一个：失败的、没能开始的都不挡后面的，全部有结论才结束。 */
	TEST_METHOD(RunsEachScenarioAndFinishesWhenAllDone)
	{
		FGameTestBatch Batch;
		Batch.Start(TEXT("batch-1"), TEXT("tag:smoke"), { TEXT("a.json"), TEXT("b.json"), TEXT("c.json") });
		ASSERT_THAT(IsTrue(Batch.IsActive()));

		ASSERT_THAT(AreEqual(0, Batch.TakeNext()));
		// 起的那一下就跑完了（第一步失败）：还没记 runId 也要记到正在跑的那项上
		Batch.OnRunFinished(MakeBatchReport(TEXT("a-1"), false));
		Batch.MarkStarted(0, TEXT("a-1"), TEXT("a"));
		ASSERT_THAT(IsTrue(Batch.GetItem(0).Status == TEXT("failed")));
		ASSERT_THAT(AreEqual(3, Batch.GetItem(0).FailedStep));

		ASSERT_THAT(AreEqual(1, Batch.TakeNext()));
		Batch.MarkError(1, TEXT("解析失败"));

		ASSERT_THAT(AreEqual(2, Batch.TakeNext()));
		ASSERT_THAT(IsFalse(Batch.FinishIfDone(), TEXT("还有一项在跑，不能结束")));
		Batch.OnRunFinished(MakeBatchReport(TEXT("c-3"), true));

		ASSERT_THAT(AreEqual(INDEX_NONE, Batch.TakeNext()));
		ASSERT_THAT(IsTrue(Batch.FinishIfDone()));
		ASSERT_THAT(IsFalse(Batch.IsActive()));
		ASSERT_THAT(AreEqual(1, Batch.Count(TEXT("passed"))));
		ASSERT_THAT(AreEqual(1, Batch.Count(TEXT("error"))));
	}

	/** 按表跑（2.13.0）：每项带自己的行名和参数，批量结果里写出行名。 */
	TEST_METHOD(MatrixItemsCarryRowAndParams)
	{
		TArray<FGameTestBatchItem> Items;
		for (int32 Index = 0; Index < 2; ++Index)
		{
			FGameTestBatchItem Item;
			Item.Scenario = TEXT("shop/buy.json");
			Item.Row = FString::Printf(TEXT("item-%d"), Index);
			Item.Params = MakeShared<FJsonObject>();
			Item.Params->SetNumberField(TEXT("itemId"), 100 + Index);
			Items.Add(MoveTemp(Item));
		}
		FGameTestBatch Batch;
		Batch.StartItems(TEXT("batch-3"), TEXT("matrix:shop/buy.json"), MoveTemp(Items));
		ASSERT_THAT(IsTrue(Batch.IsActive()));
		ASSERT_THAT(AreEqual(0, Batch.TakeNext()));
		ASSERT_THAT(IsTrue(Batch.GetItem(0).Params.IsValid()));
		ASSERT_THAT(IsTrue(Batch.GetItem(1).Row == TEXT("item-1")));

		const TSharedPtr<FJsonObject> Json = Batch.ToJson();
		const TArray<TSharedPtr<FJsonValue>>* List = Json.IsValid() ? GameTestJson::TryGetArray(*Json, TEXT("items")) : nullptr;
		ASSERT_THAT(IsTrue(List != nullptr && List->Num() == 2));
		const TSharedPtr<FJsonObject> First = (*List)[0].IsValid() ? (*List)[0]->AsObject() : nullptr;
		FString Row;
		ASSERT_THAT(IsTrue(First.IsValid() && GameTestJson::TryGetString(*First, TEXT("row"), Row) && Row == TEXT("item-0")));
	}

	/** 批量里点停止（2.21.0）：正在跑的那项记「已停止」（aborted + cancelled），不算失败，也不写第几步失败。 */
	TEST_METHOD(CancelledRunIsNotCountedAsFailure)
	{
		FGameTestBatch Batch;
		Batch.Start(TEXT("batch-4"), TEXT("x"), { TEXT("a.json"), TEXT("b.json") });
		Batch.TakeNext();
		Batch.Cancel();
		FGameTestReport Report = MakeBatchReport(TEXT("a-1"), false);
		Report.Outcome = TEXT("aborted");
		Report.bCancelled = true;
		Report.AbortedReason = TEXT("测试被人为停止");
		Batch.OnRunFinished(Report);
		ASSERT_THAT(IsTrue(Batch.GetItem(0).Status == TEXT("aborted") && Batch.GetItem(0).bCancelled));
		ASSERT_THAT(AreEqual(0, Batch.GetItem(0).FailedStep));
		ASSERT_THAT(IsTrue(Batch.GetItem(0).Message == TEXT("测试被人为停止")));

		const TSharedPtr<FJsonObject> Json = Batch.ToJson();
		double Failed = -1.0;
		double Cancelled = 0.0;
		ASSERT_THAT(IsTrue(Json.IsValid() && GameTestJson::TryGetNumber(*Json, TEXT("failed"), Failed) && Failed == 0.0));
		ASSERT_THAT(IsTrue(GameTestJson::TryGetNumber(*Json, TEXT("cancelled"), Cancelled) && Cancelled == 1.0));
	}

	TEST_METHOD(CancelSkipsTheRest)
	{
		FGameTestBatch Batch;
		Batch.Start(TEXT("batch-2"), TEXT("x"), { TEXT("a.json"), TEXT("b.json") });
		Batch.TakeNext();
		Batch.Cancel();
		Batch.OnRunFinished(MakeBatchReport(TEXT("a-1"), false));
		ASSERT_THAT(IsFalse(Batch.IsActive()));
		ASSERT_THAT(IsTrue(Batch.GetItem(0).Status == TEXT("failed"), TEXT("正在跑的那项由执行器标失败")));
		ASSERT_THAT(IsTrue(Batch.GetItem(1).Status == TEXT("skipped")));
	}
};

TEST_CLASS_WITH_FLAGS(GameTestHistoryTest, "GameTest.History",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
{
	/** 最新在前、只留 Keep 次（2.13.0 起 30）；压缩串里 p 通过 f 失败。 */
	TEST_METHOD(AppendKeepsNewestKeep)
	{
		FJsonObject All;
		const int32 Last = GameTestHistory::Keep + 1;
		for (int32 Index = 0; Index <= Last; ++Index)
		{
			GameTestHistory::Append(All, TEXT("smoke/a.json"),
				GameTestHistory::MakeEntry(MakeBatchReport(FString::Printf(TEXT("a-%d"), Index), Index != Last), TEXT("Saved/GameTest/x")));
		}

		const TSharedPtr<FJsonObject> Scenarios = GameTestJson::TryGetObject(All, TEXT("scenarios"));
		const TArray<TSharedPtr<FJsonValue>>* List = Scenarios.IsValid() ? GameTestJson::TryGetArray(*Scenarios, TEXT("smoke/a.json")) : nullptr;
		ASSERT_THAT(IsTrue(List != nullptr && List->Num() == GameTestHistory::Keep));

		FString First;
		GameTestJson::TryGetString(*(*List)[0]->AsObject(), TEXT("runId"), First);
		ASSERT_THAT(IsTrue(First == FString::Printf(TEXT("a-%d"), Last), *First));

		FString Marks;
		GameTestJson::TryGetString(*GameTestHistory::Compact(All), TEXT("smoke/a.json"), Marks);
		const FString Expected = TEXT("f") + FString::ChrN(GameTestHistory::Keep - 1, TEXT('p'));
		ASSERT_THAT(IsTrue(Marks == Expected, *Marks));
	}

	/** 人为停止的那次（2.21.0）留一条记录，但历史条上不是 f，也不写第几步失败。 */
	TEST_METHOD(CancelledRunIsMarkedStopped)
	{
		FGameTestReport Report = MakeBatchReport(TEXT("a-1"), false);
		Report.Outcome = TEXT("aborted");
		Report.bCancelled = true;
		const TSharedPtr<FJsonObject> Entry = GameTestHistory::MakeEntry(Report, TEXT("Saved/GameTest/x"));
		bool bCancelled = false;
		ASSERT_THAT(IsTrue(Entry.IsValid() && GameTestJson::TryGetBool(*Entry, TEXT("cancelled"), bCancelled) && bCancelled));
		ASSERT_THAT(IsFalse(Entry->HasField(TEXT("failedStep"))));

		FJsonObject All;
		GameTestHistory::Append(All, TEXT("smoke/a.json"), Entry);
		FString Marks;
		GameTestJson::TryGetString(*GameTestHistory::Compact(All), TEXT("smoke/a.json"), Marks);
		ASSERT_THAT(IsTrue(Marks == TEXT("a"), *Marks));
	}
};

#endif
