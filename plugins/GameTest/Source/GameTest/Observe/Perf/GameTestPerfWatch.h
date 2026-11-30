// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FJsonObject;

/**
 * 毫秒值的直方图（纯逻辑，可单测）：按 0.1 ms 一格记到 2 秒，求 p50 / p95 / p99 不用存每一帧、不用排序——
 * 条件里每帧读 `@perf.x.frame.p95` 也只是扫一遍格子。
 */
struct GAMETEST_API FGameTestPerfHistogram
{
	static constexpr float BinMs = 0.1f;
	static constexpr int32 NumBins = 20001;

	void Add(float InMs);
	/** InFraction 0–1（0.95 = p95）；没有样本返回 0。结果不超过 Max。 */
	double Percentile(double InFraction) const;
	double Average() const { return Count > 0 ? Sum / Count : 0.0; }

	TArray<uint32> Bins;
	int32 Count = 0;
	double Sum = 0.0;
	float Max = 0.0f;
};

/**
 * 性能采样（2.13.0，设计稿 M3）：`perf.watch as=<名字>` 从这一步开始按帧记帧时间、游戏线程 / 渲染线程时间、内存，
 * `perf.check` 和条件里的 `@perf.<名字>.*` 读到「从开始到现在」的摘要。
 *
 * - 断点、调试暂停、编辑器被卡住（GameTestClock 记作被打断）的帧不算进去，记在 excluded；
 * - 卡顿 = 帧时间超过 hitchMs（默认 100）的帧；
 * - 帧时间曲线 run 结束时写进产物目录 `perf-<名字>.json`（最多 1500 个点），Agent 只拿数字摘要，曲线给面板画。
 * 采样由 run 观察者 `perf` 每帧做（只有挂了监听才做事），run 结束全部清掉。只在游戏线程上用。
 */
class GAMETEST_API GameTestPerfWatch
{
public:
	/** 认得的 stats：frame（总帧时间，总是记）、game、render、mem。 */
	static const TArray<FString>& StatNames();

	/** perf.check 的 limits 认得的指标（`frame.p95`、`hitches`、`mem.deltaMB`……）。 */
	static const TArray<FString>& MetricNames();

	/** 开始（同名的重新开始）。InStats 为空 = 全部。 */
	static bool Start(const FString& InName, const TArray<FString>& InStats, float InHitchMs, const FString& InOutputDir, FString& OutError);

	/** 从开始到现在的摘要；没有这个名字返回空。 */
	static TSharedPtr<FJsonObject> Summary(const FString& InName);

	/** 摘要里取一个指标（`frame.p95`）；指标不认得或这个 stat 没记返回 false。 */
	static bool ReadMetric(const FJsonObject& InSummary, const FString& InMetric, double& OutValue);

	/** 已有的监听名。 */
	static TArray<FString> Names();

	/** 曲线文件的路径（相对项目根；run 结束才写出来）。 */
	static FString CurveFile(const FString& InName);

	/** 记一帧（观察者每帧调）：InExcluded = 这一帧在调试暂停里。 */
	static void Sample(bool bInExcluded);

	/** 写曲线、清空（run 结束时调）。 */
	static void FlushAndReset();
};
