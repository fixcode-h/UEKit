// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Flow/GameTestDebugOptions.h"
#include "Core/Script/GameTestScriptOptions.h"

class FJsonObject;
class FJsonValue;
class UWidget;
struct FGameTestGuardDef;
struct FGameTestScript;
class UWorld;

/**
 * 单步执行结果。Pending 只出现在跨帧动作（`wait`）上：执行器每帧问一次谓词，
 * 满足才落 Succeeded/Failed —— 不允许用 sleep 阻塞游戏线程。
 */
enum class EGameTestStepStatus : uint8
{
	Succeeded,
	Failed,
	Skipped,
	Pending,
	/**
	 * 已达成，跳过（1.6.0）：步骤的 `skipIf` 条件在回放到它时已经成立（勾已经勾上、已经领过），没有做。
	 * 算通过，和 Skipped 分开：Skipped 是「前一步失败或被取消、没轮到」，会让整次 run 判失败。
	 */
	Already,
	/** 步骤写了 `disabled: true`（1.9.0）：没做，算通过。 */
	Disabled,
};

/** 失败时怎么继续。默认 stop：一步失败就停在原地，让人/AI 看到现场。 */
enum class EGameTestFailMode : uint8
{
	Stop,
	Continue,
	/** 重做（1.9.0）：叶子从头再做这一步，块从块的第一步重来，最多 `retries` 次，还失败按 stop。 */
	Retry,
};

/**
 * 一条步骤。`Params` 保留整份 JSON：动作各自的字段由动作自己读，
 * 词汇表（`GameTestActions`）负责在动资产/动控件**之前**把拼错的字段报出来。
 */
struct FGameTestStep
{
	FName Action;
	FString Target;
	/** 节点名称（2.6.0）：很短的中文，给人看这一步做什么；Note 是详细说明。 */
	FString Title;
	FString Note;
	/** 0 = 没写（用默认）；小于 0 = 写了 0，不限时（用户 2026-11-19：0 表示不限），解析时把写了的 0 换成 -1 */
	int32 TimeoutMs = 0;
	EGameTestFailMode FailMode = EGameTestFailMode::Stop;
	int32 Index = 0;
	/** 运行配置里的前置步骤（`_settings.json` 的 setup）：Index 是它在前置步骤里的序号，不占场景的步骤序号。 */
	bool bSetup = false;
	/** 场景的收尾段（2.7.0，`teardown`）：Index 是它在收尾段里的序号；这里失败只记警告，不改整次 run 的结论。 */
	bool bTeardown = false;
	TSharedPtr<FJsonObject> Params;
	/** 步骤 id（1.9.0，场景里写的；没写为空）。 */
	FString Id;
	/** 在脚本里的路径（1.9.0，`steps.3.then.0`）；块里的步骤和 call 进去的步骤靠它认。 */
	FString Path;
	/** 在块里（不是主流程顶层）：Index 不再是「第几步」，标签改用 id / 路径。 */
	bool bNested = false;
	/** GameTest 自动插的步骤（2.10.0，「确保游戏在跑」「等游戏就绪」）：面板标「自动」，编辑页不让删。 */
	bool bAuto = false;

	/** 给人看的「第 N 步」/「前置第 N 步」/「步骤 s3」（日志、失败证据目录名）。 */
	FString Label() const
	{
		// 预备段块里的步骤（2.9.5 起也标 bSetup）Index 是它在块里的序号，按路径说
		if (bSetup && !bNested)
		{
			return FString::Printf(TEXT("前置第 %d 步"), Index + 1);
		}
		if (bTeardown && !bNested)
		{
			return FString::Printf(TEXT("收尾第 %d 步"), Index + 1);
		}
		if (bNested)
		{
			return FString::Printf(TEXT("步骤 %s"), Id.IsEmpty() ? *Path : *Id);
		}
		return FString::Printf(TEXT("第 %d 步"), Index + 1);
	}
};

