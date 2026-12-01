// Copyright Epic Games, Inc. All Rights Reserved.

// events.watch（2.10.0，2.15.0 起是录像带）：挂上事件监听，之后用 events.wait / events.expect / @events.<as> 找。
// 这里还有 `@events`、`@e` 两个取值来源和跟着 run 走的观察者（每帧推事件来源、run 结束写文件进报告）。

#include "Core/Events/GameTestEventContract.h"
#include "Core/Events/GameTestEventMatch.h"
#include "Core/Events/GameTestEventWatch.h"
#include "Core/Events/Sources/GameTestEventSource.h"
#include "Core/Flow/GameTestFlow.h"
#include "Core/GameTestClock.h"
#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunner.h"
#include "Core/GameTestTypes.h"
#include "Core/Run/GameTestRunObserver.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Observe/Sources/GameTestValueSource.h"
#include "Operate/Obj/GameTestObjActions.h"

namespace GameTestEventsDetail
{
	TArray<FString> Strings(const FJsonObject& InParams, const TCHAR* InField)
	{
		TArray<FString> Out;
		FString One;
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (InParams.TryGetArrayField(InField, List) && List != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Item : *List)
			{
				FString Text;
				if (Item.IsValid() && Item->TryGetString(Text) && !Text.IsEmpty())
				{
					Out.Add(Text);
				}
			}
		}
		else if (InParams.TryGetStringField(InField, One) && !One.IsEmpty())
		{
			Out.Add(One);
		}
		return Out;
	}

	/** `log`：字符串、字符串数组，或 {has, name, fields, regex, names} 的数组（可混写）。 */
	bool ParseLog(const TSharedPtr<FJsonValue>& InJson, TArray<FGameTestLogPattern>& OutPatterns, FString& OutError)
	{
		if (!InJson.IsValid())
		{
			return true;
		}
		TArray<TSharedPtr<FJsonValue>> Items;
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (InJson->TryGetArray(List) && List != nullptr)
		{
			Items = *List;
		}
		else
		{
			Items.Add(InJson);
		}
		for (const TSharedPtr<FJsonValue>& Item : Items)
		{
			FGameTestLogPattern Pattern;
			FString Text;
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (Item.IsValid() && Item->TryGetString(Text))
			{
				Pattern.Has = Text;
			}
			else if (Item.IsValid() && Item->TryGetObject(Object) && Object != nullptr && Object->IsValid())
			{
				for (const auto& Pair : (*Object)->Values)
				{
					if (Pair.Key != TEXT("has") && Pair.Key != TEXT("name") && Pair.Key != TEXT("fields") && Pair.Key != TEXT("regex") && Pair.Key != TEXT("names"))
					{
						OutError = FString::Printf(TEXT("log 的项只认 has、name、fields、regex、names，多写了 %s"), *Pair.Key);
						return false;
					}
				}
				(*Object)->TryGetStringField(TEXT("has"), Pattern.Has);
				(*Object)->TryGetStringField(TEXT("name"), Pattern.Name);
				(*Object)->TryGetStringField(TEXT("fields"), Pattern.Fields);
				(*Object)->TryGetStringField(TEXT("regex"), Pattern.Regex);
				Pattern.Names = Strings(**Object, TEXT("names"));
			}
			else
			{
				OutError = TEXT("log 写成日志里包含的文字，或 {has, name, fields: \"kv\"}");
				return false;
			}
			OutPatterns.Add(MoveTemp(Pattern));
		}
		return true;
	}

	/** @events.<名字>：events.watch 记下的事件。 */
	class FEventsSource final : public IGameTestValueSource
	{
	public:
		virtual FName GetKey() const override { return TEXT("events"); }
		virtual FString GetSummary() const override { return TEXT("events.watch 记下的事件（count、seq、counts、last、lastData、cursor、dropped、items）"); }
		virtual FString GetSyntax() const override { return TEXT("@events.<as>.count / .seq / .counts.<事件名> / .last / .lastData.<字段>（如 \"Ready\" in @events.evs.seq）"); }

		virtual FGameTestValue Resolve(const FString& InSelector, TArrayView<const FGameTestPathSegment> InRest, int32& OutConsumed, FGameTestFlowContext& InContext) const override
		{
			OutConsumed = 0;
			if (InRest.Num() == 0 || InRest[0].Kind != FGameTestPathSegment::EKind::Member)
			{
				return FGameTestValue::Unresolved(TEXT("写 @events.<events.watch 的 as>"), TEXT("expr_syntax"));
			}
			FGameTestValue Value;
			if (!GameTestEventWatch::Read(InRest[0].Name, Value))
			{
				const TArray<FString> Names = GameTestEventWatch::Names();
				return FGameTestValue::Unresolved(FString::Printf(TEXT("没有叫 %s 的事件监听（先 events.watch as=%s%s）"), *InRest[0].Name, *InRest[0].Name,
					Names.Num() > 0 ? *FString::Printf(TEXT("；现有：%s"), *FString::Join(Names, TEXT("、"))) : TEXT("")), TEXT("path_missing"));
			}
			OutConsumed = 1;
			return Value;
		}
	};

	/** @e：正在比对的那条事件（events.wait / events.expect 的 match、守护的 event 判断里）。 */
	class FCurrentEventSource final : public IGameTestValueSource
	{
	public:
		virtual FName GetKey() const override { return TEXT("e"); }
		virtual FString GetSummary() const override { return TEXT("正在比对的那条事件（只在事件的 match 里有）：n、name、atMs、frame、step、data"); }
		virtual FString GetSyntax() const override { return TEXT("@e.name / @e.data.<字段>（如 match: \"@e.data.to == 'Opening'\"）"); }

		virtual FGameTestValue Resolve(const FString& InSelector, TArrayView<const FGameTestPathSegment> InRest, int32& OutConsumed, FGameTestFlowContext& InContext) const override
		{
			OutConsumed = 0;
			const FGameTestEventRecord* Record = GameTestEventMatch::Current();
			if (Record == nullptr)
			{
				return FGameTestValue::Unresolved(TEXT("@e 只能写在事件的 match 里（events.wait、events.expect、守护的 on / event 判断）"), TEXT("path_missing"));
			}
			return GameTestEventMatch::ToValue(*Record);
		}
	};

	/** 跟着 run 走：开始时清录像带，每帧推事件来源，结束时写文件、摘要进报告。 */
	class FEventsObserver final : public IGameTestRunObserver
	{
	public:
		virtual FName GetKey() const override { return TEXT("events"); }

		virtual void OnRunBegin(const FGameTestRunRequest& InRequest, const FGameTestRunner& InRunner) override
		{
			GameTestEventWatch::BeginRun(GameTestClock::Now());
			GameTestEventMatch::Reset();
		}

		virtual void OnFrame(const FGameTestRunner& InRunner, double InNowSeconds) override
		{
			FGameTestFlow* Flow = InRunner.GetFlow();
			if (Flow == nullptr || GameTestEventWatch::Names().Num() == 0)
			{
				return;
			}
			GameTestEventSources::TickAll(Flow->GetContext(), InNowSeconds);
		}

		virtual void OnRunEnd(FGameTestReport& InOutReport) override
		{
			// 先停来源（luaFn 最后取一次缓冲）再写文件：run 末尾那几条也要进录像带
			GameTestEventSources::UnbindAll();
			InOutReport.Events = GameTestEventWatch::FlushToFiles();
			GameTestEventMatch::Reset();
		}
	};
}

