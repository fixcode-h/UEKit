// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Script/GameTestRegistry.h"

class FJsonObject;
class FJsonValue;
struct FGameTestStepFailure;
struct FGameTestStepRecord;

/**
 * 分诊的输入（2.13.0，T1）：失败的那条记录和现场。常用的几样先取出来，各类别不用各自翻 payload。
 */
struct GAMETEST_API FGameTestTriageInput
{
	const FGameTestStepRecord& Record;
	/** 失败现场（失败目录、脚本上下文）；单独调用分诊（单测）时为空。 */
	const FGameTestStepFailure* Failure = nullptr;
	/** 动作名（`click`、`obj.call`…）。 */
	FString Action;
	/** 错误码：payload.code，没有时取 payload.ref.code；都没有为空。 */
	FString Code;
	FString Message;
	/** payload.scriptErrors.last（这一步期间最后一条 Lua 报错或错误日志）；没有为空。 */
	FString LastScriptError;

	explicit FGameTestTriageInput(const FGameTestStepRecord& InRecord, const FGameTestStepFailure* InFailure);
};

/** 分诊结果：写进记录的 `payload.triage`。 */
struct GAMETEST_API FGameTestTriageResult
{
	/** 类别名（env / locate / timeout / value / script / crash / other）。 */
	FString Category;
	/** 一句话：为什么归到这一类。 */
	FString Why;
	/** 下一步怎么办（给 Agent 和人看，中文，能直接照做）。 */
	FString Next;
	/** 屏上相近的控件（locate，最多 5 个）：`{name, class, text?, owner?, path, diff, score, ref?}`。 */
	TArray<TSharedPtr<FJsonValue>> Candidates;
	/** 候选替换的是这一步的哪个参数（target / obj / widget / object）：面板把候选的 ref 转成改这个参数的 edits。 */
	FString Field;
	/** 值不对时（value）：`{path, actual, say?}`。 */
	TSharedPtr<FJsonObject> Value;

	TSharedRef<FJsonObject> ToJson() const;
};

/**
 * 一种失败类别（`docs/game-test-script.md` 第 14 节扩展点）：认不认这条失败、认了填什么。
 * 一种一个文件（`Core/Triage/GameTestTriage<类别>.cpp`），登记进 FGameTestTriageRegistry；
 * 面板 `ue/web/sections/uekit/gt-run/fail-category.ts` 有同名的一份（显示名、颜色），名字要一致。
 */
class GAMETEST_API IGameTestFailTriage
{
public:
	virtual ~IGameTestFailTriage() = default;
	/** 类别名，也是注册表的键。 */
	virtual FName GetKey() const = 0;
	/** 小的先问（环境、崩溃比「超时」更能说明问题：失焦导致的超时该算环境）。 */
	virtual int32 Priority() const = 0;
	virtual bool Matches(const FGameTestTriageInput& InInput) const = 0;
	/** 认了之后填 Why / Next，需要时找候选（只在游戏线程，世界可能已经没了）。 */
	virtual void Fill(const FGameTestTriageInput& InInput, FGameTestTriageResult& OutResult) const = 0;
};

/** 用函数拼一个类别（各类别文件里一行登记，不必每个类别写一个类）。 */
class GAMETEST_API FGameTestTriageFn final : public IGameTestFailTriage
{
public:
	using FMatchFn = TFunction<bool(const FGameTestTriageInput&)>;
	using FFillFn = TFunction<void(const FGameTestTriageInput&, FGameTestTriageResult&)>;

	FGameTestTriageFn(FName InKey, int32 InPriority, FMatchFn InMatch, FFillFn InFill)
		: Key(InKey), Order(InPriority), MatchFn(MoveTemp(InMatch)), FillFn(MoveTemp(InFill))
	{
	}

	virtual FName GetKey() const override { return Key; }
	virtual int32 Priority() const override { return Order; }
	virtual bool Matches(const FGameTestTriageInput& InInput) const override { return MatchFn ? MatchFn(InInput) : false; }
	virtual void Fill(const FGameTestTriageInput& InInput, FGameTestTriageResult& OutResult) const override
	{
		if (FillFn)
		{
			FillFn(InInput, OutResult);
		}
	}

private:
	FName Key;
	int32 Order = 0;
	FMatchFn MatchFn;
	FFillFn FillFn;
};

class GAMETEST_API FGameTestTriageRegistry
{
public:
	static TGameTestRegistry<IGameTestFailTriage>& Get();
};

namespace GameTestTriage
{
	/** 按优先级找第一个认的类别填结果；都不认记 other。 */
	GAMETEST_API FGameTestTriageResult Classify(const FGameTestTriageInput& InInput);

	/** 分诊一条失败记录：结果写进 payload.triage（附近对象另写 nearby.json，见 GameTestTriageNearby）。 */
	GAMETEST_API void Analyze(FGameTestStepRecord& InOutRecord, const FGameTestStepFailure* InFailure);

	/** 记录里的类别（payload.triage.category）；没有分诊过为空。 */
	GAMETEST_API FString CategoryOf(const FGameTestStepRecord& InRecord);

	/** payload 里的一个对象字段（`scriptErrors`、`cond`…）；没有或类型不对返回空。 */
	GAMETEST_API TSharedPtr<FJsonObject> PayloadObject(const FGameTestStepRecord& InRecord, const TCHAR* InField);
}
