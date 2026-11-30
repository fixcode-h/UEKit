// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Script/GameTestValue.h"

class UObject;

/**
 * 记下一次 run 里发生过的事件（2.10.0 `events.watch`）：瞬间的状态（「就绪」同一帧就过去了）用条件等不到，
 * 先挂上监听、之后断言「发生过」「顺序对」。两种来源：
 * - 对象的动态多播委托（`obj` + `events: ["OnReady"]`），GameTest 持有接收者的强引用；
 * - 日志行（`log: ["Ready", "Start"]`，包含即算），项目只打日志的事件也能用。
 * 读：取值来源 `@events.<名字>` = {count, seq: [事件名…], last, counts: {事件名: 次数}}。
 * run 结束（含中止）时全部解绑。只在游戏线程绑 / 解绑 / 读；日志可能从别的线程来，记录加锁。
 */
class GAMETEST_API GameTestEventWatch
{
public:
	/** 绑委托：InEvents 是对象上动态多播委托属性的名字；有一个不存在就整体失败并列出有哪些。 */
	static bool WatchDelegates(const FString& InName, UObject* InObject, const TArray<FString>& InEvents, FString& OutError);

	/** 按日志行包含的文字记（不区分大小写）。 */
	static bool WatchLog(const FString& InName, const TArray<FString>& InPatterns, FString& OutError);

	/** 记一次（接收者回调用）。 */
	static void Note(const FString& InName, const FString& InEvent);

	/** 当前记录；没有这个名字时返回 false。 */
	static bool Read(const FString& InName, FGameTestValue& OutValue);

	/** 已有的监听名（报「没有这个监听」时列出来）。 */
	static TArray<FString> Names();

	/** 全部解绑、清空（run 结束时调）。 */
	static void Reset();
};
