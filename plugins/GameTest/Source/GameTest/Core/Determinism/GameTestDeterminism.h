// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

struct FGameTestRunRequest;

/**
 * 确定性运行（2.13.0，设计稿 M7）：随机种子和时间缩放，一次 run 一份。
 *
 * - 种子：`gt.run seed` > 运行配置 `randomSeed` > 按时间现生成。前两种是「固定」的，同时初始化引擎的全局随机（FMath::Rand / FRand、蓝图 Random）；
 *   现生成的只给脚本自己的随机（`FGameTestFlowContext::Random`）用、不动引擎随机。不管哪种都记进报告的 `seed`，失败后「用同一种子重跑」靠它。
 * - 时间缩放：脚本顶层 `timeScale` > 运行配置 `timeScale`（0.1–20，1 = 不改）；块上的 `timeScale` 进块换、出块换回（2.15.0）。每个游戏世界第一次出现时（PIE 可能在预备段才开、中途重开）设一次全局时间缩放，
 *   记下原值，run 收尾时还原；之后游戏自己改（慢动作）不再盖回去。`wait until=seconds` 按游戏时间算（真实等待 = seconds / timeScale），
 *   其余超时仍按真实时间。
 * 时间缩放和报告字段由 run 观察者 `determinism`（本文件的 .cpp）跟着 run 做，不改执行器。只在游戏线程上用。
 */
class GAMETEST_API GameTestDeterminism
{
public:
	/** timeScale 的范围：太小等待会拖很久，太大物理和动画会跳帧。 */
	static constexpr float MinTimeScale = 0.1f;
	static constexpr float MaxTimeScale = 20.0f;

	/** 定这次 run 的种子并写进请求（RandomSeed、bSeedFixed）；固定种子时初始化引擎全局随机。 */
	static void ApplySeed(const TOptional<int32>& InRunSeed, const TOptional<int32>& InConfigSeed, FGameTestRunRequest& InOutRequest);

	/** 这次 run 的时间缩放（没开或不在 run 里为 1）。 */
	static float GetTimeScale();

	/**
	 * 块上的 `timeScale`（2.15.0）：把这次 run 的时间缩放换成 `InScale`，马上设到所有游戏世界上，返回换之前的值。
	 * 出块时用 `RestoreBlockTimeScale(返回值)` 换回去。run 收尾时照常还原成游戏原来的值。
	 */
	static float SetBlockTimeScale(float InScale);
	static void RestoreBlockTimeScale(float InPrevious);

	/** 这次 run 的种子（`Run.Seed` 接口用）；还没开过 run 时为 0。 */
	static int32 GetSeed();
};
