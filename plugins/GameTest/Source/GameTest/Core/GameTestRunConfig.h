// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Script/GameTestScriptOptions.h"

class FJsonObject;
class FJsonValue;
struct FGameTestGuardDef;

/**
 * 项目级的运行配置：场景根下的 `_settings.json`，跟着项目文档走（和场景一样进版本管理、全组共用），
 * 不放 UE 的 Config —— 面板 GameTest 页「运行设置」读写它（`gt.config`）。
 *
 * ```json
 * { "uiWaitTimeoutMs": 0, "uiStepGapMs": 1000, "clickVia": "code", "pieWindow": "viewport", "randomSeed": 42, "timeScale": 1,
 *   "setup": [ { "action": "console", "command": "gm.ResetGuide" } ],
 *   "move": { "fallback": "none", "teleportCommand": "gm.Goto {x} {y} {z}", "hotkeys": true },
 *   "guards": [ { "id": "b1", "when": { "obj": { "class": "WBP_Notice" }, "prop": ":onScreen" },
 *                 "do": [ { "action": "obj.close", "obj": { "class": "WBP_Notice" } } ] } ],
 *   "allowLuaInvoke": true, "allowLuaInCond": false, "maxCallDepth": 8,
 *   "identRules": [ { "class": "WBP_BagSlot", "ident": ["@item.Data.ItemId"] } ],
 *   "closeRules": [ { "class": "WBP_Shop", "how": [ { "by": "call", "function": "CloseShop" } ] } ],
 *   "refDefaults": { "many": "error", "ignoreCase": true, "tol": { "float": 0.001, "vector": 10 }, "closeVerifyMs": 2000 },
 *   "allowDestroy": false,
 *   "skipIf": { "enabled": true, "settleMs": 300, "verify": true, "verifyTimeoutMs": 5000 } }
 * ```
 *
 * 1.9.0 起 `blockers`（阻挡界面）换成了 `guards`（守护，见 docs/game-test-script.md 第 5 节）：读到只有 blockers 的旧文件时
 * 在内存里改写成 guards，Load 顺手把文件改写掉（原文件存 .bak）。
 * 面板和别的工具往这个文件里加的字段（`api`…）原样保留；2.0.0 起 1.x 的 `itemKeys` / `objectKeys` 报 settings_old（不再迁移，按新写法写 identRules）：ToJson 从读到的原文出发，只改认得的字段。
 */
