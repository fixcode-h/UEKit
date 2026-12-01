// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Events/GameTestEventWatch.h"

class FGameTestDiagSink;
class FGameTestFlowContext;
class FJsonObject;
class FJsonValue;
struct FGameTestExprScope;

/**
 * 要找的一种事件（2.15.0）：`"Ready"`（只看名字）或 `{"name": …, "match": 统一条件}`。
 * events.wait 的 name / match、seq / none 的每一项、守护 event 判断都解析成它，比法只写一份。
 */
struct GAMETEST_API FGameTestEventMatcher
{
	/** 事件名，任一对上就算；空 = 名字不限。 */
	TArray<FString> Names;
	/** 统一条件，在 `@e` = 这条事件下求值；空 = 不看数据。 */
	TSharedPtr<FJsonObject> Match;

	bool IsEmpty() const { return Names.Num() == 0 && !Match.IsValid(); }

	/** 给人看的一句（「StateChanged 且 @e.data.to == "Opening"」）。 */
	FString Describe() const;
};

/**
 * 事件和条件之间的胶水：`@e` 指向哪条事件、一条事件对不对得上、守护消费到哪。
 * 只在游戏线程用（条件求值本来就只在游戏线程）。
 */
namespace GameTestEventMatch
{
	/** `@e` 当前指向的事件（比对时设）；不在比对中为空。 */
	GAMETEST_API const FGameTestEventRecord* Current();

	/** 比对期间把 `@e` 指到一条事件，出作用域还原（可嵌套）。 */
	struct GAMETEST_API FScope
	{
		explicit FScope(const FGameTestEventRecord& InRecord);
		~FScope();

	private:
		const FGameTestEventRecord* Previous = nullptr;
	};

	/** 一条事件 → `@e` 的值：{n, name, atMs, frame, step, data}。 */
	GAMETEST_API FGameTestValue ToValue(const FGameTestEventRecord& InRecord);

	/**
	 * 读一项：字符串 = 事件名；对象 = {name（字符串或数组）, match}。
	 * 步骤上 name / match 是平铺写的，传整个步骤对象就行（多出的字段不管）。
	 */
	GAMETEST_API bool Parse(const TSharedPtr<FJsonValue>& InJson, FGameTestEventMatcher& OutMatcher, FString& OutError);
	GAMETEST_API bool ParseObject(const FJsonObject& InJson, FGameTestEventMatcher& OutMatcher, FString& OutError);

	/** 读数组（seq / none）：每项一个 Parse；字符串也当只有一项。 */
	GAMETEST_API bool ParseList(const TSharedPtr<FJsonValue>& InJson, TArray<FGameTestEventMatcher>& OutMatchers, FString& OutError);

	/** 写法检查：name 的类型、match 是统一条件。 */
	GAMETEST_API void Validate(const TSharedPtr<FJsonValue>& InJson, const FGameTestExprScope& InScope, FGameTestDiagSink& InSink);

	/**
	 * 事件动作的写法检查（gt.validate）：events.watch 的 log / track / luaFn / keep，events.wait / events.expect 的
	 * name、match、seq、none、count、from。按统一条件查 match（@e 不在这时求值）。
	 */
	GAMETEST_API void ValidateStep(const FJsonObject& InStep, FName InAction, const FGameTestExprScope& InScope, FGameTestDiagSink& InSink);

	/** 这条事件对不对得上（只读求值）。对不上时 OutWhy 写最后一次 match 的原因（报告里看为什么没认）。 */
	GAMETEST_API bool Matches(const FGameTestEventRecord& InRecord, const FGameTestEventMatcher& InMatcher, FGameTestFlowContext& InContext, FString* OutWhy = nullptr);

	/** 从 InFromN 之后找第一条对得上的。 */
	GAMETEST_API bool FindFirst(const FString& InWatch, int32 InFromN, const FGameTestEventMatcher& InMatcher, FGameTestFlowContext& InContext, FGameTestEventRecord& OutRecord);

	//~ 消费者（守护的 event 判断）--------------------------------------------

	/** 当前是谁在看（守护 Poll 时是 `guard:<id>`）；空 = 默认游标，只看不消费。 */
	GAMETEST_API FString CurrentConsumer();

	struct GAMETEST_API FConsumerScope
	{
		explicit FConsumerScope(const FString& InConsumer);
		~FConsumerScope();

	private:
		FString Previous;
	};

	/** event 判断成立时记下「这个消费者看到了第 N 条」，等 Commit 时才真的移游标（守护的 when 成立 ≠ 已经处理）。 */
	GAMETEST_API void NotePending(const FString& InConsumer, const FString& InWatch, int32 InN);

	/** 守护开始处理：把它看到的那几条标成处理过（下次不再触发同一条）。 */
	GAMETEST_API void Commit(const FString& InConsumer);

	/** run 结束清空。 */
	GAMETEST_API void Reset();
}
