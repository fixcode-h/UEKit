// Copyright Epic Games, Inc. All Rights Reserved.

// perf.watch / perf.check（2.13.0，设计稿 M3）：从某一步开始按帧采样，之后断言帧时间、卡顿、内存；@perf.<as> 在条件里读。

#include "Observe/Perf/GameTestPerfWatch.h"
#include "GameTestCompat.h"

#include "Core/GameTestAction.h"
#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestJson.h"
#include "Core/Script/GameTestValue.h"
#include "Observe/Sources/GameTestValueSource.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace GameTestPerfHandlersImpl
{
	/** 指标的中文名（报告、失败信息里给人看）。 */
	FString MetricLabel(const FString& InMetric)
	{
		static const TMap<FString, FString> Labels = {
			{ TEXT("frame.p50"), TEXT("帧时间 p50") }, { TEXT("frame.p95"), TEXT("帧时间 p95") }, { TEXT("frame.p99"), TEXT("帧时间 p99") },
			{ TEXT("frame.max"), TEXT("帧时间 max") }, { TEXT("frame.avg"), TEXT("帧时间平均") }, { TEXT("hitches"), TEXT("卡顿帧") },
			{ TEXT("game.p95"), TEXT("游戏线程 p95") }, { TEXT("game.max"), TEXT("游戏线程 max") }, { TEXT("game.avg"), TEXT("游戏线程平均") },
			{ TEXT("render.p95"), TEXT("渲染线程 p95") }, { TEXT("render.max"), TEXT("渲染线程 max") }, { TEXT("render.avg"), TEXT("渲染线程平均") },
			{ TEXT("mem.deltaMB"), TEXT("内存增量") }, { TEXT("mem.peakMB"), TEXT("内存峰值") }, { TEXT("mem.nowMB"), TEXT("当前内存") },
		};
		const FString* Label = Labels.Find(InMetric);
		return Label != nullptr ? *Label : InMetric;
	}

	FString MetricUnit(const FString& InMetric)
	{
		return InMetric == TEXT("hitches") ? FString(TEXT(" 帧")) : InMetric.StartsWith(TEXT("mem.")) ? FString(TEXT(" MB")) : FString(TEXT(" ms"));
	}

	/** @perf.<as>：perf.watch 从开始到现在的摘要。 */
	class FPerfSource final : public IGameTestValueSource
	{
	public:
		virtual FName GetKey() const override { return TEXT("perf"); }
		virtual FString GetSummary() const override { return TEXT("perf.watch 从开始到现在的性能摘要（帧时间、卡顿、线程时间、内存）"); }
		virtual FString GetSyntax() const override { return TEXT("@perf.<as>.frame.p95 / .frame.max / .hitches / .game.p95 / .render.p95 / .mem.deltaMB / .frames / .seconds"); }

		virtual FGameTestValue Resolve(const FString& InSelector, TArrayView<const FGameTestPathSegment> InRest, int32& OutConsumed, FGameTestFlowContext& InContext) const override
		{
			OutConsumed = 0;
			if (InRest.Num() == 0 || InRest[0].Kind != FGameTestPathSegment::EKind::Member)
			{
				return FGameTestValue::Unresolved(TEXT("写 @perf.<perf.watch 的 as>.<指标>，如 @perf.bag.frame.p95"), TEXT("expr_syntax"));
			}
			const TSharedPtr<FJsonObject> Summary = GameTestPerfWatch::Summary(InRest[0].Name);
			if (!Summary.IsValid())
			{
				const TArray<FString> Names = GameTestPerfWatch::Names();
				return FGameTestValue::Unresolved(FString::Printf(TEXT("没有叫 %s 的性能监听（先 perf.watch as=%s%s）"), *InRest[0].Name, *InRest[0].Name,
					Names.Num() > 0 ? *FString::Printf(TEXT("；现有：%s"), *FString::Join(Names, TEXT("、"))) : TEXT("")), TEXT("path_missing"));
			}
			OutConsumed = 1;
			return FGameTestValue::FromJson(MakeShared<FJsonValueObject>(Summary));
		}
	};

	TArray<FString> ReadStrings(const FJsonObject& InParams, const TCHAR* InField)
	{
		TArray<FString> Out;
		FString One;
		const TArray<TSharedPtr<FJsonValue>>* List = GameTestJson::TryGetArray(InParams, InField);
		if (List != nullptr)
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
		else if (GameTestJson::TryGetString(InParams, InField, One) && !One.IsEmpty())
		{
			Out.Add(One);
		}
		return Out;
	}

	EGameTestStepStatus HandlePerfWatch(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		FString As;
		GameTestJson::TryGetString(Params, TEXT("as"), As);
		As.TrimStartAndEndInline();
		if (As.IsEmpty())
		{
			InContext.Message = TEXT("perf.watch 要写 as（之后 perf.check as=同名，或条件里写 @perf.<as>.frame.p95）");
			return GameTestHandlers::StepFailed;
		}
		double HitchMs = 100.0;
		if (Params.HasField(TEXT("hitchMs")) && (!GameTestJson::TryGetNumber(Params, TEXT("hitchMs"), HitchMs) || HitchMs <= 0.0))
		{
			InContext.Message = TEXT("hitchMs 要写正数（帧时间超过它算一次卡顿，默认 100）");
			return GameTestHandlers::StepFailed;
		}
		const TArray<FString> Stats = ReadStrings(Params, TEXT("stats"));
		FString Error;
		if (!GameTestPerfWatch::Start(As, Stats, static_cast<float>(HitchMs), InContext.OutputDir, Error))
		{
			InContext.Message = Error;
			return GameTestHandlers::StepFailed;
		}
		InContext.Payload->SetStringField(TEXT("as"), As);
		const FString Curve = GameTestPerfWatch::CurveFile(As);
		if (!Curve.IsEmpty())
		{
			InContext.Payload->SetStringField(TEXT("curve"), Curve);
		}
		InContext.Message = FString::Printf(TEXT("开始记性能 → @perf.%s（%s；断点和调试暂停的帧不算）"), *As, Stats.Num() > 0 ? *FString::Join(Stats, TEXT("、")) : TEXT("帧时间、线程时间、内存"));
		return GameTestHandlers::StepSucceeded;
	}

	EGameTestStepStatus HandlePerfCheck(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		FString As;
		GameTestJson::TryGetString(Params, TEXT("as"), As);
		As.TrimStartAndEndInline();
		const TSharedPtr<FJsonObject> Limits = GameTestJson::TryGetObject(Params, TEXT("limits"));
		if (As.IsEmpty() || !Limits.IsValid() || Limits->Values.Num() == 0)
		{
			InContext.Message = FString::Printf(TEXT("perf.check 要写 as（perf.watch 的名字）和 limits（指标 → 上限，如 {\"frame.p95\": 33, \"hitches\": 0, \"mem.deltaMB\": 20}；指标有 %s）"),
				*FString::Join(GameTestPerfWatch::MetricNames(), TEXT("、")));
			return GameTestHandlers::StepFailed;
		}
		const TSharedPtr<FJsonObject> Summary = GameTestPerfWatch::Summary(As);
		if (!Summary.IsValid())
		{
			InContext.Message = FString::Printf(TEXT("没有叫 %s 的性能监听：先在要测的操作前面加 perf.watch as=%s"), *As, *As);
			return GameTestHandlers::StepFailed;
		}
		int32 MinFrames = 10;
		GameTestJson::TryGetInt(Params, TEXT("minFrames"), MinFrames);
		double Frames = 0.0;
		Summary->TryGetNumberField(TEXT("frames"), Frames);
		InContext.Payload->SetObjectField(TEXT("perf"), Summary);
		const FString Curve = GameTestPerfWatch::CurveFile(As);
		if (!Curve.IsEmpty())
		{
			InContext.Payload->SetStringField(TEXT("curve"), Curve);
		}
		if (Frames < MinFrames)
		{
			InContext.Message = FString::Printf(TEXT("@perf.%s 只采到 %.0f 帧（少于 minFrames=%d），判断不了：perf.watch 和 perf.check 之间要有要测的操作"), *As, Frames, MinFrames);
			return GameTestHandlers::StepFailed;
		}

		TArray<TSharedPtr<FJsonValue>> Rows;
		TArray<FString> Bad;
		TArray<FString> Good;
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Limits->Values)
		{
			const FString Metric = GAMETEST_JSON_KEY(Pair.Key);
			double Limit = 0.0;
			if (!Pair.Value.IsValid() || !Pair.Value->TryGetNumber(Limit))
			{
				InContext.Message = FString::Printf(TEXT("limits.%s 要写数字（上限，实际值 ≤ 它才算过）"), *Metric);
				return GameTestHandlers::StepFailed;
			}
			if (!GameTestPerfWatch::MetricNames().Contains(Metric))
			{
				InContext.Message = FString::Printf(TEXT("limits 不认识指标 %s（可用：%s）"), *Metric, *FString::Join(GameTestPerfWatch::MetricNames(), TEXT("、")));
				return GameTestHandlers::StepFailed;
			}
			double Actual = 0.0;
			if (!GameTestPerfWatch::ReadMetric(*Summary, Metric, Actual))
			{
				InContext.Message = FString::Printf(TEXT("@perf.%s 没记 %s：perf.watch 的 stats 里加上它"), *As, *Metric);
				return GameTestHandlers::StepFailed;
			}
			const bool bOk = Actual <= Limit;
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("metric"), Metric);
			Row->SetNumberField(TEXT("actual"), Actual);
			Row->SetNumberField(TEXT("limit"), Limit);
			Row->SetBoolField(TEXT("ok"), bOk);
			Rows.Add(MakeShared<FJsonValueObject>(Row));
			const FString Text = FString::Printf(TEXT("%s %g%s %s %g"), *MetricLabel(Metric), Actual, *MetricUnit(Metric), bOk ? TEXT("≤") : TEXT(">"), Limit);
			(bOk ? Good : Bad).Add(Text);
		}
		InContext.Payload->SetArrayField(TEXT("checks"), Rows);
		double Seconds = 0.0;
		Summary->TryGetNumberField(TEXT("seconds"), Seconds);
		if (Bad.Num() > 0)
		{
			InContext.Message = FString::Printf(TEXT("性能超了：%s（%.0f 帧、%.1f 秒；曲线 run 结束写到 %s）"), *FString::Join(Bad, TEXT("；")), Frames, Seconds, *Curve);
			return GameTestHandlers::StepFailed;
		}
		InContext.Message = FString::Printf(TEXT("性能达标：%s（%.0f 帧、%.1f 秒）"), *FString::Join(Good, TEXT("；")), Frames, Seconds);
		return GameTestHandlers::StepSucceeded;
	}
}