namespace GameTestHandlers
{
	EGameTestStepStatus HandleEventsWatch(FGameTestStepContext& InContext)
	{
		namespace Detail = GameTestEventsDetail;
		const FJsonObject& Params = *InContext.Step->Params;
		FString As;
		Params.TryGetStringField(TEXT("as"), As);
		if (As.IsEmpty())
		{
			InContext.Message = TEXT("events.watch 要写 as（之后用 events.wait watch=<as>、@events.<as> 读）");
			return StepFailed;
		}
		const TArray<FString> Events = Detail::Strings(Params, TEXT("events"));
		const bool bDelegates = Events.Num() > 0 && Params.HasField(TEXT("obj"));
		TArray<FGameTestLogPattern> Log;
		FString Error;
		if (!Detail::ParseLog(Params.TryGetField(TEXT("log")), Log, Error))
		{
			InContext.Message = Error;
			return StepFailed;
		}
		TArray<TSharedRef<IGameTestEventSource>> Sources;
		for (const TSharedRef<IGameTestEventSource>& Source : GameTestEventSources::Get().GetAll())
		{
			if (Params.HasField(Source->GetKey().ToString()))
			{
				Sources.Add(Source);
			}
		}
		if (!bDelegates && Log.Num() == 0 && Sources.Num() == 0)
		{
			InContext.Message = TEXT("events.watch 至少写一种来源：obj + events（对象上的委托名）、log（日志里包含的文字）、track（每帧盯的值）、luaFn（Lua 函数）");
			return StepFailed;
		}

		FGameTestEventWatchOptions Options;
		Options.RunDir = InContext.OutputDir;
		double Keep = 0.0;
		if (Params.TryGetNumberField(TEXT("keep"), Keep))
		{
			if (Keep < 1.0 || Keep > 5000.0)
			{
				InContext.Message = FString::Printf(TEXT("keep 要在 1–5000 之间（最多留几条），写的是 %.0f"), Keep);
				return StepFailed;
			}
			Options.Keep = static_cast<int32>(Keep);
		}
		Params.TryGetStringField(TEXT("contract"), Options.Contract);
		if (!Options.Contract.IsEmpty())
		{
			TSharedPtr<FJsonObject> ContractEvents;
			const FString Root = InContext.Flow != nullptr ? InContext.Flow->ScenarioRoot : FString();
			if (!GameTestEventContract::Find(Root, Options.Contract, ContractEvents, Error))
			{
				InContext.Message = Error;
				InContext.Payload->SetStringField(TEXT("code"), TEXT("event_contract"));
				return StepFailed;
			}
		}
		GameTestEventWatch::Open(As, Options);
		InContext.Payload->SetStringField(TEXT("as"), As);

		TArray<FString> Said;
		if (Log.Num() > 0)
		{
			if (!GameTestEventWatch::WatchLog(As, Log, Error))
			{
				InContext.Message = Error;
				return StepFailed;
			}
			TArray<FString> Texts;
			for (const FGameTestLogPattern& Pattern : Log)
			{
				Texts.Add(Pattern.Fields.IsEmpty() ? Pattern.Has : FString::Printf(TEXT("%s（按 %s 拆字段）"), *Pattern.Has, *Pattern.Fields));
			}
			Said.Add(FString::Printf(TEXT("日志 %s"), *FString::Join(Texts, TEXT("、"))));
		}
		for (const TSharedRef<IGameTestEventSource>& Source : Sources)
		{
			if (InContext.Flow == nullptr)
			{
				InContext.Message = FString::Printf(TEXT("%s 只能在脚本里用（要脚本上下文求值）"), *Source->GetKey().ToString());
				return StepFailed;
			}
			InContext.Flow->World = InContext.World != nullptr ? InContext.World : InContext.Flow->World;
			FString Summary;
			if (!Source->Start(As, Params.TryGetField(Source->GetKey().ToString()), *InContext.Flow, Summary, Error))
			{
				GameTestEventSources::UnbindWatch(As);
				InContext.Message = Error;
				return StepFailed;
			}
			Said.Add(Summary);
		}
		const FString Head = FString::Printf(TEXT("录像带 %s 开始记"), *As);
		if (!bDelegates)
		{
			InContext.Message = FString::Printf(TEXT("%s：%s"), *Head, *FString::Join(Said, TEXT("；")));
			return StepSucceeded;
		}
		return GameTestObjActions::RunWhenFound(InContext, TEXT("挂监听"), [As, Events, Said, Head](FGameTestStepContext& InStep, UObject* InObject)
		{
			FString BindError;
			if (!GameTestEventWatch::WatchDelegates(As, InObject, Events, BindError))
			{
				InStep.Message = BindError;
				return StepFailed;
			}
			TArray<FString> All = Said;
			All.Insert(FString::Printf(TEXT("%s 的委托 %s（带参数）"), *GetNameSafe(InObject), *FString::Join(Events, TEXT("、"))), 0);
			InStep.Message = FString::Printf(TEXT("%s：%s"), *Head, *FString::Join(All, TEXT("；")));
			return StepSucceeded;
		});
	}
}

namespace GameTestBuiltin
{
	void RegisterSourceEvents()
	{
		GameTestValueSources::Get().Register(MakeShared<GameTestEventsDetail::FEventsSource>());
		GameTestValueSources::Get().Register(MakeShared<GameTestEventsDetail::FCurrentEventSource>());
	}

	void RegisterObserverEvents()
	{
		FGameTestRunObservers::Get().Register(MakeShared<GameTestEventsDetail::FEventsObserver>());
	}
}