/** 一步的记录：进报告、也进 `job` 查询结果。 */
struct GAMETEST_API FGameTestStepRecord
{
	FGameTestStep Step;
	EGameTestStepStatus Status = EGameTestStepStatus::Skipped;
	FString Message;
	/** 动作自己的结果（快照、截图路径、命中列表……）。 */
	TSharedPtr<FJsonObject> Payload;
	double StartedAt = 0.0;
	double FinishedAt = 0.0;
	/** 这一步执行期间游戏线程被打断（断点、同步加载）的时长（2.9.0，GameTestClock）：不算进超时，报告里写 pausedMs */
	double PausedAtStart = 0.0;
	double PausedMs = 0.0;
	/** 这条是块（if、loop、call…）的记录（1.9.0）：块结束时记一条，块里的步骤各自另有记录，按 path 挂在它下面。 */
	bool bBlock = false;
	/** 在循环的第几轮里执行的（从 0）；不在循环里为 -1。 */
	int32 Iter = -1;
	/** 附带 GM 出错只记一笔（2.3.0）：状态照样是 Failed，但不算整次 run 失败，面板标黄。 */
	bool bWarn = false;
	/**
	 * 在哪个 call 里跑的（2.8.0）：外层到内层每个 call 步骤的 id（没写 id 用路径），主脚本自己的步骤为空。
	 * 子脚本里的路径是相对子脚本的（`steps.0`），只看 path 会和主脚本的步骤撞上；面板按它把子脚本的步骤挂到那个 call 下面分级显示。
	 */
	TArray<FString> Calls;
	/**
	 * 这条失败已经被后面那次重做取代：留着给人看，不算进整次 run 的失败数。
	 * 两种来源：失败停住后在现场重试（2.13.0，gt.debug action=retry）、步骤或块写了 onFail: retry（2.21.0）。
	 */
	bool bSuperseded = false;
	/** 这条结果是 onFail: retry 第几次重做得来的（2.21.0，报告 `retried`）：通过了也看得出它不稳；0 = 没重做过。 */
	int32 Retried = 0;
	/**
	 * 每步时间拆开（2.15.0，报告 `timing`）：起步前因为步间隔、UI 操作间隔各等了多久，执行里稳住条件花了多久；
	 * 剩下的是真正执行的时间。`durationMs` 只算执行（StartedAt 到 FinishedAt），等起步的那段不在里面。只有叶子步骤填。
	 */
	double DelayMs = 0.0;
	double UiGapMs = 0.0;
	double SettleMs = 0.0;

	TSharedPtr<FJsonObject> ToJson() const;
};

/** 每步时间拆分的约定（2.15.0）。 */
namespace GameTestStepTiming
{
	/** 等条件的动作把稳住花的毫秒写在 payload 的这个键下，执行器收进 FGameTestStepRecord::SettleMs 后从 payload 删掉。 */
	inline const TCHAR* SettlePayloadKey() { return TEXT("_settleMs"); }
}

/** 一次 run（单步或整场景）的报告。 */
struct GAMETEST_API FGameTestReport
{
	/** 本次 run 的标识，同时是 `gt.runs/<runId>` 的路径段。 */
	FString RunId;

	FString Name;

	/**
	 * 场景文件相对场景根的路径（`smoke/main-menu.json`）；临时步骤和单步 run 为空。
	 * 场景名可以重复、可以改，按场景记历史和认「这次跑的是哪个文件」只能靠它。
	 */
	FString Scenario;

	/** 场景文件里的 `revision`；单步 run 与没写该字段的场景为 0。用来判断"这次红的是不是改过的那份配置"。 */
	int32 Revision = 0;

	/**
	 * 按表跑的那一行（2.13.0）：同一份脚本换一组参数跑，结论只代表这一行。历史按「场景#行」单独记，
	 * 不混进这份脚本自己的历史条：几行参数各有成败，混在一起会被当成时好时坏。普通运行为空。
	 */
	FString Row;

	FString StartedAtUtc;
	FString FinishedAtUtc;

	/** 墙钟耗时（毫秒）。逐步耗时之和会漏掉步间隔，历史摘要要的是整次 run 的时长。 */
	double DurationMs = 0.0;

