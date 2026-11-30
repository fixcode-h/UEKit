// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Flow/GameTestDebugOptions.h"

class FJsonObject;

/**
 * 场景根目录下的一份场景（列举结果的一项）。
 *
 * 解析失败的场景**也在清单里**，只是 `ParseError` 非空——静默跳过会让"我明明写了这个文件"
 * 变成一个查不出来的问题。窗口与 `gt.scenarios` 用的是同一份扫描结果。
 */
struct GAMETEST_API FGameTestScenarioInfo
{
	FString Name;
	/** 相对场景根目录的路径（`pie/showcase-smoke.json`），也是 `gt.run` 要的值。 */
	FString RelativePath;
	FString AbsolutePath;
	FString Note;
	int32 StepCount = 0;
	/** 作者维护的内容版本；没写为 0。 */
	int32 Revision = 0;
	/** 作者的标签：`gt.run tag=` 按它批量运行。 */
	TArray<FString> Tags;
	/** 非空表示这份文件解析或校验没过；此时除路径外的字段都是尽力而为。 */
	FString ParseError;
};

/**
 * 一份要跑的场景：步骤和跑法。`gt.run`、批量运行、`gt.resolve` 都从这里拿，读文件的规则只有一份。
 * 临时步骤（`gt.run steps`）也装进它，只是 `Scenario` 为空。
 */
struct GAMETEST_API FGameTestScenarioRun
{
	TArray<TSharedPtr<FJsonObject>> Steps;
	/** 整份场景（从文件读的才有）：params、vars、objects、guards 和块都从这里解析；临时步骤为空。 */
	TSharedPtr<FJsonObject> Json;
	/** gt.run 的 params（覆盖场景 params 的默认值）。 */
	TSharedPtr<FJsonObject> Params;
	/** gt.run 的 from / to / breakpoints / pauseOnFail。 */
	FGameTestDebugOptions Debug;
	FString Name;
	/** 相对场景根的路径（`/` 分隔）；临时步骤为空。 */
	FString Scenario;
	/** 按表跑的那一行（2.13.0）：进报告和历史，历史按「场景#行」分开记。普通运行为空。 */
	FString Row;
	int32 Revision = 0;
	/** 场景自己的步间隔；-1 表示按设置。 */
	int32 StepDelayMs = -1;
	/** 场景自己的 UI 等待上限（毫秒，0 = 不限）；-1 表示按项目运行配置和设置。 */
	int32 UiWaitTimeoutMs = -1;
	/** 场景自己的点击方式（code / pointer）；空表示按运行配置。 */
	FString ClickVia;
	/** 场景顶层的 `move`（move 步骤的默认设置，盖在运行配置的 move 段上）；没写时为空。 */
	TSharedPtr<FJsonObject> Move;
	/** 场景写了 `"setup": false`：不跑运行配置里的前置步骤（专门测新号、测引导本身的场景）。 */
	bool bSkipSetup = false;
	/** 场景顶层的 `skipIf`（`false` 整个场景都照做，或对象覆盖运行配置的同名段）；没写时为空。 */
	TSharedPtr<FJsonValue> SkipIf;
	/** 这一次运行「全部照做」（`gt.run ignoreSkipIf`）：忽略所有跳过条件。 */
	bool bIgnoreSkipIf = false;
<<<<<<< HEAD
	/** 失败后自动原样再跑几次（2.13.0，`gt.run rerunOnFail`，0–3）；-1 表示按运行配置（批量默认 1、单跑 0）。 */
	int32 RerunOnFail = -1;
	/** 第几次跑、第一次的 runId（2.13.0，自动重跑时子系统填）。 */
	int32 Attempt = 1;
	FString FirstRunId;
=======
	/** 这一次用的种子（`gt.run seed`，2.13.0）：盖过运行配置的 randomSeed，「用同一种子重跑」传它。 */
	TOptional<int32> Seed;
>>>>>>> origin/dev
};

/**
 * 场景文件的顶层校验与取用。
 *
 * 放在算法层是为了能单测：门禁错了的代价是"整份配置写了一晚上却什么都没跑"，
 * 而它本身是纯数据判断，不需要引擎。
 */
class GAMETEST_API GameTestScenario
{
public:
	/**
	 * 当前支持的场景格式版本；场景里写更高的版本会被明确拒绝。
	 * 2：click / type 默认走真实输入（指针、按键），旧的按控件类的代码级操作要写 `via: "code"`。
	 * 3：脚本（块、变量、表达式、守护、call），见 docs/game-test-script.md。
	 * 4（2.0.0）：对象引用（类 + 唯一标识组），见 docs/game-test-ref.md。
	 * 5（2.1.0）：属性路径 v5（`@.X`、`@/子控件.X`、`@#Lua字段`、`@:状态`）。只认 5：旧版报 schema_old，不做迁移（用户定），按新写法重写。
	 */
	static constexpr int32 SupportedSchemaVersion = 5;

	/** 场景文件的 kind 取值。 */
	static const TCHAR* GetKind()
	{
		return TEXT("gametest-scenario");
	}

	/**
	 * 校验顶层字段：`kind`、`schemaVersion`、非空 `steps`。
	 * 失败时 OutErrors 是字段级诊断（可多条）。
	 */
	static bool Validate(const TSharedPtr<FJsonObject>& InJson, TArray<FString>& OutErrors);

	/** 取步骤数组（每条是原始 JSON，交给动作表解析）。校验不通过时返回 false。 */
	static bool CollectSteps(const TSharedPtr<FJsonObject>& InJson, TArray<TSharedPtr<FJsonObject>>& OutSteps, TArray<FString>& OutErrors);

	/** 取场景名；没有就退回给定的备选（通常是文件名）。 */
	static FString GetName(const TSharedPtr<FJsonObject>& InJson, const FString& InFallback);

	/** 取 `revision`（作者维护的内容版本）；缺省或不是正数时为 0。 */
	static int32 GetRevision(const TSharedPtr<FJsonObject>& InJson);

	/** 取 `tags`；缺省、类型不对或是空串时返回空数组（元素会去空白、丢空项）。 */
	static TArray<FString> GetTags(const TSharedPtr<FJsonObject>& InJson);

	/**
	 * 递归扫描场景根目录下全部 `.json`，按 `RelativePath` 排序返回。
	 *
	 * 目录不存在时返回空数组（调用方据此给出"场景目录在哪"的提示），不是错误。
	 */
	static TArray<FGameTestScenarioInfo> ScanDirectory(const FString& InRootDir);

	/**
	 * 读一份场景准备运行：`InPath` 相对场景根（也接受绝对路径）。校验、旧格式兼容都做完，
	 * 失败时 OutError 带上文件名和字段级原因。
	 */
	static bool LoadForRun(const FString& InRootDir, const FString& InPath, FGameTestScenarioRun& OutRun, FString& OutError);

	/** 带某个 tag 的场景（相对路径，按路径排序）；tag 比较忽略大小写。解析失败的也列出来，跑的时候如实报错。 */
	static TArray<FString> FindByTag(const FString& InRootDir, const FString& InTag);
};
