// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Script/GameTestValue.h"

class UObject;

/** 录像带里的一条事件（2.15.0）。 */
struct GAMETEST_API FGameTestEventRecord
{
	/** 这卷录像带里的序号，从 1 起；被挤掉的也占号，所以序号不连续时说明中间丢了。 */
	int32 N = 0;
	/** 事件名：委托名、日志的 name（没写时是那段文字）、采样的 name、Lua 函数名。 */
	FString Name;
	/** 发生时刻（FPlatformTime::Seconds，和步骤开始时刻比用）。 */
	double At = 0.0;
	/** 引擎帧号（GFrameCounter）：同一帧连发的事件看得出来。 */
	uint64 Frame = 0;
	/** 发生时在跑哪一步（步骤 id，没写 id 时是动作名）；在步骤之间发生的为空。 */
	FString Step;
	/** 事件数据：日志 kv 解析出的字段、委托参数、采样的 {from, to}、Lua 函数参数。没有数据时是空 Map。 */
	FGameTestValue Data;
};

/** events.watch 的选项（2.15.0）。 */
struct GAMETEST_API FGameTestEventWatchOptions
{
	/** 最多留几条（默认 500，上限 5000）；被挤掉的计进 dropped。 */
	int32 Keep = 500;
	/** 这次 run 的产物目录：run 结束时整卷写进 events/<as>.jsonl。为空时不写。 */
	FString RunDir;
	/** 契约里的事件名（`_events.json`），validate 按它查字段；运行时只记进报告。 */
	FString Contract;
};

/** 日志来源的一条规则（2.15.0）：`"log": ["文字"]` 或 `{"has", "name", "fields"}`。 */
struct GAMETEST_API FGameTestLogPattern
{
	FString Has;
	/** 事件名，没写用 Has。 */
	FString Name;
	/** 数据怎么解析：空 = 不解析；`kv` = 按 `键=值` 拆；`regex` = 按 Regex 的捕获组，名字在 Names。 */
	FString Fields;
	FString Regex;
	TArray<FString> Names;
};

/**
 * 事件录像带（2.10.0 `events.watch`，2.15.0 起记数据、时间、步骤，按游标找）。
 *
 * 状态类测试的根本问题是「等待开始前状态已经变过了」：轮询只能看到「现在」，2 秒的瞬态、同一帧的就绪都会漏。
 * 所以先挂监听，从那一刻起把每条事件按顺序记下来；后面的 events.wait / events.expect / 守护的 event 判断
 * 都从录像带里按游标找，等待开始前发生的也算数。
 *
 * 来源：对象的动态多播委托（带参数）、日志行（可按 `键=值` 解析出数据）、每帧采样的值变化、Lua 函数调用。
 * 后两种在 `Sources/` 下按注册表扩展（IGameTestEventSource），每帧由 run 观察者调 Tick。
 *
 * 读：取值来源 `@events.<名字>` = {count, seq, counts, last, lastData, cursor, dropped, items}。
 * run 结束（含中止）时全部解绑、写文件。只在游戏线程绑 / 解绑 / 找；日志可能从别的线程来，记录加锁。
 */
class GAMETEST_API GameTestEventWatch
{
public:
	/** run 开始：记下起点（atMs 从这里算），清掉上一次的。 */
	static void BeginRun(double InNowSeconds);

	/** 新开一卷（同名的清空重来、原来的绑定解掉）。 */
	static void Open(const FString& InName, const FGameTestEventWatchOptions& InOptions);

	/** 这卷在不在。 */
	static bool Has(const FString& InName);

	/** 绑委托：InEvents 是对象上动态多播委托属性的名字；有一个不存在就整体失败并列出有哪些。参数随事件记进 data。 */
	static bool WatchDelegates(const FString& InName, UObject* InObject, const TArray<FString>& InEvents, FString& OutError);

	/** 按日志行包含的文字记（不区分大小写）。GameTest、UELink 自己的日志不算（挂监听时自己打的那行不会把计数加 1）。 */
	static bool WatchLog(const FString& InName, const TArray<FGameTestLogPattern>& InPatterns, FString& OutError);

	/** 记一条（任何线程都可以调）。 */
	static void Note(const FString& InName, const FString& InEvent, const FGameTestValue& InData);

	/** 旧接口：不带数据。 */
	static void Note(const FString& InName, const FString& InEvent);

	/** 步骤开始（执行器调）：事件的 step 字段、`from: step:<id>` 用。 */
	static void NoteStepStart(const FString& InStepKey, double InNowSeconds);

	/** 这一步最近一次开始的时刻；没开始过返回 false。 */
	static bool StepStartedAt(const FString& InStepKey, double& OutSeconds);

	/** 当前记录（`@events.<名字>`）；没有这个名字时返回 false。 */
	static bool Read(const FString& InName, FGameTestValue& OutValue);

	/** 录像带的一份拷贝（找、断言、写报告用）。InFromN 之后的（序号大于它）。 */
	static bool Records(const FString& InName, int32 InFromN, TArray<FGameTestEventRecord>& OutRecords);

	/** 游标（默认游标 InConsumer 为空；守护用 `guard:<id>`）：已处理到的序号。 */
	static int32 GetCursor(const FString& InName, const FString& InConsumer = FString());
	static void SetCursor(const FString& InName, int32 InN, const FString& InConsumer = FString());

	/** 最早还留着的序号（之前的已被挤掉）；空卷返回最后一个序号 + 1。 */
	static int32 OldestN(const FString& InName);

	/** 最后一条的序号（还没有事件时是 0）：`from: now` 用。 */
	static int32 LastN(const FString& InName);

	/** 这卷的选项（契约名、产物目录）；没有这卷返回 false。 */
	static bool GetOptions(const FString& InName, FGameTestEventWatchOptions& OutOptions);

	/** 已有的监听名（报「没有这个监听」时列出来）。 */
	static TArray<FString> Names();

	/** 一条事件 → JSON（报告、回包、文件）：{n, name, atMs（从 run 开始算）, frame, step?, data}。 */
	static TSharedRef<class FJsonObject> RecordToJson(const FGameTestEventRecord& InRecord);

	/** run 起点（秒）。 */
	static double RunStartSeconds();

	/** 报告用的摘要 `{<as>: {count, dropped, file?}}`，同时把整卷写进 RunDir/events/<as>.jsonl。 */
	static TSharedPtr<class FJsonObject> FlushToFiles();

	/** 全部解绑、清空（run 结束时调）。 */
	static void Reset();
};
