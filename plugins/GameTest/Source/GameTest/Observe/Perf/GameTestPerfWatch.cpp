// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Perf/GameTestPerfWatch.h"

#include "Core/Flow/GameTestFlow.h"
#include "Core/GameTestClock.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunner.h"
#include "Core/GameTestTypes.h"
#include "Core/Run/GameTestRunObserver.h"
#include "Shot/GameTestShot.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderCore.h"

void FGameTestPerfHistogram::Add(float InMs)
{
	if (Bins.Num() != NumBins)
	{
		Bins.SetNumZeroed(NumBins);
	}
	const int32 Bin = FMath::Clamp(FMath::FloorToInt32(FMath::Max(InMs, 0.0f) / BinMs), 0, NumBins - 1);
	++Bins[Bin];
	++Count;
	Sum += InMs;
	Max = FMath::Max(Max, InMs);
}

double FGameTestPerfHistogram::Percentile(double InFraction) const
{
	if (Count <= 0 || Bins.Num() != NumBins)
	{
		return 0.0;
	}
	const int64 Rank = FMath::Max<int64>(1, static_cast<int64>(FMath::CeilToDouble(FMath::Clamp(InFraction, 0.0, 1.0) * Count)));
	int64 Seen = 0;
	for (int32 Bin = 0; Bin < NumBins; ++Bin)
	{
		Seen += Bins[Bin];
		if (Seen >= Rank)
		{
			// 取格子中间、不超过实际最大值：样本少时 p100 正好等于 max
			return FMath::Min(static_cast<double>(Max), (Bin + 0.5) * BinMs);
		}
	}
	return Max;
}

namespace GameTestPerfImpl
{
	/** 曲线最多存这么多帧（约 30 分钟 60 帧）；再多只更新统计，不再存点。写文件时按桶取最大值压到 1500 个点。 */
	constexpr int32 GPerfMaxPoints = 100000;
	constexpr int32 GPerfCurvePoints = 1500;
	/** 内存不每帧读：读一次要进系统调用。 */
	constexpr double GPerfMemoryEverySeconds = 0.25;

	struct FWatch
	{
		bool bGame = true;
		bool bRender = true;
		bool bMem = true;
		float HitchMs = 100.0f;
		double StartedAt = 0.0;
		double LastAt = 0.0;
		int32 Hitches = 0;
		int32 Excluded = 0;
		FGameTestPerfHistogram Frame;
		FGameTestPerfHistogram Game;
		FGameTestPerfHistogram Render;
		double MemStartMB = 0.0;
		double MemNowMB = 0.0;
		double MemPeakMB = 0.0;
		double MemReadAt = -1.0;
		/** (秒，帧时间 ms)，相对 StartedAt。 */
		TArray<FVector2f> Points;
		FString OutputDir;
	};

	TMap<FString, FWatch> GPerfWatches;
	double GPerfLastPaused = 0.0;

	double UsedMemoryMB()
	{
		return static_cast<double>(FPlatformMemory::GetStats().UsedPhysical) / (1024.0 * 1024.0);
	}

	double Round1(double InValue)
	{
		return FMath::RoundToDouble(InValue * 10.0) / 10.0;
	}

	TSharedRef<FJsonObject> HistogramJson(const FGameTestPerfHistogram& InHistogram)
	{
		const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetNumberField(TEXT("p50"), Round1(InHistogram.Percentile(0.5)));
		Json->SetNumberField(TEXT("p95"), Round1(InHistogram.Percentile(0.95)));
		Json->SetNumberField(TEXT("p99"), Round1(InHistogram.Percentile(0.99)));
		Json->SetNumberField(TEXT("max"), Round1(InHistogram.Max));
		Json->SetNumberField(TEXT("avg"), Round1(InHistogram.Average()));
		return Json;
	}

