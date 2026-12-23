// Copyright Epic Games, Inc. All Rights Reserved.

#include "CQTest.h"

#include "Core/Events/GameTestEventMatch.h"
#include "Core/Events/GameTestEventWatch.h"
#include "Core/Flow/GameTestScriptParser.h"
#include "Core/GameTestJson.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"

#include "Async/Async.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#if WITH_AUTOMATION_WORKER

namespace GameTestEventWatchTestLocal
{
	FGameTestValue StateChange(const TCHAR* InFrom, const TCHAR* InTo)
	{
		TMap<FString, FGameTestValue> Fields;
		Fields.Add(TEXT("from"), FGameTestValue::FromString(InFrom));
		Fields.Add(TEXT("to"), FGameTestValue::FromString(InTo));
		return FGameTestValue::FromMap(MoveTemp(Fields));
	}

	bool HasCode(const FGameTestDiagSink& InSink, const TCHAR* InCode)
	{
		for (const FGameTestDiag& Diag : InSink.GetAll())
		{
			if (Diag.Code == FName(InCode))
			{
				return true;
			}
		}
		return false;
	}

	FString DescribeDiags(const FGameTestDiagSink& InSink)
	{
		TArray<FString> Lines;
		for (const FGameTestDiag& Diag : InSink.GetAll())
		{
			Lines.Add(Diag.ToLine());
		}
		return FString::Join(Lines, TEXT("；"));
	}
}

