// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/GameTestTypes.h"

#include "Dom/JsonObject.h"

const TCHAR* GameTestStatus::ToString(EGameTestStepStatus InStatus)
{
	switch (InStatus)
	{
	case EGameTestStepStatus::Succeeded: return TEXT("succeeded");
	case EGameTestStepStatus::Failed:    return TEXT("failed");
	case EGameTestStepStatus::Skipped:   return TEXT("skipped");
	case EGameTestStepStatus::Pending:   return TEXT("pending");
	case EGameTestStepStatus::Already:   return TEXT("already");
	case EGameTestStepStatus::Disabled:  return TEXT("disabled");
	}
	return TEXT("unknown");
}

TSharedPtr<FJsonObject> FGameTestStepRecord::ToJson() const
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetNumberField(TEXT("index"), Step.Index);
	if (Step.bSetup)
	{
		// 前置步骤的 index 是它在前置步骤里的序号：面板按这个字段把它们和场景步骤分开显示。
		Json->SetBoolField(TEXT("setup"), true);
	}
	if (Step.bAuto)
	{
		// GameTest 自动插的步骤（2.10.0）：面板标「自动」
		Json->SetBoolField(TEXT("auto"), true);
	}
	if (Step.bTeardown)
	{
		// 收尾段的 index 是它在收尾段里的序号，面板按这个字段单独显示。
		Json->SetBoolField(TEXT("teardown"), true);
	}
	Json->SetStringField(TEXT("action"), Step.Action.ToString());
	Json->SetStringField(TEXT("status"), GameTestStatus::ToString(Status));
	// 1.9.0 脚本：id / path 认步骤（块里的步骤没有「第几步」），块的记录标 block，循环里的标轮次。
	if (!Step.Id.IsEmpty())
	{
		Json->SetStringField(TEXT("id"), Step.Id);
	}
	if (!Step.Path.IsEmpty())
	{
		Json->SetStringField(TEXT("path"), Step.Path);
	}
	if (bBlock)
	{
		Json->SetBoolField(TEXT("block"), true);
	}
	if (Iter >= 0)
	{
		Json->SetNumberField(TEXT("iter"), Iter);
	}
	if (bWarn)
	{
		Json->SetBoolField(TEXT("warn"), true);
	}
	if (bSuperseded)
	{
		Json->SetBoolField(TEXT("superseded"), true);
	}
	if (Retried > 0)
	{
		Json->SetNumberField(TEXT("retried"), Retried);
	}
	if (Calls.Num() > 0)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		for (const FString& Call : Calls)
		{
			Values.Add(MakeShared<FJsonValueString>(Call));
		}
		Json->SetArrayField(TEXT("calls"), Values);
	}
	Json->SetStringField(TEXT("message"), Message);

	if (!Step.Target.IsEmpty())
	{
		Json->SetStringField(TEXT("target"), Step.Target);
	}
	if (!Step.Title.IsEmpty())
	{
		Json->SetStringField(TEXT("title"), Step.Title);
	}
	if (!Step.Note.IsEmpty())
	{
		Json->SetStringField(TEXT("note"), Step.Note);
	}
	if (Payload.IsValid())
	{
		Json->SetObjectField(TEXT("payload"), Payload);
	}

	const double StepMs = (FinishedAt - StartedAt) * 1000.0;
	Json->SetNumberField(TEXT("durationMs"), StepMs);
	if (PausedMs >= 1.0)
	{
		Json->SetNumberField(TEXT("pausedMs"), FMath::RoundToDouble(PausedMs));
	}
	// 时间拆分（2.15.0）：只写不为 0 的项，全是 0 时整个不写（块、跳过的步骤、紧挨着起步的逻辑步骤）
	if (!bBlock && (DelayMs >= 1.0 || UiGapMs >= 1.0 || SettleMs >= 1.0))
	{
		const TSharedPtr<FJsonObject> Timing = MakeShared<FJsonObject>();
		if (DelayMs >= 1.0)
		{
			Timing->SetNumberField(TEXT("delayMs"), FMath::RoundToDouble(DelayMs));
		}
		if (UiGapMs >= 1.0)
		{
			Timing->SetNumberField(TEXT("uiGapMs"), FMath::RoundToDouble(UiGapMs));
		}
		if (SettleMs >= 1.0)
		{
			Timing->SetNumberField(TEXT("settleMs"), FMath::RoundToDouble(SettleMs));
		}
		Timing->SetNumberField(TEXT("runMs"), FMath::RoundToDouble(FMath::Max(0.0, StepMs - SettleMs - PausedMs)));
		Json->SetObjectField(TEXT("timing"), Timing);
	}
	return Json;
}

int32 FGameTestReport::CountByStatus(EGameTestStepStatus InStatus) const
{
	int32 Count = 0;
	for (const FGameTestStepRecord& Record : Steps)
	{
		// 只记一笔的失败（附带 GM 出错）不算失败：整次 run 的成败和 failed 计数都不含它，另计 warned
		// 被重做取代的那条失败（现场重试 2.13.0、onFail: retry 2.21.0）同样不算：后面那次的结果才算
		if (Record.Status == InStatus && !((Record.bWarn || Record.bSuperseded) && InStatus == EGameTestStepStatus::Failed))
		{
			++Count;
		}
	}
	return Count;
}

bool FGameTestReport::ShouldRerun(int32 InRerunsLeft) const
{
	return InRerunsLeft > 0 && !bCancelled && Outcome == TEXT("failed");
}