	bool bSucceeded = false;
	/**
	 * 结论（2.8.0）：passed / failed / blocked。blocked = 执行前（setup，含运行配置的前置）没通过，测试本身没开始：
	 * 要补前置（配置、资源、环境），不是改测试脚本。bSucceeded 仍是 false，旧面板只看它会显示成失败。
	 */
	FString Outcome;
	/** blocked 时没通过的那一步（名称，没写名称用标签）和原因。 */
	FString BlockedStep;
	FString BlockedReason;
	TArray<FGameTestStepRecord> Steps;
	/** 守护触发次数 `{id: 次数}`（1.9.0）；没触发过为空。 */
	TSharedPtr<FJsonObject> Guards;
	/**
	 * 2.10.0：aborted（游戏被停止 / 重开，不是脚本停的）时的原因；Outcome 是 aborted。
	 * 和 blocked 一样不算测试失败：要么用户停了游戏，要么环境出了事，重跑就好，不用改脚本。
	 */
	FString AbortedReason;
	/**
	 * 2.21.0：人为停止的（gt.stop、运行窗的停止按钮）。Outcome 仍写 aborted，和「游戏被停止」一样不算测试失败、也不自动重跑——
	 * 不另加一种 Outcome：旧面板不认识的取值会当成失败。面板按这个标记显示「已停止」，AbortedReason 是谁停的。
	 */
	bool bCancelled = false;
	/** 2.21.0：report.json 没写成的原因（磁盘满、目录只读…），写成了为空。只告诉人报告没存下来，不影响结论。 */
	FString ReportError;
	/** 这次 run 的 PIE 计划和结果（2.10.0，`{mode, why, map, fresh, result}`）；不管 PIE 的 run 为空。 */
	TSharedPtr<FJsonObject> Pie;
	/** 脚本快照（2.15.0，GameTestRunSnapshot）：`{dir（相对项目根）, files: [{path, sha1, bytes}], skipped?}`；临时步骤为空。 */
	TSharedPtr<FJsonObject> Snapshot;
	/** 这次的种子和是否固定（2.13.0）：失败后「用同一种子重跑」把它传回 gt.run seed。没开始跑时不写。 */
	TOptional<int32> Seed;
	bool bSeedFixed = false;
	/** 运行配置的 timeScale（2.13.0），1 不写进 JSON。 */
	float TimeScale = 1.0f;
	/** 运行配置开了 uiLint 时，各界面出现时查到的界面规范问题（2.13.0，`{screens, total, issues, file?}`）；没开为空。 */
	TSharedPtr<FJsonObject> UiLint;
	/** 事件录像带（2.15.0）：{<as>: {count, dropped?, contract?, file?}}，整卷在 file（events/<as>.jsonl）。没挂监听时为空。 */
	TSharedPtr<FJsonObject> Events;
	/** run 期间的环境事件（2.10.0）：PIE 开始 / 结束、编辑器失焦 / 回焦，`{kind, atMs, step?, note?}`，按时间顺序。 */
	TArray<TSharedPtr<FJsonValue>> Environment;
	/**
	 * 失败类别（2.13.0，第一个算数的失败步骤的 payload.triage.category）：env / locate / timeout / value / script / crash / other。
	 * 通过的 run、人为停止的 run 为空；其余 aborted 记 env。
	 */
	FString FailCategory;
	/** 第几次跑（2.13.0，rerunOnFail）：1 = 第一次；大于 1 时 FirstRunId 是第一次那份报告。 */
	int32 Attempt = 1;
	FString FirstRunId;
	/** 这次 run 里 onFail: retry 一共重做了几次（2.21.0，步骤和整块都算）：结论通过时，不为 0 说明有不稳的地方。 */
	int32 Retried = 0;
	/** 在现场改过再重试的步骤（2.13.0，id 或路径）：这次 run 的通过不算验证，要整份重跑一次。 */
	TArray<FString> Patched;

	int32 CountByStatus(EGameTestStepStatus InStatus) const;

