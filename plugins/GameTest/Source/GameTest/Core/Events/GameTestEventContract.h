// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FGameTestDiagSink;
class FJsonObject;

/**
 * 事件契约 `_events.json`（2.15.0，X8）：场景根下，写「这类玩法会发哪些事件、每个事件带什么字段」。
 *
 * ```json
 * { "Clink": { "note": "碰杯玩法", "events": { "StateChanged": { "fields": { "from": "string", "to": "string" } }, "Ready": {} } } }
 * ```
 *
 * 碰杯测试里 Agent 反复猜事件名、猜日志格式：把约定写成一份文件，events.watch 写 `contract: "Clink"` 后，
 * 写错事件名、读不存在的字段在 validate 就报出来，运行时等一个契约里没有的事件也直接失败，不干等到超时。
 */
namespace GameTestEventContract
{
	/** 文件名（场景根下）。 */
	GAMETEST_API const TCHAR* FileName();

	/** 读一份契约：`OutEvents` = {事件名: {fields?, note?}}。文件不在、契约名不在都返回 false 并写原因。 */
	GAMETEST_API bool Find(const FString& InScenarioRoot, const FString& InContract, TSharedPtr<FJsonObject>& OutEvents, FString& OutError);

	/** 契约里的事件名。 */
	GAMETEST_API TArray<FString> EventNames(const TSharedPtr<FJsonObject>& InEvents);

	/** 这个事件的字段名（没写 fields 时为空：不查字段）。 */
	GAMETEST_API TArray<FString> FieldNames(const TSharedPtr<FJsonObject>& InEvents, const FString& InEvent);

	/**
	 * 写法检查用的作用域：脚本里 events.watch 的 as → 契约事件表。按步骤顺序喂进来（events.watch 先，events.wait 后）。
	 * 只认同一个脚本里写的；跨子脚本的不查（运行时还会查一遍）。
	 */
	class GAMETEST_API FScope
	{
	public:
		explicit FScope(const FString& InScenarioRoot) : ScenarioRoot(InScenarioRoot) {}

		/** 看一条步骤：events.watch 记下契约，events.wait / events.expect 查名字和 @e.data 字段。 */
		void Check(const FJsonObject& InStep, FName InAction, FGameTestDiagSink& InSink);

	private:
		FString ScenarioRoot;
		TMap<FString, TSharedPtr<FJsonObject>> Watches;
	};
}
