// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Script/GameTestRegistry.h"

class FGameTestFlowContext;
class FJsonObject;
class FJsonValue;

/**
 * events.watch 的一种事件来源（2.15.0）：步骤上一个字段对应一个来源（`track`、`luaFn`），
 * 委托和日志是录像带本身就会的（GameTestEventWatch），这里放的是要每帧推一下的来源。
 *
 * 为什么做成注册表：碰杯测试要的「事件」五花八门——C++ 委托、日志行、某个 Lua 值变了、某个 Lua 函数被调了——
 * 以后还会有（网络消息、GAS 标签变化），每种一个文件登记进来，events.watch 和录像带都不用改。
 * 只在游戏线程用；Start 时校验参数，出错整步失败、不留半截。
 */
class GAMETEST_API IGameTestEventSource
{
public:
	virtual ~IGameTestEventSource() = default;

	/** 步骤上的字段名（`track`、`luaFn`），也是注册表的键。 */
	virtual FName GetKey() const = 0;

	/** 一句中文说明（动作表、gt.actions）。 */
	virtual FString GetSummary() const = 0;

	/** 开始给这卷录像带记。InJson 是这个字段的值。成功时 OutSummary 写一句「开始记什么」。 */
	virtual bool Start(const FString& InWatch, const TSharedPtr<FJsonValue>& InJson, FGameTestFlowContext& InContext, FString& OutSummary, FString& OutError) = 0;

	/** 每帧（run 观察者调）：采样、取回缓冲里的事件。没有在记的什么都不做。 */
	virtual void Tick(FGameTestFlowContext& InContext, double InNowSeconds) = 0;

	/** 停掉这卷的（同名重开、run 结束）。 */
	virtual void Stop(const FString& InWatch) = 0;

	/** 全部停掉。 */
	virtual void StopAll() = 0;

	/** 写法检查（gt.validate）：不开游戏能查的。 */
	virtual void Validate(const TSharedPtr<FJsonValue>& InJson, class FGameTestDiagSink& InSink) const {}
};

class GAMETEST_API GameTestEventSources
{
public:
	static TGameTestRegistry<IGameTestEventSource>& Get();

	/** 每帧推一下全部来源。 */
	static void TickAll(FGameTestFlowContext& InContext, double InNowSeconds);

	/** 停掉这卷在各来源里的记录（录像带同名重开时调）。 */
	static void UnbindWatch(const FString& InWatch);

	/** 全部停掉（run 结束时调）。 */
	static void UnbindAll();
};