	/**
	 * 失败后要不要自动原样再跑（rerunOnFail）：只有测试真的没过才重跑。人为停止的（2.21.0）、前置不满足、游戏被停止的都不重跑，
	 * 以前停止也记 failed，点了停止下一帧又从第一步跑起来。
	 */
	bool ShouldRerun(int32 InRerunsLeft) const;

	TSharedPtr<FJsonObject> ToJson() const;
};

/**
 * 「已达成就跳过」（`skipIf`）的跑法（1.6.0）：运行配置的 `skipIf` 段，被场景顶层的 `skipIf` 覆盖，
 * 「全部照做」（`gt.run ignoreSkipIf`）时关掉。步骤里的 settleMs / verify / verifyTimeoutMs 再盖在上面。
 */
struct GAMETEST_API FGameTestSkipOptions
{
	bool bEnabled = true;
	/** 条件成立（或不成立）后再看这么久没变才下结论（毫秒）。 */
	int32 SettleMs = 300;
	/** 真做了以后核对条件成立。 */
	bool bVerify = true;
	/** 核对最多等多久（毫秒）。 */
	int32 VerifyTimeoutMs = 5000;
};

/**
 * 起一次 run 的完整请求。
 *
 * 收成结构体是因为 `FGameTestRunner::StartRun` 的裸参数已经到 7 个（名字、步骤、产物目录、
 * 句柄表、保活槽、完成回调、错误输出），再叠 runId 与 revision 只会更难读——这几个字段本就是
 * 同一件事（"这次要跑的是什么"）。解析留在调用方（子系统）：那里本来就要把第几步错在哪
 * 拼成给调用方的消息，搬进来只是把同一段代码挪个地方。
 */
struct GAMETEST_API FGameTestRunRequest
{
	/** 进报告的场景名（人读的那个）。 */
	FString Name;

	/** 场景文件相对场景根的路径；临时步骤为空（见 FGameTestReport::Scenario）。 */
	FString Scenario;

	/** 场景文件里的 `revision`；单步 run 为 0。 */
	int32 Revision = 0;

	/** 按表跑的那一行（2.13.0，见 FGameTestReport::Row）。 */
	FString Row;

	/** URL 安全标识（`GameTestRun::MakeRunId` 生成），进报告与 `gt.runs/<runId>`。 */
	FString RunId;

	/** 本次 run 的产物目录（绝对路径）。 */
	FString OutputDir;

	/** 已解析的步骤队列（解析与拒绝都在调用方完成）。 */
	TArray<FGameTestStep> Steps;

	/**
	 * 单步默认超时（毫秒）；步骤自己的 `timeoutMs` 优先。
	 *
	 * 由子系统从设置里读出后注入，而不是执行器自己去 `GetDefault<UGameTestSettings>()`：
	 * 状态机读全局既让它不可单测（测试得去改 CDO），也让依赖藏起来；顺带把"每步都读一次设置"
	 * 变成"每次 run 读一次"。
	 */
	int32 DefaultStepTimeoutMs = 60000;

	/** 每步**成功之后**的间隔（毫秒）；0 = 不停顿。来源同 `DefaultStepTimeoutMs`。 */
	int32 StepDelayMs = 0;

	/**
	 * UI 动作等目标控件出现、可操作的上限（毫秒）；0 = 不限，一直等到控件出来或有人 stop。
	 * 子系统按「场景 > 项目运行配置 > 项目设置」的顺序定下来再注入。
	 */
	int32 UiWaitTimeoutMs = 0;

	/** click 没写 via 时用的点击方式：code（默认，调控件委托，不动鼠标）、pointer（真实鼠标）或 touch（触摸，drag 没写 via 时也用手指）。来源同上。 */
	FString ClickVia = TEXT("code");

	/** move 步骤的默认设置：场景顶层的 `move` 盖在运行配置的 `move` 上，再由步骤字段覆盖。没有时为空。 */
	TSharedPtr<FJsonObject> MoveDefaults;
	/**
	 * 相邻两个 UI 操作（click、drag、type……）之间至少隔多久（毫秒）：从上一个 UI 操作结束算，
	 * 中间的 wait 等步骤用掉的时间也算进去；0 = 不隔。来自运行配置的 uiStepGapMs。
	 */
	int32 UiStepGapMs = 0;

