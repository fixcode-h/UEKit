// Copyright Epic Games, Inc. All Rights Reserved.

// events.wait / events.expect（2.15.0，X1）：从录像带里按游标找事件。
// 状态类测试的根本问题是「等待开始前状态已经变过了」：wait 只看现在，2 秒的 Opening 夹在两次检查之间就漏了。
// 这两个动作看的是录像带——从挂监听那一刻起记下的每一条——所以等待开始前发生的也算数（earlyMs 写早了多少）。

#include "Core/Events/GameTestEventContract.h"
#include "Core/Events/GameTestEventMatch.h"
#include "Core/Events/GameTestEventWatch.h"
#include "Core/GameTestClock.h"
#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestRunner.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Observe/Checks/GameTestCheck.h"
#include "Observe/Checks/GameTestCond.h"

namespace GameTestEventsWaitDetail
{
	/** 进度和失败信息里列最近几条。 */
	constexpr int32 GEventRecentInProgress = 6;

	EGameTestStepStatus Fail(FGameTestStepContext& InContext, const TCHAR* InCode, const FString& InMessage)
	{
		InContext.Message = InMessage;
		InContext.Payload->SetStringField(TEXT("code"), InCode);
		return GameTestHandlers::StepFailed;
	}

	/** watch 字段 → 已有的录像带名；没有时写好「先 events.watch」的报错。 */
	bool ReadWatch(FGameTestStepContext& InContext, const TCHAR* InAction, FString& OutWatch)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		if (!Params.TryGetStringField(TEXT("watch"), OutWatch) || OutWatch.IsEmpty())
		{
			Fail(InContext, TEXT("bad_type"), FString::Printf(TEXT("%s 要写 watch（events.watch 的 as）"), InAction));
			return false;
		}
		if (!GameTestEventWatch::Has(OutWatch))
		{
			const TArray<FString> Names = GameTestEventWatch::Names();
			Fail(InContext, TEXT("event_watch_missing"), FString::Printf(TEXT("没有叫 %s 的录像带：先在要等的事情发生之前 events.watch as=%s（挂得越早越不会漏）%s"),
				*OutWatch, *OutWatch, Names.Num() > 0 ? *FString::Printf(TEXT("；现有：%s"), *FString::Join(Names, TEXT("、"))) : TEXT("")));
			return false;
		}
		return true;
	}

	/**
	 * from → 从哪条之后找（序号）。
	 * cursor（默认）：上次 events.wait 处理到的之后；start：整卷；now：只看从现在起的；step:<id>：那一步开始以后的。
	 */
	bool ResolveFrom(const FString& InWatch, const FString& InFrom, const FString& InConsumer, int32& OutFromN, FString& OutError)
	{
		if (InFrom.IsEmpty() || InFrom == TEXT("cursor"))
		{
			OutFromN = GameTestEventWatch::GetCursor(InWatch, InConsumer);
			return true;
		}
		if (InFrom == TEXT("start"))
		{
			OutFromN = 0;
			return true;
		}
		if (InFrom == TEXT("now"))
		{
			OutFromN = GameTestEventWatch::LastN(InWatch);
			return true;
		}
		if (InFrom.StartsWith(TEXT("step:")))
		{
			const FString Step = InFrom.Mid(5);
			double StartedAt = 0.0;
			if (!GameTestEventWatch::StepStartedAt(Step, StartedAt))
			{
				OutError = FString::Printf(TEXT("from: step:%s——这一步还没跑过（写步骤的 id；没写 id 的步骤按路径，如 steps.3）"), *Step);
				return false;
			}
			TArray<FGameTestEventRecord> Records;
			GameTestEventWatch::Records(InWatch, 0, Records);
			OutFromN = GameTestEventWatch::LastN(InWatch);
			for (const FGameTestEventRecord& Record : Records)
			{
				if (Record.At >= StartedAt)
				{
					OutFromN = Record.N - 1;
					break;
				}
			}
			return true;
		}
		OutError = FString::Printf(TEXT("from 只能是 cursor（默认）、start、now、step:<步骤 id>，写的是 %s"), *InFrom);
		return false;
	}

	/** 要找的：seq（按顺序的几件事），否则步骤上平铺的 name / match。 */
	bool ReadMatchers(const FJsonObject& InParams, TArray<FGameTestEventMatcher>& OutMatchers, FString& OutError)
	{
		if (InParams.HasField(TEXT("seq")))
		{
			if (InParams.HasField(TEXT("name")) || InParams.HasField(TEXT("match")))
			{
				OutError = TEXT("写了 seq 就不要再写 name / match（条件写进 seq 的每一项）");
				return false;
			}
			if (!GameTestEventMatch::ParseList(InParams.TryGetField(TEXT("seq")), OutMatchers, OutError))
			{
				OutError = TEXT("seq：") + OutError;
				return false;
			}
			return true;
		}
		FGameTestEventMatcher One;
		if (!GameTestEventMatch::ParseObject(InParams, One, OutError))
		{
			return false;
		}
		if (One.IsEmpty())
		{
			OutError = TEXT("写要等的事件：name（事件名）、match（对这条事件的条件，@e.data.<字段>），或 seq（按顺序发生的几件事）");
			return false;
		}
		OutMatchers.Add(MoveTemp(One));
		return true;
	}

	/** 契约里没有的事件名：直接失败（不然要干等到超时）。 */
	bool CheckContract(FGameTestStepContext& InContext, const FString& InWatch, const TArray<FGameTestEventMatcher>& InMatchers)
	{
		FGameTestEventWatchOptions Options;
		if (!GameTestEventWatch::GetOptions(InWatch, Options) || Options.Contract.IsEmpty() || InContext.Flow == nullptr)
		{
			return true;
		}
		TSharedPtr<FJsonObject> Events;
		FString Error;
		if (!GameTestEventContract::Find(InContext.Flow->ScenarioRoot, Options.Contract, Events, Error))
		{
			return true;
		}
		const TArray<FString> Known = GameTestEventContract::EventNames(Events);
		for (const FGameTestEventMatcher& Matcher : InMatchers)
		{
			for (const FString& Name : Matcher.Names)
			{
				if (!Known.Contains(Name))
				{
					Fail(InContext, TEXT("event_unknown"), FString::Printf(TEXT("事件契约 %s 里没有 %s（有：%s）：名字写错了，或先在 _events.json 里加上"),
						*Options.Contract, *Name, *FString::Join(Known, TEXT("、"))));
					return false;
				}
			}
		}
		return true;
	}

	FString RecentNames(const TArray<FGameTestEventRecord>& InRecords)
	{
		TArray<FString> Names;
		for (int32 Index = FMath::Max(0, InRecords.Num() - GEventRecentInProgress); Index < InRecords.Num(); ++Index)
		{
			Names.Add(FString::Printf(TEXT("#%d %s"), InRecords[Index].N, *InRecords[Index].Name));
		}
		return Names.Num() > 0 ? FString::Join(Names, TEXT("、")) : FString(TEXT("还没有事件"));
	}

	/** events.wait 跨帧的状态。 */
	struct FWaitState
	{
		FString Watch;
		TArray<FGameTestEventMatcher> Matchers;
		int32 FromN = 0;
		int32 ScannedN = 0;
		int32 Next = 0;
		TArray<FGameTestEventRecord> Matched;
		double StepStart = 0.0;
		bool bConsume = true;
		FString SaveAs;
		FString LastWhy;
	};

	/** 看一遍新来的：返回 true = 全部等到了。 */
	bool Scan(FWaitState& InState, FGameTestFlowContext& InContext)
	{
		TArray<FGameTestEventRecord> Records;
		GameTestEventWatch::Records(InState.Watch, InState.ScannedN, Records);
		for (const FGameTestEventRecord& Record : Records)
		{
			InState.ScannedN = Record.N;
			FString Why;
			if (GameTestEventMatch::Matches(Record, InState.Matchers[InState.Next], InContext, &Why))
			{
				InState.Matched.Add(Record);
				if (++InState.Next >= InState.Matchers.Num())
				{
					return true;
				}
			}
			else if (!Why.IsEmpty())
			{
				InState.LastWhy = Why;
			}
		}
		return false;
	}

	/** 等到了：游标、saveAs、回包；返回给人看的一句。跨帧时步骤上下文已经不在了，只碰 payload 和脚本上下文。 */
	FString Finish(FWaitState& InState, const TSharedPtr<FJsonObject>& InPayload, FGameTestFlowContext* InFlow)
	{
		const FGameTestEventRecord& Last = InState.Matched.Last();
		if (InState.bConsume)
		{
			GameTestEventWatch::SetCursor(InState.Watch, Last.N);
		}
		TArray<TSharedPtr<FJsonValue>> Items;
		TArray<FGameTestValue> Values;
		for (const FGameTestEventRecord& Record : InState.Matched)
		{
			Items.Add(MakeShared<FJsonValueObject>(GameTestEventWatch::RecordToJson(Record)));
			Values.Add(GameTestEventMatch::ToValue(Record));
		}
		if (InState.Matchers.Num() == 1)
		{
			InPayload->SetObjectField(TEXT("matched"), GameTestEventWatch::RecordToJson(Last));
		}
		else
		{
			InPayload->SetArrayField(TEXT("matched"), Items);
		}
		const FGameTestEventRecord& First = InState.Matched[0];
		const double EarlyMs = FMath::RoundToDouble((InState.StepStart - First.At) * 1000.0);
		if (EarlyMs > 0.0)
		{
			// 等待开始前就发生了：轮询式的 wait 在这里会漏，录像带接住了
			InPayload->SetNumberField(TEXT("earlyMs"), EarlyMs);
		}
		if (!InState.SaveAs.IsEmpty() && InFlow != nullptr)
		{
			InFlow->SetVar(InState.SaveAs, InState.Matchers.Num() == 1 ? Values.Last() : FGameTestValue::FromArray(MoveTemp(Values)));
		}
		TArray<FString> Names;
		for (const FGameTestEventRecord& Record : InState.Matched)
		{
			Names.Add(FString::Printf(TEXT("#%d %s"), Record.N, *Record.Name));
		}
		return EarlyMs > 0.0
			? FString::Printf(TEXT("等到 %s（第一条比这一步开始早 %.0f 毫秒就发生了，录像带接住了）"), *FString::Join(Names, TEXT(" → ")), EarlyMs)
			: FString::Printf(TEXT("等到 %s"), *FString::Join(Names, TEXT(" → ")));
	}

	/**
	 * 找 InFromN 及以前（这次不看的那一段）里有没有对得上的：有就是「from 定晚了 / 被别的 wait 吃掉了」，
	 * 记进 payload.missedBefore，失败分诊（missed_transient）按它说怎么改。
	 */
	void NoteMissedBefore(const FWaitState& InState, FGameTestStepContext& InContext)
	{
		if (InState.FromN <= 0 || InContext.Flow == nullptr)
		{
			return;
		}
		TArray<FGameTestEventRecord> Records;
		GameTestEventWatch::Records(InState.Watch, 0, Records);
		for (int32 Index = Records.Num() - 1; Index >= 0; --Index)
		{
			const FGameTestEventRecord& Record = Records[Index];
			if (Record.N > InState.FromN)
			{
				continue;
			}
			if (GameTestEventMatch::Matches(Record, InState.Matchers[0], *InContext.Flow))
			{
				const TSharedRef<FJsonObject> Missed = GameTestEventWatch::RecordToJson(Record);
				Missed->SetNumberField(TEXT("fromN"), InState.FromN);
				InContext.Payload->SetObjectField(TEXT("missedBefore"), Missed);
				return;
			}
		}
	}
}

