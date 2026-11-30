// Copyright Epic Games, Inc. All Rights Reserved.

// events.watch（2.10.0）：挂上事件监听，之后用 @events.<as> 断言发生过、发生顺序。

#include "Core/Events/GameTestEventWatch.h"
#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunner.h"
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

	/** @events.<名字>：events.watch 记下的事件。 */
	class FEventsSource final : public IGameTestValueSource
	{
	public:
		virtual FName GetKey() const override { return TEXT("events"); }
		virtual FString GetSummary() const override { return TEXT("events.watch 记下的事件（count、seq、counts、last）"); }
		virtual FString GetSyntax() const override { return TEXT("@events.<as>.count / .seq / .counts.<事件名> / .last（如 \"Ready\" in @events.evs.seq）"); }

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
			InContext.Message = TEXT("events.watch 要写 as（之后用 @events.<as> 读）");
			return StepFailed;
		}
		const TArray<FString> Log = Detail::Strings(Params, TEXT("log"));
		const TArray<FString> Events = Detail::Strings(Params, TEXT("events"));
		if (Log.Num() == 0 && (Events.Num() == 0 || !Params.HasField(TEXT("obj"))))
		{
			InContext.Message = TEXT("events.watch 写 obj + events（对象上的委托名）或 log（日志里包含的文字）");
			return StepFailed;
		}
		InContext.Payload->SetStringField(TEXT("as"), As);
		if (Log.Num() > 0)
		{
			FString Error;
			if (!GameTestEventWatch::WatchLog(As, Log, Error))
			{
				InContext.Message = Error;
				return StepFailed;
			}
			InContext.Message = FString::Printf(TEXT("开始按日志记：%s → @events.%s"), *FString::Join(Log, TEXT("、")), *As);
			if (Events.Num() == 0 || !Params.HasField(TEXT("obj")))
			{
				return StepSucceeded;
			}
		}
		return GameTestObjActions::RunWhenFound(InContext, TEXT("挂监听"), [As, Events](FGameTestStepContext& InStep, UObject* InObject)
		{
			FString Error;
			if (!GameTestEventWatch::WatchDelegates(As, InObject, Events, Error))
			{
				InStep.Message = Error;
				return StepFailed;
			}
			InStep.Message = FString::Printf(TEXT("开始记 %s 的 %s → @events.%s"), *GetNameSafe(InObject), *FString::Join(Events, TEXT("、")), *As);
			return StepSucceeded;
		});
	}
}

namespace GameTestBuiltin
{
	void RegisterSourceEvents()
	{
		GameTestValueSources::Get().Register(MakeShared<GameTestEventsDetail::FEventsSource>());
	}
}