	/** 已达成就跳过的跑法（运行配置 > 场景 > 这次运行的「全部照做」）。 */
	FGameTestSkipOptions SkipIf;

	//~ 1.9.0 脚本 -----------------------------------------------------------
	/**
	 * 解析好的脚本（v3 的块、守护、变量都在里面）。为空时执行器把 Steps 包成只有主流程的脚本——1.x 的调用方不用改。
	 * 用 TSharedPtr<FGameTestScript> 而不是值：节点树大、同一个子脚本被 call 多次时共享。
	 */
	TSharedPtr<const FGameTestScript> Script;
	/** gt.run 的 params（场景 params 的实参）。 */
	TSharedPtr<FJsonObject> Params;
	/** 场景根（绝对路径）：call、_api.json、_vars.json 相对它。 */
	FString ScenarioRoot;
	/** 运行配置里的脚本开关（allowLuaInvoke、allowLuaInCond、maxCallDepth、稳住默认值）。 */
	FGameTestScriptOptions ScriptOptions;
	/** 全局守护（运行配置的 guards），解析好的。 */
	TArray<TSharedRef<FGameTestGuardDef>> Guards;
	/** 断点、from / to、pauseOnFail。 */
	FGameTestDebugOptions Debug;
	/** 这次的种子（GameTestDeterminism::ApplySeed 定）：脚本自己的随机（FGameTestFlowContext::Random）从它出发，进报告的 seed。 */
	TOptional<int32> RandomSeed;
	/** 种子是固定的（gt.run seed 或运行配置 randomSeed，引擎全局随机也用了它）；false = 按时间现生成的。 */
	bool bSeedFixed = false;
	/** 运行配置的 timeScale（2.13.0）：1 = 不改。进报告。 */
	float TimeScale = 1.0f;
	/** 运行配置的 uiLint（2.13.0）：每个界面出现时查一次界面规范；空 = 不查。 */
	TSharedPtr<FJsonObject> UiLint;
	/** 这次的 PIE 计划（2.10.0，进报告的 `pie`）；不管 PIE 时为空。 */
	TSharedPtr<FJsonObject> Pie;
	/** 开跑时存的脚本快照（2.15.0，进报告的 `snapshot`）；临时步骤为空。 */
	TSharedPtr<FJsonObject> Snapshot;
	/** 步骤执行期间出现 Lua 报错就判这一步失败（2.10.0，运行配置 scriptErrors=fail）；默认只记进 payload。 */
	bool bFailOnScriptErrors = false;
	/** 第几次跑、第一次的 runId（2.13.0，rerunOnFail 自动重跑时由子系统填）。 */
	int32 Attempt = 1;
	FString FirstRunId;
	/** 失败前回放（2.13.0，运行配置 replay）：环形缓冲存最近几秒画面，失败才落盘。 */
	bool bReplay = true;
	int32 ReplayFps = 2;
	int32 ReplaySeconds = 10;
	int32 ReplayMaxWidth = 640;
};

/** 状态名（进 JSON 与日志，保持英文以便机器读）。 */
class GAMETEST_API GameTestStatus
{
public:
	static const TCHAR* ToString(EGameTestStepStatus InStatus);
};

/**
 * run 标识的生成（纯逻辑，可单测）。
 *
 * 场景名是作者写的自由文本（可以含中文、空格与标点），而 runId 要进 `gt.runs/<runId>`
 * 的路径段——直接拿场景名拼 URL 就得在每个调用点各做一次转义，还得指望它们都做对。
 * 这里把它折成只含 `[a-z0-9-]` 的 ASCII，调用方拿到的就是 URL 安全的值。
 */
class GAMETEST_API GameTestRun
{
public:
	/** `MakeRunId("showcase-smoke", 3)` → `showcase-smoke-3`；名字折不出字符时退回 `run`。 */
	static FString MakeRunId(const FString& InName, int32 InSequence);
};