struct GAMETEST_API FGameTestRunConfig
{
	/** UI 等待上限（毫秒，0 = 不限）；-1 表示没写，按项目设置。 */
	int32 UiWaitTimeoutMs = -1;
	/**
	 * 相邻两个 UI 操作之间至少隔多久（毫秒，0 = 不隔）；-1 表示没写，按默认 1000。
	 * 和录制时的手速无关：录制的场景 stepDelayMs 写 0，真人点得快时回放会快到界面还没反应过来。
	 */
	int32 UiStepGapMs = -1;
	/** click 没写 via 时的点击方式：code / pointer / touch（touch 时 drag 也用手指）；空表示默认（code）。 */
	FString ClickVia;
	/** pie.start 没写 window 时开在哪：viewport（选中的视口）/ new（独立窗口）；空表示默认（viewport）。2.5.0 */
	FString PieWindow;
	/** 全局守护（`guards` 原文，已校验）；没写时为空。 */
	TSharedPtr<FJsonValue> Guards;
	/** 解析好的全局守护（开跑时直接用）。 */
	TArray<TSharedRef<FGameTestGuardDef>> ParsedGuards;
	/** allowLuaInvoke / allowLuaInCond / maxCallDepth，对象引用的 identRules / closeRules / refDefaults / allowDestroy。 */
	FGameTestScriptOptions ScriptOptions;
	/** 读到的原文：写回时保留不认识的字段。 */
	TSharedPtr<FJsonObject> Raw;
	/** 这次读的时候把 blockers 改写成了 guards（Load 据此改写文件）；每条怎么改的记在 MigrationNotes。 */
	bool bMigratedBlockers = false;
	TArray<FString> MigrationNotes;
	/** 前置步骤：从场景文件跑时先跑这几步（重置存档、清引导之类的 GM），写法和场景里的步骤一样。 */
	TArray<TSharedPtr<FJsonObject>> Setup;
	/** 每次开跑前用它初始化引擎的全局随机；没写就不固定。 */
	TOptional<int32> RandomSeed;
	/** 全局时间缩放（2.13.0，0.1–20，1 = 不改）：每个游戏世界出现时设一次、run 收尾还原（GameTestDeterminism）。 */
	float TimeScale = 1.0f;
	/**
	 * 每个界面出现时查一次界面规范（2.13.0）：`uiLint: true` 或 `{rules, ignore}`（同 ui.lint 动作）；没写时为空 = 不查。
	 * 只记进报告的 uiLint，不让 run 失败——要卡住的写 ui.lint 步骤。
	 */
	TSharedPtr<FJsonObject> UiLint;
	/**
	 * move 步骤的默认设置和录制快捷键（`fallback`、`teleportCommand`、`radius`、`drive`、`forwardKey`、`hotkeys`），
	 * 原样存成 JSON（校验见 GameTestMove::ValidateDefaults）；没写时为空。
	 */
	TSharedPtr<FJsonObject> Move;
	/**
	 * 已达成就跳过（1.6.0）：`skipIf` 段原样存（`false` 或 `{enabled, settleMs, verify, verifyTimeoutMs}`，
	 * 校验见 GameTestSkipIf::ApplyOptions）；没写时为空，按默认（开、300ms、做完核对 5 秒）。
	 */
	TSharedPtr<FJsonValue> SkipIf;
	/**
	 * 项目默认的 PIE 设置（2.10.0）：`{map, window, fresh, readyWhen}`，脚本顶层的 `pie` 盖在上面
	 * （校验见 GameTestPiePlan::Validate）；没写时为空。
	 */
	TSharedPtr<FJsonObject> Pie;
	/**
	 * 步骤执行期间出现 Lua 报错怎么算（2.10.0）：warn（默认，记进这一步的 payload.scriptErrors，步骤照常）
	 * / fail（这一步判失败）。空表示默认。
	 */
	FString ScriptErrors;
	/**
	 * run 期间编辑器被切到后台怎么办（2.10.0）：record（默认，只记一条环境事件）/ hold（1 秒内把编辑器拉回前台并记警告）。
	 * 空表示默认。
	 */
	FString Focus;
	/**
	 * 跑测试时在游戏画面上标出这一步操作的控件（框 + 第几步、控件名、规则）和点在哪（2.12.0，默认开）。
	 * 只给人看，不进截图、不影响结果。
	 */
	bool bOverlay = true;
	/**
	 * 画面标注整体放大倍数（2.13.3，0.5–3，默认 1）：字、边距、准星一起放大。
	 * 标注已经按屏幕像素画（不再被小视口的 DPI 缩小），大屏、远距离看还嫌小时调大。
	 */
	float OverlayScale = 1.0f;
	/** 画面上控件框的线宽（2.20.0，屏幕像素，0.5–6，默认 1）：只管框，不跟 overlayScale 放大。 */
	float OverlayLineWidth = 1.0f;
	/**
	 * 当前步骤显示在视口外的悬浮运行窗里（2.14.0，默认开）：场景名、第几步、说明，带暂停 / 继续、单步、停止按钮。
	 * false 时画回视口中上方的横幅（2.12.0 的样子）。只给人看，不进截图、不影响结果。
	 */
	bool bStepWindow = true;
	/**
	 * 失败后自动原样再跑几次（2.13.0，M4，0–3）：再跑通过了结论记 flaky「时好时坏」（不算通过），还失败才是 failed。
	 * -1 表示没写：批量运行默认 1、单跑默认 0（单跑时人或 Agent 正看着，自动重跑反而干扰）；gt.run 的 rerunOnFail 优先。
	 */
	int32 RerunOnFail = -1;
	/**
	 * 失败前回放（2.13.0，M5）：`replay: false` 关掉，或 `{fps, seconds, maxWidth}`（默认 2 帧 / 秒、10 秒、宽 640）。
	 * 只在内存里存最近几秒画面，失败才写进失败目录。ReplayRaw 是原文，写回时原样保留。
	 */
	bool bReplay = true;
	int32 ReplayFps = 2;
	int32 ReplaySeconds = 10;
	int32 ReplayMaxWidth = 640;
	TSharedPtr<FJsonValue> ReplayRaw;
	/**
	 * 代码新鲜度兜底（2.15.0，GameTestCodeFreshness）：`codeDirs` 是游戏读的产物目录（相对项目根），
	 * 比这次 PIE 新时 fresh=code 重开；`sourceDirs` 是源码目录，开跑时比产物新就在报告里记 codeStale。没写为空。
	 */
	TArray<FString> CodeDirs;
	TArray<FString> SourceDirs;
};

class GAMETEST_API GameTestRunConfig
{
public:
	/** 配置文件名：放在场景根下，列场景时跳过它。 */
	static const TCHAR* FileName();

	/** 配置文件的绝对路径。 */
	static FString GetPath();

	/** 读配置。文件不存在算成功（空配置）；格式错返回 false 并写清楚哪里错。 */
	static bool Load(FGameTestRunConfig& OutConfig, FString& OutError);

	/** 从 JSON 解析并校验（gt.config 写入前、Load 都走这一条）。 */
	static bool FromJson(const FJsonObject& InJson, FGameTestRunConfig& OutConfig, FString& OutError);

	static TSharedPtr<FJsonObject> ToJson(const FGameTestRunConfig& InConfig);

	/** 校验后写盘（格式化的 JSON，便于在版本管理里看差异）。 */
	static bool Save(const FGameTestRunConfig& InConfig, FString& OutError);

	/** 认得的字段（写回时以配置为准；其余字段原样保留）。 */
	static const TArray<FString>& KnownFields();

	/** gt.config 整份写入时：`InExisting`（盘上的）里有、`InOutIncoming` 里没有的不认得的字段补回去，免得面板不认识的段被冲掉。 */
	static void PreserveUnknown(FJsonObject& InOutIncoming, const FJsonObject& InExisting);

	/** 全局守护里出现的界面名（录制时推「连带跳过」要排除它们：守护会处理的界面不算步骤打开的）。 */
	static TArray<FString> GuardScreens(const FGameTestRunConfig& InConfig);

	/** 没写 uiStepGapMs 时的 UI 操作间隔（毫秒）。 */
	static constexpr int32 DefaultUiStepGapMs = 1000;

	/** uiStepGapMs 的上限（毫秒）：再长就该写 wait 了。 */
	static constexpr int32 MaxUiStepGapMs = 60000;
};