namespace GameTestHandlers
{
	EGameTestStepStatus HandleEventsWait(FGameTestStepContext& InContext)
	{
		namespace Detail = GameTestEventsWaitDetail;
		if (InContext.Flow == nullptr)
		{
			return Detail::Fail(InContext, TEXT("unresolved"), TEXT("events.wait 只能在脚本里用（要脚本上下文求值）"));
		}
		const FJsonObject& Params = *InContext.Step->Params;
		const TSharedRef<Detail::FWaitState> State = MakeShared<Detail::FWaitState>();
		if (!Detail::ReadWatch(InContext, TEXT("events.wait"), State->Watch))
		{
			return StepFailed;
		}
		FString Error;
		if (!Detail::ReadMatchers(Params, State->Matchers, Error))
		{
			return Detail::Fail(InContext, TEXT("bad_type"), Error);
		}
		if (!Detail::CheckContract(InContext, State->Watch, State->Matchers))
		{
			return StepFailed;
		}
		FString From;
		Params.TryGetStringField(TEXT("from"), From);
		if (!Detail::ResolveFrom(State->Watch, From, FString(), State->FromN, Error))
		{
			return Detail::Fail(InContext, TEXT("bad_type"), Error);
		}
		Params.TryGetBoolField(TEXT("consume"), State->bConsume);
		Params.TryGetStringField(TEXT("saveAs"), State->SaveAs);
		State->ScannedN = State->FromN;
		State->StepStart = GameTestClock::Now();
		FGameTestFlowContext* Flow = InContext.Flow;
		Flow->World = InContext.World != nullptr ? InContext.World : Flow->World;

		const int32 Oldest = GameTestEventWatch::OldestN(State->Watch);
		InContext.Payload->SetStringField(TEXT("from"), From.IsEmpty() ? FString(TEXT("cursor")) : From);
		InContext.Payload->SetNumberField(TEXT("fromN"), State->FromN);
		if (State->FromN + 1 < Oldest)
		{
			// 要看的那一段已经被挤掉了（录像带满了）：照样往下找，但回包里写出来
			InContext.Payload->SetNumberField(TEXT("lost"), Oldest - State->FromN - 1);
		}
		Detail::NoteMissedBefore(*State, InContext);
		if (Detail::Scan(*State, *Flow))
		{
			InContext.Message = Detail::Finish(*State, InContext.Payload, Flow);
			return StepSucceeded;
		}

		InContext.PendingProgress = MakeShared<FString>();
		const TSharedPtr<FString> Progress = InContext.PendingProgress;
		const TSharedPtr<FJsonObject> Payload = InContext.Payload;
		InContext.PendingPredicate = [State, Flow, Progress, Payload](double InNow)
		{
			if (Detail::Scan(*State, *Flow))
			{
				Detail::Finish(*State, Payload, Flow);
				return true;
			}
			TArray<FGameTestEventRecord> Seen;
			GameTestEventWatch::Records(State->Watch, State->FromN, Seen);
			*Progress = FString::Printf(TEXT("在等 %s（第 %d/%d 件，#%d 之后看了 %d 条：%s）%s"),
				*State->Matchers[State->Next].Describe(), State->Next + 1, State->Matchers.Num(), State->FromN, Seen.Num(),
				*Detail::RecentNames(Seen), State->LastWhy.IsEmpty() ? TEXT("") : *FString::Printf(TEXT("；最近一条没对上：%s"), *State->LastWhy));
			Payload->SetNumberField(TEXT("seen"), Seen.Num());
			return false;
		};
		InContext.Message = FString::Printf(TEXT("等事件 %s"), *State->Matchers[0].Describe());
		return StepPending;
	}