TEST_CLASS_WITH_FLAGS(GameTestEventWatchTest, "GameTest.Events",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
{
	AFTER_EACH()
	{
		GameTestEventWatch::Reset();
		GameTestEventMatch::Reset();
	}

	/** 录像带按序号记、超过 keep 挤掉最早的并计 dropped；游标只往前走。 */
	TEST_METHOD(Tape_KeepsOrderDropsOldest)
	{
		using namespace GameTestEventWatchTestLocal;
		GameTestEventWatch::BeginRun(1.0);
		FGameTestEventWatchOptions Options;
		Options.Keep = 2;
		GameTestEventWatch::Open(TEXT("t"), Options);
		GameTestEventWatch::Note(TEXT("t"), TEXT("A"));
		GameTestEventWatch::Note(TEXT("t"), TEXT("B"));
		GameTestEventWatch::Note(TEXT("t"), TEXT("C"));
		TArray<FGameTestEventRecord> Records;
		ASSERT_THAT(IsTrue(GameTestEventWatch::Records(TEXT("t"), 0, Records)));
		ASSERT_THAT(AreEqual(2, Records.Num()));
		ASSERT_THAT(AreEqual(2, Records[0].N));
		ASSERT_THAT(AreEqual(FString(TEXT("C")), Records[1].Name));
		ASSERT_THAT(AreEqual(2, GameTestEventWatch::OldestN(TEXT("t"))));
		ASSERT_THAT(AreEqual(3, GameTestEventWatch::LastN(TEXT("t"))));
		GameTestEventWatch::SetCursor(TEXT("t"), 3);
		GameTestEventWatch::SetCursor(TEXT("t"), 1);
		ASSERT_THAT(AreEqual(3, GameTestEventWatch::GetCursor(TEXT("t"))));
		ASSERT_THAT(AreEqual(0, GameTestEventWatch::GetCursor(TEXT("t"), TEXT("guard:g1"))));
	}

	/** match 里用 @e.data 按数据找：等待开始前记下的也找得到。 */
	TEST_METHOD(Match_UsesEventData)
	{
		using namespace GameTestEventWatchTestLocal;
		GameTestEventWatch::BeginRun(1.0);
		GameTestEventWatch::Open(TEXT("clink"), FGameTestEventWatchOptions());
		GameTestEventWatch::Note(TEXT("clink"), TEXT("phase"), StateChange(TEXT("Idle"), TEXT("Opening")));
		GameTestEventWatch::Note(TEXT("clink"), TEXT("phase"), StateChange(TEXT("Opening"), TEXT("Raise")));
		FString Error;
		const TSharedPtr<FJsonObject> Step = GameTestJson::ParseObjectFromText(TEXT(R"({"name":"phase","match":"@e.data.to == 'Raise'"})"), Error);
		FGameTestEventMatcher Matcher;
		ASSERT_THAT(IsTrue(GameTestEventMatch::ParseObject(*Step, Matcher, Error), Error));
		FGameTestFlowContext Context;
		FGameTestEventRecord Found;
		ASSERT_THAT(IsTrue(GameTestEventMatch::FindFirst(TEXT("clink"), 0, Matcher, Context, Found)));
		ASSERT_THAT(AreEqual(2, Found.N));
		ASSERT_THAT(IsFalse(GameTestEventMatch::FindFirst(TEXT("clink"), 2, Matcher, Context, Found)));
	}

	/** 守护的消费者：判断成立只记下，Commit 后才移这个守护自己的游标。 */
	TEST_METHOD(Consumer_CommitsOnlyOnHandle)
	{
		GameTestEventWatch::BeginRun(1.0);
		GameTestEventWatch::Open(TEXT("t"), FGameTestEventWatchOptions());
		GameTestEventWatch::Note(TEXT("t"), TEXT("A"));
		GameTestEventMatch::NotePending(TEXT("guard:g1"), TEXT("t"), 1);
		ASSERT_THAT(AreEqual(0, GameTestEventWatch::GetCursor(TEXT("t"), TEXT("guard:g1"))));
		GameTestEventMatch::Commit(TEXT("guard:g1"));
		ASSERT_THAT(AreEqual(1, GameTestEventWatch::GetCursor(TEXT("t"), TEXT("guard:g1"))));
		ASSERT_THAT(AreEqual(0, GameTestEventWatch::GetCursor(TEXT("t"))));
	}

	/**
	 * 别的线程一直在写日志时反复挂上 / 摘掉日志监听（2.21.0）。以前是握着自己的锁去摘挂日志设备，
	 * 正好撞上另一个线程在写日志就互相等，编辑器永久无响应（这条用例在旧代码上会卡死，不是报失败）。
	 */
	TEST_METHOD(WatchLog_AttachDetachWhileOtherThreadLogs)
	{
		FGameTestLogPattern Pattern;
		Pattern.Name = TEXT("hit");
		Pattern.Has = TEXT("gametest-tap-probe");
		const TFuture<void> Writer = Async(EAsyncExecution::ThreadPool, []()
		{
			for (int32 Line = 0; Line < 400; ++Line)
			{
				UE_LOG(LogTemp, Log, TEXT("gametest-tap-probe %d"), Line);
			}
		});
		bool bAllWatched = true;
		for (int32 Round = 0; Round < 200; ++Round)
		{
			FString Error;
			GameTestEventWatch::BeginRun(1.0);
			GameTestEventWatch::Open(TEXT("tap"), FGameTestEventWatchOptions());
			bAllWatched &= GameTestEventWatch::WatchLog(TEXT("tap"), { Pattern }, Error);
			GameTestEventWatch::Reset();
		}
		Writer.Wait();
		ASSERT_THAT(IsTrue(bAllWatched));
		ASSERT_THAT(IsFalse(GameTestEventWatch::Has(TEXT("tap")), TEXT("Reset 之后监听要清掉")));

		// 摘掉再挂上照样收得到；摘掉以后打的行不会再记
		FString Error;
		GameTestEventWatch::BeginRun(1.0);
		GameTestEventWatch::Open(TEXT("tap"), FGameTestEventWatchOptions());
		ASSERT_THAT(IsTrue(GameTestEventWatch::WatchLog(TEXT("tap"), { Pattern }, Error), Error));
		UE_LOG(LogTemp, Log, TEXT("gametest-tap-probe again"));
		ASSERT_THAT(AreEqual(1, GameTestEventWatch::LastN(TEXT("tap"))));
		GameTestEventWatch::Reset();
		GameTestEventWatch::Open(TEXT("tap"), FGameTestEventWatchOptions());
		UE_LOG(LogTemp, Log, TEXT("gametest-tap-probe after reset"));
		ASSERT_THAT(AreEqual(0, GameTestEventWatch::LastN(TEXT("tap"))));
		GameTestEventWatch::Reset();
	}

	/** 写法检查：from 拼错、events.wait 什么都没写、count 没写比较都在加载时报。 */
	TEST_METHOD(Validate_EventSteps)
	{
		using namespace GameTestEventWatchTestLocal;
		FString Error;
		const TSharedPtr<FJsonObject> Json = GameTestJson::ParseObjectFromText(TEXT(R"({"kind":"gametest-scenario","schemaVersion":5,"name":"t","steps":[
			{"action":"events.watch","as":"e","track":["@luaMod.Game.State"],"keep":10},
			{"action":"events.wait","watch":"e","from":"begin"},
			{"action":"events.expect","watch":"e","count":{"name":"A"}}
		]})"), Error);
		FGameTestDiagSink Sink;
		FGameTestScriptParser Parser(FString(), Sink, FGameTestScriptOptions());
		Parser.ParseScript(Json, TEXT("events-test.json"));
		ASSERT_THAT(IsTrue(HasCode(Sink, TEXT("bad_type")), DescribeDiags(Sink)));
		ASSERT_THAT(IsFalse(HasCode(Sink, TEXT("unknown_field")), DescribeDiags(Sink)));
		ASSERT_THAT(IsFalse(HasCode(Sink, TEXT("var_undefined")), DescribeDiags(Sink)));
	}
};

#endif
