// Copyright Epic Games, Inc. All Rights Reserved.

// 事件动作的写法检查（2.15.0）：不开游戏能查出来的——来源写法、要找的事件、from 的写法。
// 拼错的 from、写成字符串的 count 以前要等跑起来才知道，碰杯测试里一次 run 就是好几分钟。

#include "Core/Events/GameTestEventMatch.h"
#include "Core/Events/Sources/GameTestEventSource.h"
#include "Core/Script/GameTestDiag.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Observe/Checks/GameTestCheck.h"
#include "Observe/Checks/GameTestCond.h"

void GameTestEventMatch::ValidateStep(const FJsonObject& InStep, FName InAction, const FGameTestExprScope& InScope, FGameTestDiagSink& InSink)
{
	if (InAction == TEXT("events.watch"))
	{
		for (const TSharedRef<IGameTestEventSource>& Source : GameTestEventSources::Get().GetAll())
		{
			const FString Key = Source->GetKey().ToString();
			if (InStep.HasField(Key))
			{
				FGameTestDiagSink::FScope Field(InSink, Key);
				Source->Validate(InStep.TryGetField(Key), InSink);
			}
		}
		double Keep = 0.0;
		if (InStep.TryGetNumberField(TEXT("keep"), Keep) && (Keep < 1.0 || Keep > 5000.0))
		{
			FGameTestDiagSink::FScope Field(InSink, TEXT("keep"));
			InSink.Error(TEXT("bad_type"), FString::Printf(TEXT("keep 要在 1–5000 之间，写的是 %.0f"), Keep));
		}
		return;
	}
	if (InAction != TEXT("events.wait") && InAction != TEXT("events.expect"))
	{
		return;
	}
	FString From;
	if (InStep.TryGetStringField(TEXT("from"), From) && From != TEXT("cursor") && From != TEXT("start") && From != TEXT("now") && !From.StartsWith(TEXT("step:")))
	{
		FGameTestDiagSink::FScope Field(InSink, TEXT("from"));
		InSink.Error(TEXT("bad_type"), FString::Printf(TEXT("from 只能是 cursor（默认）、start、now、step:<步骤 id>，写的是 %s"), *From));
	}
	if (InStep.HasField(TEXT("match")))
	{
		FGameTestDiagSink::FScope Field(InSink, TEXT("match"));
		GameTestCond::Validate(InStep.TryGetField(TEXT("match")), InScope, InSink);
	}
	for (const TCHAR* Key : { TEXT("seq"), TEXT("none") })
	{
		if (InStep.HasField(Key))
		{
			FGameTestDiagSink::FScope Field(InSink, Key);
			Validate(InStep.TryGetField(Key), InScope, InSink);
		}
	}
	if (InStep.HasField(TEXT("count")))
	{
		FGameTestDiagSink::FScope Field(InSink, TEXT("count"));
		const TSharedPtr<FJsonObject>* Count = nullptr;
		if (!InStep.TryGetObjectField(TEXT("count"), Count) || Count == nullptr || !Count->IsValid())
		{
			InSink.Error(TEXT("bad_type"), TEXT("count 写成对象：{name, match?, equals / gte / lte …}"));
		}
		else
		{
			if (!GameTestCompare::HasAny(**Count))
			{
				InSink.Error(TEXT("bad_type"), TEXT("count 要写比较（equals / gte / lte / between …）"));
			}
			GameTestCompare::Validate(**Count, InSink);
			if ((*Count)->HasField(TEXT("match")))
			{
				FGameTestDiagSink::FScope Match(InSink, TEXT("match"));
				GameTestCond::Validate((*Count)->TryGetField(TEXT("match")), InScope, InSink);
			}
		}
	}
	if (InAction == TEXT("events.wait") && !InStep.HasField(TEXT("name")) && !InStep.HasField(TEXT("match")) && !InStep.HasField(TEXT("seq")))
	{
		InSink.Error(TEXT("bad_type"), TEXT("events.wait 写要等的事件：name、match，或 seq"));
	}
	if (InAction == TEXT("events.expect") && !InStep.HasField(TEXT("seq")) && !InStep.HasField(TEXT("none")) && !InStep.HasField(TEXT("count")))
	{
		InSink.Error(TEXT("bad_type"), TEXT("events.expect 写 seq、none、count 中的至少一个"));
	}
}
