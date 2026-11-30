// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FGameTestFlowContext;
class FJsonObject;
class FJsonValue;
struct FGameTestStepRecord;

/** 这一步想找的东西（从步骤的引用里读出来，找候选、写差别说明用）。 */
struct GAMETEST_API FGameTestLocateWant
{
	/** 对象的类（`WBP_Bag`，去掉路径和 `_C`）；部件写法时是外层对象的类。 */
	FString Class;
	/** 部件名（`{obj, part}` 的 part，取最后一段）；不是部件写法时为空。 */
	FString Part;
	/** ident 里要求的文字（`@:text` / `.Text` 等于的值）；没写为空。 */
	FString Text;
	/** ident 里要求的名字（`@:name`）；没写为空。 */
	FString Name;
	/** 引用是从这一步的哪个参数读到的（target / obj / widget / object）；从 payload.ref 读到时为空。 */
	FString Field;

	bool IsEmpty() const { return Class.IsEmpty() && Part.IsEmpty() && Text.IsEmpty() && Name.IsEmpty(); }
	/** 「WBP_Bag 里的 BtnUse（文字「使用」）」。 */
	FString Describe() const;
};

/**
 * 对象没找到 / 找到多个时，在屏上找「相近的」控件（2.13.0，A1）：同类、同文字、同名，最多 InMax 个，
 * 每个带推荐的引用（GameTestRefFor，和面板「选对象」出的一样）和差在哪。
 *
 * 只读，只在游戏线程上用。Agent 拿到候选可以直接套，省掉一次 look screen 和一次猜。
 */
namespace GameTestLocateCandidates
{
	/** 从步骤的 target / obj（三种引用写法、部件写法）读出想找什么；读不出返回 false。 */
	GAMETEST_API bool ReadWant(const FGameTestStepRecord& InRecord, FGameTestFlowContext* InContext, FGameTestLocateWant& OutWant);

	/** 给控件打分：类 / 部件名对 +3、文字一样 +3（相近 +1）、名字一样 +2、在要求的界面里 +1。纯逻辑，可单测。 */
	GAMETEST_API int32 Score(const FGameTestLocateWant& InWant, const FString& InClass, const FString& InName, const FString& InText, const FString& InOwner, TArray<FString>& OutDiff);

	/** 屏上的候选（按分数从高到低），每个 `{name, class, text?, owner?, path, diff, score, ref?}`。 */
	GAMETEST_API TArray<TSharedPtr<FJsonValue>> Find(const FGameTestLocateWant& InWant, FGameTestFlowContext* InContext, int32 InMax = 5);

	/** 类名规范化：去掉路径、`.` 前缀和 `_C` 后缀（`/Game/UI/WBP_Bag.WBP_Bag_C` → `WBP_Bag`）。 */
	GAMETEST_API FString NormalizeClass(const FString& InClass);
}
