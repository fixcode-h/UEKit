// Copyright Epic Games, Inc. All Rights Reserved.

#include "CQTest.h"

#include "Core/Events/GameTestEventMatch.h"
#include "Core/Events/GameTestEventWatch.h"
#include "Core/Flow/GameTestScriptParser.h"
#include "Core/GameTestJson.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"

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