	EGameTestStepStatus HandleEventsExpect(FGameTestStepContext& InContext)
	{
		namespace Detail = GameTestEventsWaitDetail;
		if (InContext.Flow == nullptr)
		{
			return Detail::Fail(InContext, TEXT("unresolved"), TEXT("events.expect 只能在脚本里用（要脚本上下文求值）"));
		}
		FGameTestFlowContext& Flow = *InContext.Flow;
		Flow.World = InContext.World != nullptr ? InContext.World : Flow.World;
		const FJsonObject& Params = *InContext.Step->Params;
		FString Watch;
		if (!Detail::ReadWatch(InContext, TEXT("events.expect"), Watch))
		{
			return StepFailed;
		}
		if (!Params.HasField(TEXT("seq")) && !Params.HasField(TEXT("none")) && !Params.HasField(TEXT("count")))
		{
			return Detail::Fail(InContext, TEXT("bad_type"), TEXT("events.expect 写 seq（按顺序发生过）、none（没发生过）、count（发生了几次）中的至少一个"));
		}
		// 断言看整卷（from 默认 start）：「这一段里发生过什么」，不是「接下来」
		FString From = TEXT("start");
		Params.TryGetStringField(TEXT("from"), From);
		int32 FromN = 0;
		FString Error;
		if (!Detail::ResolveFrom(Watch, From, FString(), FromN, Error))
		{
			return Detail::Fail(InContext, TEXT("bad_type"), Error);
		}
		TArray<FGameTestEventRecord> Records;
		GameTestEventWatch::Records(Watch, FromN, Records);
		InContext.Payload->SetNumberField(TEXT("seen"), Records.Num());
		InContext.Payload->SetStringField(TEXT("from"), From);
		TArray<FString> Said;

		if (Params.HasField(TEXT("seq")))
		{
			TArray<FGameTestEventMatcher> Seq;
			if (!GameTestEventMatch::ParseList(Params.TryGetField(TEXT("seq")), Seq, Error))
			{
				return Detail::Fail(InContext, TEXT("bad_type"), TEXT("seq：") + Error);
			}
			if (!Detail::CheckContract(InContext, Watch, Seq))
			{
				return StepFailed;
			}
			int32 Next = 0;
			TArray<TSharedPtr<FJsonValue>> Matched;
			for (const FGameTestEventRecord& Record : Records)
			{
				if (Next < Seq.Num() && GameTestEventMatch::Matches(Record, Seq[Next], Flow))
				{
					Matched.Add(MakeShared<FJsonValueObject>(GameTestEventWatch::RecordToJson(Record)));
					++Next;
				}
			}
			InContext.Payload->SetArrayField(TEXT("matched"), Matched);
			if (Next < Seq.Num())
			{
				return Detail::Fail(InContext, TEXT("event_seq"), FString::Printf(TEXT("顺序对不上：前 %d 件按顺序发生了，第 %d 件 %s 没在后面出现（%s 之后共 %d 条：%s）"),
					Next, Next + 1, *Seq[Next].Describe(), From == TEXT("start") ? TEXT("整卷") : *From, Records.Num(), *Detail::RecentNames(Records)));
			}
			Said.Add(FString::Printf(TEXT("按顺序发生了 %d 件"), Seq.Num()));
		}

		if (Params.HasField(TEXT("none")))
		{
			TArray<FGameTestEventMatcher> None;
			if (!GameTestEventMatch::ParseList(Params.TryGetField(TEXT("none")), None, Error))
			{
				return Detail::Fail(InContext, TEXT("bad_type"), TEXT("none：") + Error);
			}
			if (!Detail::CheckContract(InContext, Watch, None))
			{
				return StepFailed;
			}
			for (const FGameTestEventRecord& Record : Records)
			{
				for (const FGameTestEventMatcher& Matcher : None)
				{
					if (GameTestEventMatch::Matches(Record, Matcher, Flow))
					{
						InContext.Payload->SetObjectField(TEXT("violated"), GameTestEventWatch::RecordToJson(Record));
						return Detail::Fail(InContext, TEXT("event_none"), FString::Printf(TEXT("不该发生的 %s 发生了：#%d %s"), *Matcher.Describe(), Record.N, *Record.Name));
					}
				}
			}
			Said.Add(TEXT("不该发生的都没发生"));
		}

		const TSharedPtr<FJsonObject>* Count = nullptr;
		if (Params.TryGetObjectField(TEXT("count"), Count) && Count != nullptr && Count->IsValid())
		{
			FGameTestEventMatcher Matcher;
			if (!GameTestEventMatch::ParseObject(**Count, Matcher, Error))
			{
				return Detail::Fail(InContext, TEXT("bad_type"), TEXT("count：") + Error);
			}
			if (!GameTestCompare::HasAny(**Count))
			{
				return Detail::Fail(InContext, TEXT("bad_type"), TEXT("count 要写比较：{name, equals: 1} / {name, gte: 2} / {name, between: [1, 3]}"));
			}
			int32 Hits = 0;
			for (const FGameTestEventRecord& Record : Records)
			{
				Hits += GameTestEventMatch::Matches(Record, Matcher, Flow) ? 1 : 0;
			}
			InContext.Payload->SetNumberField(TEXT("count"), Hits);
			FString Say;
			const bool bOk = GameTestCompare::Evaluate(**Count, FGameTestValue::FromNumber(Hits), [&Flow](const TSharedPtr<FJsonValue>& InValue)
			{
				return GameTestCond::ResolveExpected(InValue, Flow);
			}, Say);
			if (!bOk)
			{
				return Detail::Fail(InContext, TEXT("event_count"), FString::Printf(TEXT("%s 发生了 %d 次：%s"), *Matcher.Describe(), Hits, *Say));
			}
			Said.Add(FString::Printf(TEXT("%s 发生了 %d 次"), *Matcher.Describe(), Hits));
		}
		else if (Params.HasField(TEXT("count")))
		{
			return Detail::Fail(InContext, TEXT("bad_type"), TEXT("count 要写成对象：{name, match?, equals / gte / lte …}"));
		}
		InContext.Message = FString::Join(Said, TEXT("；"));
		return StepSucceeded;
	}
}
