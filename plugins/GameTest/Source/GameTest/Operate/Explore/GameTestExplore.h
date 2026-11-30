// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

class FGameTestLogTap;
class FJsonObject;
class UWidget;
class UWorld;

/**
 * `explore` 动作（乱点冒烟，设计稿 T4，2.13.0）：在指定界面里随机点可点的控件 N 下 / M 秒，
 * 盯着报错（Lua 报错、Ensure、Error 日志）、卡死（一帧超过 hitchMs）、返回键退不出、游戏世界没了，
 * 出问题记下从上次回到起始界面算起的那几下当复现序列，面板能一键存成脚本。
 *
 * 拆成四块，一块一个文件（UEKit AGENTS.md：接口 + 注册表）：
 * - 参数（GameTestExploreOptions.cpp）：字段校验、默认黑名单；
 * - 候选（GameTestExploreCandidates.cpp）：此刻能点的控件（可见、可用、没被挡住、不在黑名单里）；
 * - 监视器（IGameTestExploreWatch + GameTestExploreWatches 注册表，Watches/ 下一种一个文件）：每帧看有没有出问题；
 * - 执行（GameTestExploreRun.cpp）：跨帧状态机，挑控件、点、按返回键、收尾写结果。
 */

/** 解析好的 explore 参数（字段说明见 docs/game-test.md 的 explore 一节）。 */
struct GAMETEST_API FGameTestExploreOptions
{
	/** `in`：只在这个界面里点（内部 target 文本，`@@ref:` 开头）；空 = 整个游戏画面上的界面。 */
	FString Scope;

	/** 最多点几下（0 = 不按次数停，只看 seconds）。 */
	int32 Clicks = 30;

	/** 最多点多久（秒，0 = 不按时间停，只看 clicks）。 */
	double Seconds = 60.0;

	/** 两下之间隔多久（毫秒），给界面反应的时间。 */
	int32 IntervalMs = 300;

	/** 随机种子：同一份界面、同一个种子点的顺序一样；没写时随机挑一个并写进结果。 */
	int32 Seed = 0;
	bool bSeedGiven = false;

	/** 名字、文字、所在界面类名里含这些字样的控件不点（不分大小写）；默认黑名单在前，`deny` 追加。 */
	TArray<FString> Deny;

	/** 返回键（UE 键名）；空 = 不按返回键：没地方点了就结束，也不查「退不出」。 */
	FString BackKey = TEXT("Escape");

	/** 按了返回键后最多等多久界面要变（毫秒），超过记「返回键退不出」。 */
	int32 BackWaitMs = 2000;

	/** 离开起始界面连点几下就按一次返回键往回走（不让乱点一路钻到很深的界面里出不来）。 */
	int32 Depth = 6;

	/** 一帧超过这么久算卡死（毫秒）。 */
	int32 HitchMs = 2000;

	/** 错误日志里含这些字样的不算问题（项目里已知的刷屏错误）。 */
	TArray<FString> IgnoreErrors;

	/** 出第一个问题就停（默认）；false 时记下来接着点。 */
	bool bStopOnProblem = true;

	/** 有问题时这一步算失败（默认）；false 时这一步通过，问题只在结果里（配 saveAs 让后面的断言判断）。 */
	bool bFailOnProblem = true;

	/** 结果存进哪个变量（`{clicks, problems, endedBy, repro…}`）。 */
	FString SaveAs;

	/** 校验并读出步骤参数；不认识的取值写清楚原因。 */
	static bool Parse(const FJsonObject& InParams, FGameTestExploreOptions& OutOptions, FString& OutError);

	/** 默认黑名单：购买、删除、退出、充值这一类点了收不回或会离开游戏的字样（用户 2026-11-30 定，Q7）。 */
	static const TArray<FString>& DefaultDeny();
};

/** 此刻能点的一个控件。 */
struct GAMETEST_API FGameTestExploreCandidate
{
	TWeakObjectPtr<UWidget> Widget;

