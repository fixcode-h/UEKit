// Copyright Epic Games, Inc. All Rights Reserved.

// 判断 `{"event": "evs", "name": "StateChanged", "match": "@e.data.to == 'Opening'"}`（2.15.0，X6）：
// 录像带里有没有还没处理过的、对得上的事件。守护的 on 就是它：when 换成事件，事件来了就做 do，
// 每条事件只触发一次（守护开始处理时按 `guard:<id>` 移游标）。写在 if / wait 里时看默认游标之后的（只看不移）。

#include "Core/Events/GameTestEventMatch.h"
#include "Core/Events/GameTestEventWatch.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Observe/Checks/GameTestCheck.h"
#include "Observe/Checks/GameTestCond.h"

namespace GameTestCheckEventDetail
{
	class FCheckEvent final : public IGameTestCheck
	{
	public:
		virtual FName GetKey() const override { return TEXT("event"); }
		virtual FString GetSummary() const override { return TEXT("录像带里有还没处理的这种事件（守护的 on 用它）"); }
		virtual bool Matches(const FJsonObject& InJson) const override { return InJson.HasField(TEXT("event")); }
		virtual bool UsesCompareKeys() const override { return false; }
		/** 事件不用稳住：它要么记下了要么没有，不会「闪一下」。 */
		virtual bool SettlesByDefault() const override { return false; }

		virtual const TArray<FString>& GetFields() const override
		{
			static const TArray<FString> Fields = { TEXT("event"), TEXT("name"), TEXT("match") };
			return Fields;
		}

		virtual void ValidateIn(const FJsonObject& InJson, const FGameTestExprScope& InScope, FGameTestDiagSink& InSink) const override
		{
			FString Watch;
			if (!InJson.TryGetStringField(TEXT("event"), Watch) || Watch.IsEmpty())
			{
				InSink.Error(TEXT("bad_type"), TEXT("event 写录像带的名字（events.watch 的 as）"));
				return;
			}
			FGameTestEventMatcher Matcher;
			FString Error;
			if (!GameTestEventMatch::ParseObject(InJson, Matcher, Error))
			{
				InSink.Error(TEXT("bad_type"), Error);
				return;
			}
			if (InJson.HasField(TEXT("match")))
			{
				FGameTestDiagSink::FScope Match(InSink, TEXT("match"));
				GameTestCond::Validate(InJson.TryGetField(TEXT("match")), InScope, InSink);
			}
		}

		virtual void Evaluate(const FJsonObject& InJson, FGameTestFlowContext& InContext, FGameTestCheckResult& OutResult) const override
		{
			FString Watch;
			InJson.TryGetStringField(TEXT("event"), Watch);
			if (!GameTestEventWatch::Has(Watch))
			{
				OutResult.Unresolved = FString::Printf(TEXT("没有叫 %s 的录像带（先 events.watch as=%s）"), *Watch, *Watch);
				OutResult.Say = OutResult.Unresolved;
				return;
			}
			FGameTestEventMatcher Matcher;
			FString Error;
			if (!GameTestEventMatch::ParseObject(InJson, Matcher, Error))
			{
				OutResult.Unresolved = Error;
				OutResult.Say = Error;
				return;
			}
			const FString Consumer = GameTestEventMatch::CurrentConsumer();
			const int32 From = GameTestEventWatch::GetCursor(Watch, Consumer);
			FGameTestEventRecord Found;
			if (!GameTestEventMatch::FindFirst(Watch, From, Matcher, InContext, Found))
			{
				OutResult.bHolds = false;
				OutResult.Actual = FGameTestValue::FromNumber(GameTestEventWatch::LastN(Watch) - From);
				OutResult.Say = FString::Printf(TEXT("%s 里 #%d 之后还没有 %s"), *Watch, From, *Matcher.Describe());
				return;
			}
			if (!Consumer.IsEmpty())
			{
				GameTestEventMatch::NotePending(Consumer, Watch, Found.N);
			}
			OutResult.bHolds = true;
			OutResult.Actual = GameTestEventMatch::ToValue(Found);
			OutResult.Say = FString::Printf(TEXT("#%d %s"), Found.N, *Found.Name);
		}

		virtual FString Describe(const FJsonObject& InJson) const override
		{
			FString Watch;
			InJson.TryGetStringField(TEXT("event"), Watch);
			FGameTestEventMatcher Matcher;
			FString Error;
			GameTestEventMatch::ParseObject(InJson, Matcher, Error);
			return FString::Printf(TEXT("%s 来了 %s"), *Watch, *Matcher.Describe());
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterCheckEvent()
	{
		GameTestChecks::Get().Register(MakeShared<GameTestCheckEventDetail::FCheckEvent>());
	}
}
