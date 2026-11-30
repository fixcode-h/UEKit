// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Misc/DateTime.h"

class FJsonObject;
class FJsonValue;
struct FGameTestScript;

/** 脚本要不要 GameTest 管 PIE（2.10.0，脚本顶层 `pie`）。 */
enum class EGameTestPieMode : uint8
{
	/** 预备段最前面插「确保游戏在跑」（默认）。 */
	Auto,
	/** 脚本自己写 pie.start / level.load（多人、独立窗口、先切关卡的）。 */
	Manual,
	/** 不要游戏世界（只有 editor.* 的编辑器工具测试）。 */
	None,
};

/** PIE 已经在跑时什么情况下重开（`pie.fresh`）。 */
enum class EGameTestPieFresh : uint8
{
	/** 面板编译 Lua、导表等产物比这次 PIE 新就重开（默认）。 */
	Code,
	/** 每次都重开，拿干净环境。 */
	Always,
	/** 有就沿用。 */
	Never,
};

/**
 * 这一次 run 的 PIE 计划：脚本顶层 `pie` 盖在运行配置的 `pie`（项目默认）上，再按脚本内容自动判断。
 * 只描述「要什么」，真去开、停 PIE 的是 `pie.ensure` 动作（Editor/GameTestHandlersPie.cpp）。
 */
struct GAMETEST_API FGameTestPiePlan
{
	EGameTestPieMode Mode = EGameTestPieMode::Auto;
	/** 为什么是这个 Mode（「脚本里写了 pie.start」），进报告和日志，人和 Agent 一眼看懂为什么没自动开。 */
	FString Why;
	/** 空 = 编辑器当前关卡。 */
	FString Map;
	/** viewport / new；空 = 运行配置的 pieWindow。 */
	FString Window;
	EGameTestPieFresh Fresh = EGameTestPieFresh::Code;
	/** 项目自己的就绪信号（统一条件，和 wait until=cond 同一套写法）；没写为空。 */
	TSharedPtr<FJsonObject> ReadyWhen;

	TSharedPtr<FJsonObject> ToJson() const;
};

/** `pie` 字段的解析、自动判断和要插的步骤。纯逻辑，不碰编辑器，单测能直接调。 */
class GAMETEST_API GameTestPiePlan
{
public:
	/**
	 * 校验 `pie` 的写法：脚本顶层可以是 "auto" / "manual" / "none" 或对象 {mode, map, window, fresh, readyWhen}；
	 * 运行配置（bInProjectDefaults）只认对象、不认 mode（要不要 PIE 是每份脚本自己的事）。
	 */
	static bool Validate(const TSharedPtr<FJsonValue>& InValue, bool bInProjectDefaults, FString& OutError);

	/**
	 * 合出这次的计划。InScriptPie：脚本顶层的 `pie`（没写为空）；InDefaults：运行配置的 `pie`；
	 * InRunParams：gt.run 的 params（找 `map`）。脚本里自己写了 pie.start / level.load 视为 manual，只有 editor.* 视为 none。
	 */
	static FGameTestPiePlan Resolve(const FGameTestScript& InScript, const TSharedPtr<FJsonValue>& InScriptPie, const TSharedPtr<FJsonObject>& InDefaults, const TSharedPtr<FJsonObject>& InRunParams);

	/** 插在预备段最前面的步骤：「确保游戏在跑」，写了 readyWhen 再加一步「等游戏就绪」。Mode 不是 Auto 时为空。 */
	static TArray<TSharedPtr<FJsonObject>> MakeSteps(const FGameTestPiePlan& InPlan);

	static const TCHAR* ModeToString(EGameTestPieMode InMode);
	static const TCHAR* FreshToString(EGameTestPieFresh InFresh);
	static bool ParseFresh(const FString& InText, EGameTestPieFresh& OutFresh);

	/** 插入的步骤的 action 名（预期换世界的判断也认它）。 */
	static const TCHAR* EnsureAction();
};

/**
 * 进程里的 PIE 状态（2.10.0）：这次 PIE 什么时候开的、项目产物（Lua 编译、导表）什么时候更新的。
 * PIE 开始时间由子系统订阅编辑器的 PostPIEStarted 记；产物时间由面板编译 / 导表完成后调 `gt.artifacts` 记。
 * 只在游戏线程读写。
 */
class GAMETEST_API GameTestPieState
{
public:
	static void NotePieStarted();
	static void NotePieEnded();

	/** 面板告诉我们产物更新了（InKind：lua / tables / code…；InAtUtc 为空用现在）。 */
	static void NoteArtifacts(const FString& InKind, const FDateTime& InAtUtc);

	/** 这次 PIE 开始后产物有没有更新过（PIE 开始时间不知道时按没更新算）。OutWhat 写「Lua 编译 08:44:06」。 */
	static bool IsStale(FString& OutWhat);

	/** PIE 开始时间；不知道时返回 false。 */
	static bool GetPieStartedAt(FDateTime& OutUtc);

	/** health / job 里的 `pie` 段：running、startedAtUtc、artifacts、stale。 */
	static TSharedPtr<FJsonObject> ToJson(bool bInRunning);
};