	/** 给人看：`控件名「文字」· 所在界面类`。 */
	FString Label;

	/** 控件中心的屏幕坐标（代码点击退到虚拟鼠标时用）。 */
	FVector2D Screen = FVector2D::ZeroVector;
};

/** 发现的一个问题。 */
struct GAMETEST_API FGameTestExploreProblem
{
	/** `error`（错误日志）/ `lua`（Lua 报错）/ `ensure` / `hitch`（卡死）/ `stuck`（返回键退不出）/ `world`（游戏世界没了）。 */
	FString Kind;

	FString Message;

	/** 第几下之后发现的（从 1 数；还没点就发现的是 0）。 */
	int32 AtClick = 0;
};

/** 监视器每帧能看到的东西。 */
struct GAMETEST_API FGameTestExploreTick
{
	/** 这一帧和上一帧隔了多久（秒）；上一帧没跑到这一步（暂停、断点）时是 0，不算卡。 */
	double FrameGap = 0.0;

	/** 游戏世界还在不在（PIE 被停、地图切走时为空）。 */
	UWorld* World = nullptr;

	/** 日志环（错误计数、最近一条错误）；没有时为空。 */
	FGameTestLogTap* LogTap = nullptr;

	/** 到目前点了几下。 */
	int32 Clicks = 0;

	/** 最近点的是哪个（给问题的说明用）。 */
	FString LastClick;
};

/**
 * 乱点时盯着的一种问题。一次 explore 每种监视器 new 一个，`Begin` 记基线，之后每帧 `Check`。
 * 加一种：在 Watches/ 下写一个文件实现它，在 GameTestExploreWatches 里登记（可选模块在 StartupModule 里 Register）。
 */
class GAMETEST_API IGameTestExploreWatch
{
public:
	virtual ~IGameTestExploreWatch() = default;

	/** 开始乱点时调一次：记基线（例如此刻的错误计数）。 */
	virtual void Begin(const FGameTestExploreOptions& InOptions, const FGameTestExploreTick& InTick) = 0;

	/** 每帧调：发现问题时填 OutProblem（AtClick 由调用方补）并返回 true。 */
	virtual bool Check(const FGameTestExploreTick& InTick, FGameTestExploreProblem& OutProblem) = 0;
};

/** 监视器注册表：按名字登记工厂，一次 explore 全部建一份。 */
namespace GameTestExploreWatches
{
	using FFactory = TFunction<TSharedRef<IGameTestExploreWatch>()>;

	/** 登记一种；同名的替换（模块热重载）。只在游戏线程上调用。 */
	GAMETEST_API void Register(FName InName, FFactory InFactory);

	GAMETEST_API void Unregister(FName InName);

	/** 已登记的全部监视器各建一个（内置的第一次用到时装入）。 */
	GAMETEST_API TArray<TSharedRef<IGameTestExploreWatch>> CreateAll();

	/** 已登记的名字（进结果的 watches，Agent 看得出盯了哪些）。 */
	GAMETEST_API TArray<FName> GetNames();
}

/** 找此刻能点的控件。 */
namespace GameTestExploreCandidates
{
	/**
	 * InScope 不为空时只在它里面找，否则在这个世界所有加进视口的界面里找。
	 * 要求：按钮 / 复选框 / 菜单锚点，可见、可用、有尺寸，中心点命中测试打得到它（没被别的界面挡住）；
	 * 名字、文字、所在界面类名命中黑名单的不要（个数记进 OutDenied）。
	 */
	GAMETEST_API void Collect(UWorld& InWorld, UWidget* InScope, const FGameTestExploreOptions& InOptions, TArray<FGameTestExploreCandidate>& OutCandidates, int32& OutDenied);

	/** 一组候选的「长相」：同一批控件得同一个串，用来判断回没回到起始界面、按返回键后界面变没变。 */
	GAMETEST_API FString Signature(const TArray<FGameTestExploreCandidate>& InCandidates);
}
