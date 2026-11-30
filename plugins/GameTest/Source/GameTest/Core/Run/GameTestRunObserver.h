// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Script/GameTestRegistry.h"

class FGameTestFlowContext;
class FGameTestRunner;
struct FGameTestReport;
struct FGameTestRunRequest;
struct FGameTestStepRecord;

/** 一步失败时交给观察者的现场（2.13.0）。 */
struct GAMETEST_API FGameTestStepFailure
{
	/** 这次 run 的产物目录（绝对路径）。 */
	FString RunDir;
	/** 这一步的失败目录（绝对路径，`failures/step-03`）：证据、回放、附近对象都写在这里；调用前已建好。 */
	FString StepDir;
	/** 脚本上下文（取引用、调 RefFor 用）；单步 run 没有 Flow 时为空。 */
	FGameTestFlowContext* Flow = nullptr;
};

/**
 * 跟着一次 run 走的观察者（2.13.0，协议第 14 节的扩展点）：失败分诊、失败前回放、性能采样都挂在这里，
 * 不改执行器的主循环。执行器只在固定的几个时机挨个调，观察者自己决定做什么。
 *
 * 为什么要这一层：回放要每帧截一点画面、性能要每帧记帧时间、分诊要在失败那一刻看屏幕——
 * 各自往 Runner::Tick 里加一段，主循环很快就没人看得懂，而且三件事的开关、配置互不相干。
 * 一种一个实现文件，按名字登记进 FGameTestRunObservers（同名替换，可选模块也能挂）。
 * 只在游戏线程上用；实现不许抛异常、不许假设世界还在（PIE 可能刚停）。
 */
class GAMETEST_API IGameTestRunObserver
{
public:
	virtual ~IGameTestRunObserver() = default;

	virtual FName GetKey() const = 0;

	/** run 开始（Flow 已建好，第一步还没跑）。 */
	virtual void OnRunBegin(const FGameTestRunRequest& InRequest, const FGameTestRunner& InRunner) {}

	/** run 进行中的每一帧（调试暂停时也调，InRunner.GetFlow()->IsPaused() 自己判断要不要做事）。 */
	virtual void OnFrame(const FGameTestRunner& InRunner, double InNowSeconds) {}

	/**
	 * 一步失败（人点停止、游戏被停的不算），记录还没进报告：往 InOutRecord.Payload 里写结果，
	 * 大的内容写进 InFailure.StepDir，payload 里只记路径（面板 ADR 0067 的返回长度规则）。
	 */
	virtual void OnStepFailed(FGameTestStepRecord& InOutRecord, const FGameTestStepFailure& InFailure) {}

	/** run 结束、结论已定、完成回调还没调：可以往报告上补字段。 */
	virtual void OnRunEnd(FGameTestReport& InOutReport) {}
};

/** 观察者注册表：登记顺序就是调用顺序（分诊先登记，回放、性能在它后面）。 */
class GAMETEST_API FGameTestRunObservers
{
public:
	static TGameTestRegistry<IGameTestRunObserver>& Get();
};