	/** 压成最多 GPerfCurvePoints 个点：每个桶取帧时间最大的那一帧，卡顿不会被平均掉。 */
	TArray<TSharedPtr<FJsonValue>> CurveJson(const TArray<FVector2f>& InPoints)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		const int32 Stride = FMath::Max(1, FMath::DivideAndRoundUp(InPoints.Num(), GPerfCurvePoints));
		for (int32 Start = 0; Start < InPoints.Num(); Start += Stride)
		{
			FVector2f Best = InPoints[Start];
			for (int32 Index = Start + 1; Index < FMath::Min(Start + Stride, InPoints.Num()); ++Index)
			{
				if (InPoints[Index].Y > Best.Y)
				{
					Best = InPoints[Index];
				}
			}
			TArray<TSharedPtr<FJsonValue>> Pair;
			Pair.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(Best.X * 1000.0) / 1000.0));
			Pair.Add(MakeShared<FJsonValueNumber>(Round1(Best.Y)));
			Out.Add(MakeShared<FJsonValueArray>(Pair));
		}
		return Out;
	}

	TSharedRef<FJsonObject> SummaryOf(const FString& InName, const FWatch& InWatch)
	{
		const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("as"), InName);
		Json->SetNumberField(TEXT("frames"), InWatch.Frame.Count);
		if (InWatch.Excluded > 0)
		{
			Json->SetNumberField(TEXT("excluded"), InWatch.Excluded);
		}
		Json->SetNumberField(TEXT("seconds"), Round1(FMath::Max(0.0, InWatch.LastAt - InWatch.StartedAt)));
		Json->SetObjectField(TEXT("frame"), HistogramJson(InWatch.Frame));
		Json->SetNumberField(TEXT("hitches"), InWatch.Hitches);
		Json->SetNumberField(TEXT("hitchMs"), InWatch.HitchMs);
		if (InWatch.bGame)
		{
			Json->SetObjectField(TEXT("game"), HistogramJson(InWatch.Game));
		}
		if (InWatch.bRender)
		{
			Json->SetObjectField(TEXT("render"), HistogramJson(InWatch.Render));
		}
		if (InWatch.bMem)
		{
			const TSharedRef<FJsonObject> Mem = MakeShared<FJsonObject>();
			Mem->SetNumberField(TEXT("startMB"), Round1(InWatch.MemStartMB));
			Mem->SetNumberField(TEXT("nowMB"), Round1(InWatch.MemNowMB));
			Mem->SetNumberField(TEXT("peakMB"), Round1(InWatch.MemPeakMB));
			Mem->SetNumberField(TEXT("deltaMB"), Round1(InWatch.MemNowMB - InWatch.MemStartMB));
			Json->SetObjectField(TEXT("mem"), Mem);
		}
		return Json;
	}

	/** 这次 run 的性能采样：只有挂了监听才每帧做事；run 结束写曲线、清空。 */
	class FPerfObserver final : public IGameTestRunObserver
	{
	public:
		virtual FName GetKey() const override { return TEXT("perf"); }

		virtual void OnRunBegin(const FGameTestRunRequest& InRequest, const FGameTestRunner& InRunner) override
		{
			GPerfWatches.Reset();
		}

		virtual void OnFrame(const FGameTestRunner& InRunner, double InNowSeconds) override
		{
			if (GPerfWatches.Num() == 0)
			{
				return;
			}
			const FGameTestFlow* Flow = InRunner.GetFlow();
			GameTestPerfWatch::Sample(Flow != nullptr && Flow->IsPaused());
		}

		virtual void OnRunEnd(FGameTestReport& InOutReport) override
		{
			GameTestPerfWatch::FlushAndReset();
		}
	};
}

const TArray<FString>& GameTestPerfWatch::StatNames()
{
	static const TArray<FString> Names = { TEXT("frame"), TEXT("game"), TEXT("render"), TEXT("mem") };
	return Names;
}

const TArray<FString>& GameTestPerfWatch::MetricNames()
{
	static const TArray<FString> Names = {
		TEXT("frame.p50"), TEXT("frame.p95"), TEXT("frame.p99"), TEXT("frame.max"), TEXT("frame.avg"), TEXT("hitches"),
		TEXT("game.p95"), TEXT("game.max"), TEXT("game.avg"), TEXT("render.p95"), TEXT("render.max"), TEXT("render.avg"),
		TEXT("mem.deltaMB"), TEXT("mem.peakMB"), TEXT("mem.nowMB"),
	};
	return Names;
}

bool GameTestPerfWatch::Start(const FString& InName, const TArray<FString>& InStats, float InHitchMs, const FString& InOutputDir, FString& OutError)
{
	namespace Impl = GameTestPerfImpl;
	for (const FString& Stat : InStats)
	{
		if (!StatNames().Contains(Stat))
		{
			OutError = FString::Printf(TEXT("perf.watch 不认识 stats 里的 %s（可用：%s）"), *Stat, *FString::Join(StatNames(), TEXT(" / ")));
			return false;
		}
	}
	Impl::FWatch Watch;
	const bool bAll = InStats.Num() == 0;
	Watch.bGame = bAll || InStats.Contains(TEXT("game"));
	Watch.bRender = bAll || InStats.Contains(TEXT("render"));
	Watch.bMem = bAll || InStats.Contains(TEXT("mem"));
	Watch.HitchMs = InHitchMs > 0.0f ? InHitchMs : 100.0f;
	Watch.StartedAt = GameTestClock::Now();
	Watch.LastAt = Watch.StartedAt;
	Watch.OutputDir = InOutputDir;
	if (Watch.bMem)
	{
		Watch.MemStartMB = Impl::UsedMemoryMB();
		Watch.MemNowMB = Watch.MemStartMB;
		Watch.MemPeakMB = Watch.MemStartMB;
		Watch.MemReadAt = Watch.StartedAt;
	}
	Impl::GPerfWatches.Add(InName, MoveTemp(Watch));
	Impl::GPerfLastPaused = GameTestClock::PausedSeconds();
	return true;
}

