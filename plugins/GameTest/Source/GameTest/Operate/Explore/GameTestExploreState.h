// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Math/RandomStream.h"
#include "Operate/Explore/GameTestExplore.h"

class FGameTestFlowContext;
class FJsonObject;
class UWidget;

/** 乱点记下的一下：点了哪个控件，或按了一次返回键。 */
struct FGameTestExploreMove
{
	/** 第几下（只数点击，从 1 数；返回键记它前面那一下的序号）。 */
	int32 Click = 0;

	bool bBack = false;

	/** 给人看的控件描述。 */
	FString Label;

	/** 回放用的 target（`{obj, part}` 或 `{obj}`）；写不出引用时为空，复现脚本里这一下写成注释。 */
	TSharedPtr<FJsonObject> Target;
};

/** 状态机现在在干什么。 */
enum class EGameTestExplorePhase : uint8
{
	/** 挑下一个控件点 */
	Pick,
	/** 点完等 intervalMs 再挑 */
	Wait,
	/** 返回键按下了，下一帧松开 */
	BackDown,
	/** 松开了，等界面变 */
	BackWait,
};

/** 一次 explore 跨帧的全部状态（谓词、收尾都拿这一份）。 */
struct FGameTestExploreState
{
	FGameTestExploreOptions Options;
	FRandomStream Random;
	TArray<TSharedRef<IGameTestExploreWatch>> Watches;

	EGameTestExplorePhase Phase = EGameTestExplorePhase::Pick;
	bool bStarted = false;
	bool bFinished = false;

	/** 返回键不管用以后（已记过一次「退不出」）不再按，免得一直记同一个问题。 */
	bool bBackBroken = false;

	/** 上一帧的时间、帧号：算帧间隔、扣掉暂停的时间。 */
	double LastTime = 0.0;
	uint64 LastFrame = 0;

	/** 真正在点的时间（秒，不含断点暂停）。 */
	double ActiveSeconds = 0.0;

	/** 下一下最早什么时候点（ActiveSeconds 上的时刻）。 */
	double NextAt = 0.0;

	/** 按返回键前界面的长相、最晚等到什么时候。 */
	FString BackFrom;
	double BackDeadline = 0.0;

	/** 起始界面的长相（第一次挑控件时的那批候选）。 */
	FString BaseSignature;
	int32 BaseCandidates = 0;

	/** 离开起始界面以后连点了几下。 */
	int32 DepthSinceBase = 0;

	int32 Clicks = 0;
	int32 Backs = 0;
	int32 Denied = 0;

	/** 每个控件点过几次：优先点没点过的，覆盖面才大。 */
	TMap<FString, int32> ClickCounts;

	/** 全部动作；复现序列从 ReproStart 开始（上次回到起始界面时的位置）。 */
	TArray<FGameTestExploreMove> Moves;
	int32 ReproStart = 0;

	TArray<FGameTestExploreProblem> Problems;

	/** 第一个问题对应的复现动作（发现问题那一刻的 Moves[ReproStart..]）。 */
	TArray<FGameTestExploreMove> Repro;

	/** 怎么结束的：clicks / seconds / problem / scopeClosed / noCandidates。 */
	FString EndedBy;

	FString LastClick;
};

/** 收尾：结果 JSON、复现步骤、写文件。 */
namespace GameTestExploreResult
{
	/** 结果对象（进步骤 payload 的 explore、saveAs 的变量）。InFile 是完整记录的相对路径，没写成时为空。 */
	TSharedRef<FJsonObject> Build(const FGameTestExploreState& InState, const FString& InFile);

	/** 一组动作 → 回放步骤（点击 + 等 intervalMs、返回键）。 */
	TArray<TSharedPtr<FJsonValue>> ToSteps(const TArray<FGameTestExploreMove>& InMoves, const FGameTestExploreOptions& InOptions);

	/** 完整记录（每一下）写进 InOutputDir，返回项目相对路径；写不成返回空。 */
	FString WriteFull(const FGameTestExploreState& InState, const FString& InOutputDir, const FString& InStepKey);

	/** 一句话结论（步骤消息、失败原因）。 */
	FString Summary(const FGameTestExploreState& InState);
}