TSharedPtr<FJsonObject> FGameTestReport::ToJson() const
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("runId"), RunId);
	Json->SetStringField(TEXT("name"), Name);
	if (!Scenario.IsEmpty())
	{
		Json->SetStringField(TEXT("scenario"), Scenario);
	}
	if (!Row.IsEmpty())
	{
		Json->SetStringField(TEXT("row"), Row);
	}
	Json->SetNumberField(TEXT("revision"), Revision);
	Json->SetBoolField(TEXT("succeeded"), bSucceeded);
	if (!Outcome.IsEmpty())
	{
		Json->SetStringField(TEXT("outcome"), Outcome);
	}
	if (!BlockedStep.IsEmpty())
	{
		Json->SetStringField(TEXT("blockedStep"), BlockedStep);
		Json->SetStringField(TEXT("blockedReason"), BlockedReason);
	}
	if (!AbortedReason.IsEmpty())
	{
		Json->SetStringField(TEXT("abortedReason"), AbortedReason);
	}
	if (bCancelled)
	{
		Json->SetBoolField(TEXT("cancelled"), true);
	}
	if (!ReportError.IsEmpty())
	{
		Json->SetStringField(TEXT("reportError"), ReportError);
	}
	if (Pie.IsValid())
	{
		Json->SetObjectField(TEXT("pie"), Pie);
	}
	if (Snapshot.IsValid())
	{
		Json->SetObjectField(TEXT("snapshot"), Snapshot);
	}
	if (Seed.IsSet())
	{
		Json->SetNumberField(TEXT("seed"), Seed.GetValue());
		if (bSeedFixed)
		{
			Json->SetBoolField(TEXT("seedFixed"), true);
		}
	}
	if (!FMath::IsNearlyEqual(TimeScale, 1.0f))
	{
		Json->SetNumberField(TEXT("timeScale"), TimeScale);
	}
	if (UiLint.IsValid())
	{
		Json->SetObjectField(TEXT("uiLint"), UiLint);
	}
	if (Events.IsValid() && Events->Values.Num() > 0)
	{
		Json->SetObjectField(TEXT("events"), Events);
	}
	if (Environment.Num() > 0)
	{
		Json->SetArrayField(TEXT("environment"), Environment);
	}
	if (!FailCategory.IsEmpty())
	{
		Json->SetStringField(TEXT("failCategory"), FailCategory);
	}
	if (Attempt > 1)
	{
		Json->SetNumberField(TEXT("attempt"), Attempt);
		Json->SetStringField(TEXT("firstRunId"), FirstRunId);
	}
	if (Retried > 0)
	{
		Json->SetNumberField(TEXT("retried"), Retried);
	}
	if (Patched.Num() > 0)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		for (const FString& Id : Patched)
		{
			Values.Add(MakeShared<FJsonValueString>(Id));
		}
		Json->SetArrayField(TEXT("patched"), Values);
	}
	Json->SetStringField(TEXT("startedAtUtc"), StartedAtUtc);
	Json->SetStringField(TEXT("finishedAtUtc"), FinishedAtUtc);
	Json->SetNumberField(TEXT("durationMs"), DurationMs);
	Json->SetNumberField(TEXT("total"), Steps.Num());
	if (Guards.IsValid() && Guards->Values.Num() > 0)
	{
		Json->SetObjectField(TEXT("guards"), Guards);
	}
	Json->SetNumberField(TEXT("failed"), CountByStatus(EGameTestStepStatus::Failed));
	int32 Warned = 0;
	for (const FGameTestStepRecord& Record : Steps)
	{
		Warned += Record.bWarn ? 1 : 0;
	}
	if (Warned > 0)
	{
		Json->SetNumberField(TEXT("warned"), Warned);
	}
	// 已达成跳过的步数（1.6.0）：算通过，单独计数，面板结果条上写「N 步已达成跳过」
	const int32 Already = CountByStatus(EGameTestStepStatus::Already);
	if (Already > 0)
	{
		Json->SetNumberField(TEXT("already"), Already);
	}

	TArray<TSharedPtr<FJsonValue>> StepValues;
	StepValues.Reserve(Steps.Num());
	for (const FGameTestStepRecord& Record : Steps)
	{
		StepValues.Add(MakeShared<FJsonValueObject>(Record.ToJson()));
	}
	Json->SetArrayField(TEXT("steps"), StepValues);

	return Json;
}

FString GameTestRun::MakeRunId(const FString& InName, int32 InSequence)
{
	FString Slug;
	Slug.Reserve(InName.Len() + 8);

	bool bPendingSeparator = false;
	for (const TCHAR Character : InName)
	{
		// 只放行 ASCII 字母与数字；其余（中文、空白、标点）一律折成连字符。
		// 折成 '-' 而不是删掉，是为了"载具 开火"与"载具开火"不会撞成同一个 id。
		if ((Character >= TEXT('a') && Character <= TEXT('z'))
			|| (Character >= TEXT('0') && Character <= TEXT('9')))
		{
			if (bPendingSeparator && !Slug.IsEmpty())
			{
				Slug.AppendChar(TEXT('-'));
			}
			bPendingSeparator = false;
			Slug.AppendChar(Character);
		}
		else if (Character >= TEXT('A') && Character <= TEXT('Z'))
		{
			if (bPendingSeparator && !Slug.IsEmpty())
			{
				Slug.AppendChar(TEXT('-'));
			}
			bPendingSeparator = false;
			Slug.AppendChar(FChar::ToLower(Character));
		}
		else if (!Slug.IsEmpty())
		{
			// 连续的非字母数字只记一个待补的连字符：首尾不留、中间不重复。
			bPendingSeparator = true;
		}
	}

	if (Slug.IsEmpty())
	{
		Slug = TEXT("run");
	}

	return FString::Printf(TEXT("%s-%d"), *Slug, InSequence);
}