TSharedPtr<FJsonObject> GameTestPerfWatch::Summary(const FString& InName)
{
	const GameTestPerfImpl::FWatch* Watch = GameTestPerfImpl::GPerfWatches.Find(InName);
	return Watch != nullptr ? TSharedPtr<FJsonObject>(GameTestPerfImpl::SummaryOf(InName, *Watch)) : TSharedPtr<FJsonObject>();
}

bool GameTestPerfWatch::ReadMetric(const FJsonObject& InSummary, const FString& InMetric, double& OutValue)
{
	FString Group;
	FString Field;
	if (!InMetric.Split(TEXT("."), &Group, &Field))
	{
		return InSummary.TryGetNumberField(InMetric, OutValue);
	}
	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (!InSummary.TryGetObjectField(Group, Object) || Object == nullptr || !Object->IsValid())
	{
		return false;
	}
	return (*Object)->TryGetNumberField(Field, OutValue);
}

TArray<FString> GameTestPerfWatch::Names()
{
	TArray<FString> Out;
	GameTestPerfImpl::GPerfWatches.GetKeys(Out);
	return Out;
}

FString GameTestPerfWatch::CurveFile(const FString& InName)
{
	const GameTestPerfImpl::FWatch* Watch = GameTestPerfImpl::GPerfWatches.Find(InName);
	if (Watch == nullptr || Watch->OutputDir.IsEmpty())
	{
		return FString();
	}
	return GameTestShot::ToProjectRelative(FPaths::Combine(Watch->OutputDir, FString::Printf(TEXT("perf-%s.json"), *FPaths::MakeValidFileName(InName, TEXT('_')))));
}

void GameTestPerfWatch::Sample(bool bInExcluded)
{
	namespace Impl = GameTestPerfImpl;
	const double Now = GameTestClock::Now();
	// 被打断（断点、同步加载卡住）的那一帧：GameTestClock 已经把它记成暂停，帧时间是假的长，不算
	const double Paused = GameTestClock::PausedSeconds();
	const bool bStalled = Paused > Impl::GPerfLastPaused + 1e-6;
	Impl::GPerfLastPaused = Paused;
	const float FrameMs = static_cast<float>(FApp::GetDeltaTime() * 1000.0);
	const float GameMs = FPlatformTime::ToMilliseconds(GGameThreadTime);
	const float RenderMs = FPlatformTime::ToMilliseconds(GRenderThreadTime);
	for (TPair<FString, Impl::FWatch>& Pair : Impl::GPerfWatches)
	{
		Impl::FWatch& Watch = Pair.Value;
		Watch.LastAt = Now;
		if (bInExcluded || bStalled)
		{
			++Watch.Excluded;
			continue;
		}
		Watch.Frame.Add(FrameMs);
		if (FrameMs > Watch.HitchMs)
		{
			++Watch.Hitches;
		}
		if (Watch.bGame)
		{
			Watch.Game.Add(GameMs);
		}
		if (Watch.bRender)
		{
			Watch.Render.Add(RenderMs);
		}
		if (Watch.bMem && Now - Watch.MemReadAt >= Impl::GPerfMemoryEverySeconds)
		{
			Watch.MemReadAt = Now;
			Watch.MemNowMB = Impl::UsedMemoryMB();
			Watch.MemPeakMB = FMath::Max(Watch.MemPeakMB, Watch.MemNowMB);
		}
		if (Watch.Points.Num() < Impl::GPerfMaxPoints)
		{
			Watch.Points.Add(FVector2f(static_cast<float>(Now - Watch.StartedAt), FrameMs));
		}
	}
}

void GameTestPerfWatch::FlushAndReset()
{
	namespace Impl = GameTestPerfImpl;
	for (const TPair<FString, Impl::FWatch>& Pair : Impl::GPerfWatches)
	{
		const Impl::FWatch& Watch = Pair.Value;
		if (Watch.OutputDir.IsEmpty())
		{
			continue;
		}
		const TSharedRef<FJsonObject> Json = Impl::SummaryOf(Pair.Key, Watch);
		Json->SetArrayField(TEXT("points"), Impl::CurveJson(Watch.Points));
		const FString Path = FPaths::Combine(Watch.OutputDir, FString::Printf(TEXT("perf-%s.json"), *FPaths::MakeValidFileName(Pair.Key, TEXT('_'))));
		FFileHelper::SaveStringToFile(GameTestJson::ToCompactString(Json), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}
	Impl::GPerfWatches.Reset();
}

namespace GameTestBuiltin
{
	void RegisterObserverPerf()
	{
		FGameTestRunObservers::Get().Register(MakeShared<GameTestPerfImpl::FPerfObserver>());
	}
}