namespace GameTestBuiltin
{
	void RegisterSourcePerf()
	{
		GameTestValueSources::Get().Register(MakeShared<GameTestPerfHandlersImpl::FPerfSource>());
	}

	void RegisterActionsPerf()
	{
		GameTestActions::Register({ TEXT("perf.watch"), TEXT("as,stats,hitchMs"), false, false,
			TEXT("开始记性能：从这一步起按帧采样帧时间、游戏线程 / 渲染线程时间（stats 选 frame / game / render / mem，默认全部）和内存，断点、调试暂停的帧不算；帧时间超过 hitchMs（默认 100）算卡顿。之后用 perf.check as=同名 断言，或条件里读 @perf.<as>.frame.p95 / .hitches / .mem.deltaMB；帧时间曲线 run 结束写进 perf-<as>.json。测长稳就把 perf.watch 放在循环外面、perf.check 放在循环后面"),
			&GameTestPerfHandlersImpl::HandlePerfWatch });
		GameTestActions::Register({ TEXT("perf.check"), TEXT("as,limits,minFrames"), false, false,
			TEXT("性能断言：perf.watch as 从开始到这一步的摘要逐项和 limits 比（指标 → 上限，实际 ≤ 上限才算过），如 {\"frame.p95\": 33, \"hitches\": 0, \"mem.deltaMB\": 20}；指标有 frame.p50/p95/p99/max/avg、hitches、game.p95/max/avg、render.p95/max/avg、mem.deltaMB/peakMB/nowMB。采到的帧少于 minFrames（默认 10）判不了、算失败。payload.checks 是每项的实际值和上限，payload.perf 是完整摘要"),
			&GameTestPerfHandlersImpl::HandlePerfCheck });
	}
}
