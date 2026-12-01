// Copyright Epic Games, Inc. All Rights Reserved.

// 失败类别 missed_transient（2.15.0，X9）：要等的状态其实出现过，只是在等待没看着的时候。
// 碰杯测试 22 次 run 里大半是这一种：2 秒的 Opening 在步间隔、稳住的那几百毫秒里过去了，
// 报告只说「超时」，Agent 就去加大 timeoutMs——越等越错过。认出来就直接说该用录像带。

#include "Core/Events/GameTestEventWatch.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"
#include "Core/Triage/GameTestTriage.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace GameTestTriageMissedImpl
{
	/** wait / obj.wait 超时时往前看几秒的录像带。 */
	constexpr double GMissedLookBackSeconds = 5.0;

	struct FHit
	{
		FString Watch;
		FGameTestEventRecord Record;
	};

	/**
	 * 轮询式等待（wait / obj.wait / assert）没等到时：有没有 track 记下的变化，变成的值正好写在这一步的条件里。
	 * 按文字比（值的显示文字出现在步骤 JSON 里），宁可漏认不错认：只认 2 个字以上的值。
	 */
	bool FindTransient(const FGameTestStepRecord& InRecord, FHit& OutHit)
	{
		if (!InRecord.Step.Params.IsValid())
		{
			return false;
		}
		const FString StepText = GameTestJson::ToCompactString(InRecord.Step.Params);
		for (const FString& Watch : GameTestEventWatch::Names())
		{
			TArray<FGameTestEventRecord> Records;
			GameTestEventWatch::Records(Watch, 0, Records);
			for (int32 Index = Records.Num() - 1; Index >= 0; --Index)
			{
				const FGameTestEventRecord& Record = Records[Index];
				if (Record.At < InRecord.StartedAt - GMissedLookBackSeconds)
				{
					break;
				}
				FGameTestValue To;
				if (!Record.Data.TryGetField(TEXT("to"), To) || To.IsNull() || To.IsUnresolved())
				{
					continue;
				}
				const FString Text = To.ToDisplay();
				if (Text.Len() < 2)
				{
					continue;
				}
				if (StepText.Contains(FString::Printf(TEXT("\"%s\""), *Text)) || StepText.Contains(FString::Printf(TEXT("'%s'"), *Text)))
				{
					OutHit.Watch = Watch;
					OutHit.Record = Record;
					return true;
				}
			}
		}
		return false;
	}

	bool Matches(const FGameTestTriageInput& In)
	{
		if (GameTestTriage::PayloadObject(In.Record, TEXT("missedBefore")).IsValid())
		{
			return true;
		}
		if (In.Action != TEXT("wait") && In.Action != TEXT("obj.wait") && In.Action != TEXT("assert"))
		{
			return false;
		}
		FHit Hit;
		return FindTransient(In.Record, Hit);
	}

	void Fill(const FGameTestTriageInput& In, FGameTestTriageResult& Out)
	{
		if (const TSharedPtr<FJsonObject> Missed = GameTestTriage::PayloadObject(In.Record, TEXT("missedBefore")))
		{
			double N = 0.0;
			double FromN = 0.0;
			FString Name;
			Missed->TryGetNumberField(TEXT("n"), N);
			Missed->TryGetNumberField(TEXT("fromN"), FromN);
			Missed->TryGetStringField(TEXT("name"), Name);
			Out.Why = FString::Printf(TEXT("要等的事件已经发生过（#%.0f %s），但这一步从 #%.0f 之后找：它被前面的 events.wait 处理掉了，或 from 定晚了"), N, *Name, FromN);
			Out.Next = TEXT("这一步写 from: \"step:<触发它的那一步的 id>\" 或 from: \"start\"；前面同类的 events.wait 不想吃掉它就写 consume: false");
			return;
		}
		FHit Hit;
		if (!FindTransient(In.Record, Hit))
		{
			return;
		}
		const double AgoMs = (In.Record.StartedAt - Hit.Record.At) * 1000.0;
		FGameTestValue To;
		Hit.Record.Data.TryGetField(TEXT("to"), To);
		Out.Why = FString::Printf(TEXT("等的值 %s 出现过（录像带 %s #%d %s，%s），等待没看到：状态只停留了一小会"),
			*To.ToDisplay(), *Hit.Watch, Hit.Record.N, *Hit.Record.Name,
			AgoMs >= 0.0 ? *FString::Printf(TEXT("这一步开始前 %.0f 毫秒"), AgoMs) : *FString::Printf(TEXT("这一步开始后 %.0f 毫秒"), -AgoMs));
		Out.Next = FString::Printf(TEXT("不要加大 timeoutMs：改成 events.wait watch=%s name=%s match=\"@e.data.to == '%s'\"（从录像带里找，等待开始前发生的也算）；要在它出现时马上操作，用守护 on"),
			*Hit.Watch, *Hit.Record.Name, *To.ToDisplay());
		const TSharedRef<FJsonObject> Value = MakeShared<FJsonObject>();
		Value->SetStringField(TEXT("path"), Hit.Record.Name);
		Value->SetStringField(TEXT("actual"), To.ToDisplay());
		Value->SetStringField(TEXT("say"), TEXT("出现过又变了"));
		Out.Value = Value;
	}
}

namespace GameTestBuiltin
{
	void RegisterTriageMissed()
	{
		// 排在 value（50）、timeout（60）前面：「出现过只是没看着」比「值不对」「超时」更说明问题；在 locate（40）后面
		FGameTestTriageRegistry::Get().Register(MakeShared<FGameTestTriageFn>(TEXT("missed_transient"), 45, &GameTestTriageMissedImpl::Matches, &GameTestTriageMissedImpl::Fill));
	}
}
