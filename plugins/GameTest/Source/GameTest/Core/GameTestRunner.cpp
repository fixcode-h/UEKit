// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/GameTestRunner.h"
#include "Core/GameTestClock.h"
#include "Core/GameTestHandlerShared.h"
#include "Core/Run/GameTestRunObserver.h"
#include "Observe/GameTestEvidence.h"
#include "Observe/Ref/GameTestRef.h"
#include "Core/Events/GameTestEventWatch.h"
#include "Observe/Ref/GameTestRefAmbient.h"

#include "Api/GameTestProjectApis.h"
#include "GameTest.h"
#include "Core/GameTestAction.h"
#include "Core/GameTestLogTap.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Observe/Lua/GameTestLuaBridge.h"
#include "Core/GameTestWorld.h"
#include "Observe/GameTestCondition.h"
#include "Observe/GameTestWidgetNode.h"
#include "Operate/GameTestSkipIf.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/DateTime.h"

bool FGameTestRunner::StartRun(const FGameTestRunRequest& InRequest, const FGameTestRuntimeState& InRuntimeState, FGameTestOnFinished InOnFinished, FString& OutError)
{
	if (bActive)
	{
		OutError = TEXT("已有一个 run 在进行中；等它结束或先 stop");
		return false;
	}

	if (InRequest.Steps.Num() == 0 && !InRequest.Script.IsValid())
	{
		OutError = TEXT("没有步骤可执行");
		return false;
	}

	Report = FGameTestReport();
	Report.RunId = InRequest.RunId;
	Report.Name = InRequest.Name;
	Report.Scenario = InRequest.Scenario;
	Report.Revision = InRequest.Revision;
	Report.Row = InRequest.Row;
	Report.StartedAtUtc = FDateTime::UtcNow().ToString(TEXT("%Y-%m-%dT%H:%M:%SZ"));
	StartedAtSeconds = GameTestClock::Now();
	// 上一次 run 的「上一步」不带进这一次的运行窗
	Banner.PrevTitle.Reset();
	Banner.PrevMs = -1.0;
	Banner.Failure.Reset();

	CurrentRecord = FGameTestStepRecord();
	bHaveNextLeaf = false;
	PendingPredicate = nullptr;
	OnFinished = MoveTemp(InOnFinished);
	OutputDir = InRequest.OutputDir;
	DefaultStepTimeoutMs = InRequest.DefaultStepTimeoutMs;
	StepDelayMs = InRequest.StepDelayMs;
	UiWaitTimeoutMs = InRequest.UiWaitTimeoutMs;
	ClickVia = InRequest.ClickVia;
	MoveDefaults = InRequest.MoveDefaults;
	UiStepGapMs = FMath::Max(0, InRequest.UiStepGapMs);
	SkipOptions = InRequest.SkipIf;
	SkipGate.Reset();
	bVerifying = false;
	LastUiStepEndedAt = -1.0;
	LastLeafEndedAt = -1.0;
	DelayNotBefore = 0.0;
	UiGapNotBefore = 0.0;
	PendingStepEvents.Reset();
	Handles = InRuntimeState.Handles;
	RootedObjects = InRuntimeState.RootedObjects;
	OnStepFailed = InRuntimeState.OnStepFailed;
	bCancelling = false;
	LogTap = InRuntimeState.LogTap;
	bFailOnScriptErrors = InRequest.bFailOnScriptErrors;
	if (InRequest.Pie.IsValid())
	{
		// 复制一份：跑的过程中往上写 result，不改请求里那份
		Report.Pie = MakeShared<FJsonObject>(*InRequest.Pie);
	}
	Report.Snapshot = InRequest.Snapshot;

	// 脚本上下文：一次 run 一个，归 Flow 持有，地址整个 run 不变（跨帧接口捕获了它）。
	TUniquePtr<FGameTestFlowContext> FlowContext = MakeUnique<FGameTestFlowContext>();
	FlowContext->World = GameTestWorld::FindGameWorld();
	FlowContext->Options = InRequest.ScriptOptions;
	FlowContext->Handles = Handles;
	FlowContext->ScenarioRoot = InRequest.ScenarioRoot;
	FlowContext->OutputDir = OutputDir;
	FlowContext->NowSeconds = StartedAtSeconds;
	FlowContext->RunStartedAt = StartedAtSeconds;
	FlowContext->LogTap = InRuntimeState.LogTap;
	FlowContext->RunLogSeq = InRuntimeState.LogTap ? InRuntimeState.LogTap->GetSeq() : 0;
	FlowContext->RunLuaErrorSeq = GameTestLuaBridge::ErrorSeq();
	FlowContext->Random.Initialize(InRequest.RandomSeed.IsSet() ? InRequest.RandomSeed.GetValue() : static_cast<int32>(FPlatformTime::Cycles()));
	// 项目接口（_api.json）改了就重读：开跑时看一次，跑的过程中不再读盘。
	const FString ApiError = GameTestProjectApis::Refresh();
	if (!ApiError.IsEmpty())
	{
		UE_LOG(LogGameTest, Warning, TEXT("%s"), *ApiError);
	}

	const TSharedRef<const FGameTestScript> Script = InRequest.Script.IsValid()
		? InRequest.Script.ToSharedRef()
		: TSharedRef<const FGameTestScript>(FGameTestScript::FromSteps(InRequest.Steps));
	Flow = MakeUnique<FGameTestFlow>(Script, MoveTemp(FlowContext), InRequest.Params, InRequest.Guards, InRequest.Debug, Report);
	if (!Flow->GetStartError().IsEmpty())
	{
		OutError = Flow->GetStartError();
		Flow.Reset();
		return false;
	}
	if (InRuntimeState.OnFlowEvent)
	{
		const FString RunId = InRequest.RunId;
		const TFunction<void(const TSharedRef<FJsonObject>&)> Push = InRuntimeState.OnFlowEvent;
		Flow->OnFlowEvent = [RunId, Push](const TSharedRef<FJsonObject>& InEvent)
		{
			InEvent->SetStringField(TEXT("runId"), RunId);
			Push(InEvent);
		};
	}
	Flow->OnStepEvent = [this](const FString& InKey, const TSharedPtr<FJsonObject>& InEvent)
	{
		AddStepEvent(InKey, InEvent);
	};

	bActive = true;
	bStepInFlight = false;
	bHasReport = false;
	NextStepNotBefore = 0.0;
	Touch.Widget.Reset();
	Report.Attempt = FMath::Max(1, InRequest.Attempt);
	Report.FirstRunId = InRequest.FirstRunId;
	// 观察者（2.13.0：分诊、回放、性能）跟着这次 run 开始；它们不改执行器的状态
	for (const TSharedRef<IGameTestRunObserver>& Observer : FGameTestRunObservers::Get().GetAll())
	{
		Observer->OnRunBegin(InRequest, *this);
	}
	return true;
}

void FGameTestRunner::Tick(double InNowSeconds)
{
	if (!bActive)
	{
		return;
	}
	// v4 的部件写法在控件解析的老入口里要用场景的 objects 和变量：这一帧里设成这次 run 的上下文
	GameTestRefAmbient::FScope Ambient(Flow.IsValid() ? &Flow->GetContext() : nullptr);

	// 每帧先给观察者看一眼（回放截画面、性能记帧时间）：在跑步骤之前，记下的是这一帧开始时的样子
	for (const TSharedRef<IGameTestRunObserver>& Observer : FGameTestRunObservers::Get().GetAll())
	{
		Observer->OnFrame(*this, InNowSeconds);
	}

	// 一帧内把"能立刻做完的步骤"连着跑完：编辑器被节流时一帧可能隔很久才来
	// （窗口不在前台时引擎默认节流），一步一帧会让整场景停摆。
	// 只有跨帧动作（Pending）才真的停下来等下一帧；上限则保证编辑器仍能喘气。
	//
	// 步间隔（StepDelayMs）：上一步成功后先停这么久再起步——让 UMG 把这一帧刷完、
	// 也让人看清高亮的那个控件。只延迟"还有下一步"的情况，所以它不会挡住收尾。
	if (!bStepInFlight && InNowSeconds < NextStepNotBefore)
	{
		return;
	}

	constexpr int32 MaxStepsPerTick = 64;
	int32 StepsThisTick = 0;
	// 游戏世界会在 run 中途换（pie.start、开图）：每帧给脚本上下文换上当前的。
	Flow->GetContext().World = GameTestWorld::FindGameWorld();
	Flow->GetContext().NowSeconds = InNowSeconds;

	while (bActive && !bStepInFlight && StepsThisTick < MaxStepsPerTick && InNowSeconds >= NextStepNotBefore)
	{
		if (!bHaveNextLeaf)
		{
			const EGameTestFlowNext Next = Flow->Next(InNowSeconds, NextLeaf);
			if (Next == EGameTestFlowNext::Done)
			{
				FinishRun();
				return;
			}
			if (Next == EGameTestFlowNext::Wait)
			{
				break;
			}
			bHaveNextLeaf = true;
		}
		if (HoldForUiGap(InNowSeconds))
		{
			break;
		}
		bHaveNextLeaf = false;
		StartCurrentStep(InNowSeconds);
		++StepsThisTick;
	}

	// 等待中的守护（每 0.2 秒看一次，Flow 自己节流）：有要处理的就中止这一步，下一帧先跑守护的 do。
	if (bActive && bStepInFlight && Flow->PollGuardsWhileWaiting(CurrentRecord.Step, InNowSeconds))
	{
		AbortStepForGuard();
		if (Flow->IsFinished())
		{
			FinishRun();
		}
		return;
	}

	// 跨帧动作：本帧求值一次谓词。完成之后**不要在这里 return**——
	// 要接着往下走，让"队列已空"能在同一帧收尾（否则整次 run 会晚一帧才结束，
	// 而 job 快照可能正好卡在"已完成但还显示 running"的那一帧上）。
	if (bActive && bStepInFlight && SkipGate.IsValid())
	{
		TickSkipGate(InNowSeconds);
	}
	else if (bActive && bStepInFlight && bVerifying)
	{
		TickVerify(InNowSeconds);
	}
	else if (bActive && bStepInFlight)
	{
		ProbeTouch();
		if (PendingPredicate.IsSet() && PendingPredicate(InNowSeconds))
		{
			if (PendingFailure.IsValid() && !PendingFailure->IsEmpty())
			{
				CompleteCurrentStep(EGameTestStepStatus::Failed, *PendingFailure, InNowSeconds);
			}
			else
			{
				FinishSucceeded(
					FString::Printf(TEXT("%s（已完成，用时 %.0f ms）"),
						*CurrentRecord.Message, (InNowSeconds - CurrentRecord.StartedAt) * 1000.0),
					InNowSeconds);
			}
		}
		else if (InNowSeconds >= StepDeadline)
		{
			// 超时时把谓词留下的进度拼进去："还差多远 / 卡在哪"是超时唯一有用的线索。
			const FString Progress = PendingProgress.IsValid() ? *PendingProgress : FString();
			// 分诊按它认「等待没等到」（timeout），不靠拼消息里的字
			if (!CurrentRecord.Payload.IsValid())
			{
				CurrentRecord.Payload = MakeShared<FJsonObject>();
			}
			CurrentRecord.Payload->SetBoolField(TEXT("timedOut"), true);
			CompleteCurrentStep(EGameTestStepStatus::Failed,
				FString::Printf(TEXT("%s%s；等待超时（%d ms）"),
					*CurrentRecord.Message,
					Progress.IsEmpty() ? TEXT("") : *FString::Printf(TEXT("；%s"), *Progress),
					CurrentRecord.Step.TimeoutMs),
				InNowSeconds);
		}
	}

	if (bActive && !bStepInFlight && !bHaveNextLeaf && Flow->IsFinished())
	{
		FinishRun();
	}
}

namespace GameTestRunnerDetail
{
	/**
	 * 算「UI 操作」的步骤：真去点、拖、输入、改界面上控件的那几种，并且写了 target。
	 * assert、wait、find、snapshot 这类只看不动的不算，它们之间不用隔。
	 */
	bool IsUiOperation(const FGameTestStep& InStep)
	{
		static const FName UiActions[] = {
			FName(TEXT("click")), FName(TEXT("drag")), FName(TEXT("wheel")), FName(TEXT("type")),
			FName(TEXT("select")), FName(TEXT("scroll")), FName(TEXT("set")), FName(TEXT("key")),
		};
		if (InStep.Target.IsEmpty())
		{
			return false;
		}
		for (const FName& Action : UiActions)
		{
			if (InStep.Action == Action)
			{
				return true;
			}
		}
		return false;
	}
}

bool FGameTestRunner::HoldForUiGap(double InNowSeconds)
{
	if (UiStepGapMs <= 0 || LastUiStepEndedAt < 0.0 || !bHaveNextLeaf || !GameTestRunnerDetail::IsUiOperation(NextLeaf.Step))
	{
		return false;
	}
	const double NotBefore = LastUiStepEndedAt + UiStepGapMs / 1000.0;
	if (InNowSeconds >= NotBefore)
	{
		return false;
	}
	NextStepNotBefore = FMath::Max(NextStepNotBefore, NotBefore);
	UiGapNotBefore = FMath::Max(UiGapNotBefore, NotBefore);
	return true;
}

void FGameTestRunner::StampWaitBeforeStart(double InNowSeconds)
{
	if (LastLeafEndedAt < 0.0)
	{
		return;
	}
	// 上一个叶子结束到这一步开始之间：先算步间隔占了多少，再算 UI 间隔在它之后又多等了多少。
	// 推到的时刻早于上一个叶子结束（别的步骤留下的旧值）时自然算 0。中间块自己等（if 稳住）、断点停的时间不算进这两项。
	const double IdleMs = FMath::Max(0.0, (InNowSeconds - LastLeafEndedAt) * 1000.0);
	const double Delay = FMath::Clamp((DelayNotBefore - LastLeafEndedAt) * 1000.0, 0.0, IdleMs);
	const double GapFrom = FMath::Max(LastLeafEndedAt, DelayNotBefore);
	const double Gap = FMath::Clamp((UiGapNotBefore - GapFrom) * 1000.0, 0.0, IdleMs - Delay);
	CurrentRecord.DelayMs = Delay;
	CurrentRecord.UiGapMs = Gap;
}

void FGameTestRunner::StartCurrentStep(double InNowSeconds)
{
	CurrentStep = NextLeaf.Step;
	const FGameTestStep& Step = CurrentStep;

	// 画面中上方的「正在执行」横条（运行覆盖层读）：开步就换成这一步
	FillBanner(Step, InNowSeconds);

	CurrentRecord = FGameTestStepRecord();
	CurrentRecord.Step = Step;
	CurrentRecord.StartedAt = InNowSeconds;
	CurrentRecord.PausedAtStart = GameTestClock::PausedSeconds();
	CurrentRecord.Iter = NextLeaf.Iter;
	StampWaitBeforeStart(InNowSeconds);
	PendingPredicate = nullptr;
	PendingFailure.Reset();
	SkipGate.Reset();
	SkipGateNote.Reset();
	bVerifying = false;
	StepLogErrorSeq = LogTap != nullptr ? LogTap->GetErrorSeq() : 0;
	StepLuaErrorSeq = GameTestLuaBridge::ErrorSeq();
	// 录像带（2.15.0）：之后记的事件带上这一步，`from: step:<id>` 从这一刻找
	GameTestEventWatch::NoteStepStart(Step.Id.IsEmpty() ? Step.Path : Step.Id, InNowSeconds);

	// 填值求值（$var、=表达式）失败：动作不调，直接记失败。
	if (!NextLeaf.PreError.IsEmpty())
	{
		CompleteCurrentStep(EGameTestStepStatus::Failed, NextLeaf.PreError, InNowSeconds);
		return;
	}

	// 已达成就跳过：先判断，判断完（没达成）才调动作。判断要等界面出来，上限和 UI 等待一样（步骤写了 timeoutMs 按它）。
	const TSharedPtr<FJsonObject> SkipIf = SkipOptions.bEnabled ? GameTestSkipIf::Get(Step.Params) : nullptr;
	if (SkipIf.IsValid())
	{
		SkipGate = MakeShared<FGameTestSkipGate>(CurrentRecord.Step, SkipIf, Handles, SkipOptions, InNowSeconds);
		// 步骤写了 0（TimeoutMs < 0）= 不限时，判断一直等
		const int32 GateTimeoutMs = Step.TimeoutMs > 0 ? Step.TimeoutMs : (Step.TimeoutMs < 0 ? 0 : UiWaitTimeoutMs);
		CurrentRecord.Step.TimeoutMs = GateTimeoutMs;
		StepDeadline = GateTimeoutMs > 0 ? InNowSeconds + GateTimeoutMs / 1000.0 : TNumericLimits<double>::Max();
		CurrentRecord.Message = SkipGate->GetMessage();
		bStepInFlight = true;
		TickSkipGate(InNowSeconds);
		return;
	}

	RunHandler(InNowSeconds);
}

void FGameTestRunner::RunHandler(double InNowSeconds)
{
	const FGameTestStep& Step = CurrentStep;
	// 步骤写了 0（TimeoutMs < 0）= 不限时：一直等，人看到卡住了可以 stop（报告里 timeoutMs 记 0）
	const bool bUnlimited = Step.TimeoutMs < 0;
	const int32 TimeoutMs = Step.TimeoutMs > 0 ? Step.TimeoutMs : (bUnlimited ? 0 : DefaultStepTimeoutMs);

	// 超时值写回记录：消息里要能报出真正的上限。
	CurrentRecord.Step.TimeoutMs = TimeoutMs;
	StepDeadline = bUnlimited ? TNumericLimits<double>::Max() : InNowSeconds + TimeoutMs / 1000.0;
	PendingPredicate = nullptr;
	PendingFailure.Reset();

	FGameTestStepContext Context;
	Context.Step = &CurrentRecord.Step;
	Context.World = GameTestWorld::FindGameWorld();
	Context.Handles = Handles;
	Context.RootedObjects = RootedObjects;
	Context.OutputDir = OutputDir;
	Context.UiWaitTimeoutMs = UiWaitTimeoutMs;
	Context.ClickVia = ClickVia;
	Context.MoveDefaults = MoveDefaults;
	Context.Flow = Flow.IsValid() ? &Flow->GetContext() : nullptr;

	EGameTestStepStatus Status = EGameTestStepStatus::Failed;

	if (!CurrentRecord.Step.Params.IsValid())
	{
		Context.Message = TEXT("步骤没有参数对象（解析阶段就该拦住，这是缺陷）");
	}
	else if (const FGameTestHandler Handler = GameTestActions::FindHandler(CurrentRecord.Step.Action))
	{
		Status = Handler(Context);
	}
	else
	{
		// 解析之后提供它的可选模块被卸载了（极少见）：如实报出来，不当成用户写错。
		Context.Message = FString::Printf(TEXT("动作 %s 已经没有实现（提供它的模块在 run 期间被卸载了）"), *CurrentRecord.Step.Action.ToString());
	}

	if (!SkipGateNote.IsEmpty() && Context.Payload.IsValid())
	{
		// 判断过「没达成」才做的：结论记下来，面板步骤详情里显示「回放时没达成，照常做了」
		Context.Payload->SetStringField(TEXT("skipCheck"), SkipGateNote);
	}
	CurrentRecord.Payload = Context.Payload;
	CurrentRecord.Message = Context.Message;

	// 记住"这一步碰的是谁"并 bump 序号：视口高亮据此把控件框出来（成功失败都框）。
	RecordTouch(Context);

	if (Status == EGameTestStepStatus::Pending)
	{
		if (!Context.PendingPredicate.IsSet())
		{
			CompleteCurrentStep(EGameTestStepStatus::Failed,
				FString::Printf(TEXT("%s：动作返回 Pending 却没有给等待谓词（实现缺陷）"), *Context.Message), InNowSeconds);
			return;
		}

		PendingPredicate = MoveTemp(Context.PendingPredicate);
		PendingProgress = Context.PendingProgress;
		PendingFailure = Context.PendingFailure;
		PendingCleanup = MoveTemp(Context.PendingCleanup);

		// 步骤没写 timeoutMs、动作又给了自己的默认值：按动作的来（UI 自动等待默认短一些）。
		// 小于 0 是「不设上限」：界面没出来就一直等，人看到卡住了可以 stop（报告里 timeoutMs 记 0）。
		if (Step.TimeoutMs == 0 && Context.DefaultTimeoutMs > 0)
		{
			CurrentRecord.Step.TimeoutMs = Context.DefaultTimeoutMs;
			StepDeadline = InNowSeconds + Context.DefaultTimeoutMs / 1000.0;
		}
		else if (Step.TimeoutMs == 0 && Context.DefaultTimeoutMs < 0)
		{
			CurrentRecord.Step.TimeoutMs = 0;
			StepDeadline = TNumericLimits<double>::Max();
		}
		bStepInFlight = true;
		return;
	}

	if (Status == EGameTestStepStatus::Succeeded)
	{
		FinishSucceeded(Context.Message, InNowSeconds);
		return;
	}
	CompleteCurrentStep(Status, Context.Message, InNowSeconds);
}

FString FGameTestRunner::DescribeStepTitle(const FGameTestStep& InStep)
{
	// 名称 → 说明的第一行 → 动作名，和面板运行记录、报告的命名顺序一致；内部 id 不上窗口
	FString Name = InStep.Title;
	if (Name.IsEmpty() && !InStep.Note.IsEmpty())
	{
		InStep.Note.Split(TEXT("\n"), &Name, nullptr);
		Name = (Name.IsEmpty() ? InStep.Note : Name).Left(40);
	}
	if (Name.IsEmpty())
	{
		Name = InStep.Action.ToString();
	}
	return FString::Printf(TEXT("%s · %s"), *InStep.Label(), *Name);
}

FString FGameTestRunner::DescribeStepRule(const FGameTestStep& InStep)
{
	if (!InStep.Target.IsEmpty())
	{
		return GameTestHandlers::DescribeTarget(InStep.Target);
	}
	if (InStep.Params.IsValid() && InStep.Params->HasField(TEXT("obj")))
	{
		// 对象引用写在参数里（obj.* 动作）：和面板「选对象」同一种说法
		FGameTestTarget Target;
		if (FGameTestTarget::FromJson(MakeShared<FJsonValueObject>(InStep.Params), Target))
		{
			return Target.Describe();
		}
	}
	return FString();
}

void FGameTestRunner::RecordTouch(const FGameTestStepContext& InContext)
{
	if (!InContext.TouchedWidget.IsValid())
	{
		// 这一步没碰控件（等待、控制台……）：上一个标记照常淡出，不把它改成这一步的成败
		bTouchPending = false;
		return;
	}

	// 每一步碰到控件都算一次新的：同一个按钮连点两次，画面上也要闪两次（以前只在换了控件时才重画）
	++Touch.Serial;
	Touch.Widget = InContext.TouchedWidget;
	Touch.bHasRect = InContext.bTouchedHasRect;
	Touch.Min = InContext.TouchedMin;
	Touch.Max = InContext.TouchedMax;
	Touch.State = FGameTestTouch::EState::Running;
	Touch.StepText = DescribeStepTitle(CurrentRecord.Step);
	Touch.Rule = DescribeStepRule(CurrentRecord.Step);
	bTouchPending = true;
}

void FGameTestRunner::FillBanner(const FGameTestStep& InStep, double InNowSeconds)
{
	++Banner.Serial;
	Banner.RunName = Report.Name;
	Banner.StepText = DescribeStepTitle(InStep);
	Banner.Detail = InStep.Note.IsEmpty() ? DescribeStepRule(InStep) : InStep.Note;
	Banner.State = FGameTestTouch::EState::Running;
	Banner.Title = InStep.Title.IsEmpty() ? InStep.Action.ToString() : InStep.Title;
	Banner.StepLabel = InStep.Label();
	Banner.Action = InStep.Action.ToString();
	Banner.Rule = DescribeStepRule(InStep);
	Banner.Note = InStep.Note;
	Banner.Iter = NextLeaf.Iter;
	Banner.RunStartedAt = StartedAtSeconds;
	Banner.StepStartedAt = InNowSeconds;
	Banner.Failure.Reset();
	if (!Flow.IsValid())
	{
		return;
	}
	// 三段进度：开步时取一次（PhaseCounts 要扫一遍记录，不每帧算）
	const FString PhaseName = Flow->GetPhase();
	Banner.Phase = PhaseName == TEXT("setup") ? 0 : PhaseName == TEXT("teardown") ? 2 : 1;
	const TSharedPtr<FJsonObject> Counts = Flow->PhaseCounts();
	const TCHAR* const Names[3] = { TEXT("setup"), TEXT("steps"), TEXT("teardown") };
	for (int32 PhaseIndex = 0; PhaseIndex < 3; ++PhaseIndex)
	{
		const TSharedPtr<FJsonObject>* PhaseJson = nullptr;
		double Done = 0.0;
		double Total = 0.0;
		if (Counts.IsValid() && Counts->TryGetObjectField(Names[PhaseIndex], PhaseJson) && PhaseJson != nullptr && PhaseJson->IsValid())
		{
			(*PhaseJson)->TryGetNumberField(TEXT("done"), Done);
			(*PhaseJson)->TryGetNumberField(TEXT("total"), Total);
		}
		Banner.PhaseDone[PhaseIndex] = FMath::RoundToInt(Done);
		Banner.PhaseTotal[PhaseIndex] = FMath::RoundToInt(Total);
	}
}

void FGameTestRunner::ProbeTouch()
{
	// 等界面出来的步骤（点击、输入、按住……）开始时控件往往还没出来，动作只在开头解析一次、之后在自己的谓词里找，
	// 找到了也不回报：画面上就框不出这一步要操作的控件（用户 2026-12-01 反馈只看到横幅没框）。
	// 这里在等的每一帧补解析一次，找到就记下，之后不再解析。
	if (bTouchPending || CurrentRecord.Step.Target.IsEmpty() || !CurrentRecord.Step.Params.IsValid())
	{
		return;
	}
	FGameTestStepContext Probe;
	Probe.Step = &CurrentRecord.Step;
	Probe.Handles = Handles;
	// 只看不写：不往这一步的结果里加 picked（动作自己解析时会写）
	Probe.Payload.Reset();
	TSharedPtr<FGameTestWidgetNode> ProbeNode;
	FString ProbeError;
	if (GameTestHandlers::TryResolveStepTarget(Probe, ProbeNode, ProbeError))
	{
		RecordTouch(Probe);
	}
}

void FGameTestRunner::CompleteCurrentStep(EGameTestStepStatus InStatus, const FString& InMessage, double InNowSeconds)
{
	CurrentRecord.Status = InStatus;
	CurrentRecord.Message = InMessage;
	CurrentRecord.FinishedAt = InNowSeconds;
	CurrentRecord.PausedMs = (GameTestClock::PausedSeconds() - CurrentRecord.PausedAtStart) * 1000.0;
	Banner.State = (InStatus == EGameTestStepStatus::Succeeded || InStatus == EGameTestStepStatus::Already)
		? FGameTestTouch::EState::Succeeded : FGameTestTouch::EState::Failed;
	// 运行窗：失败原因写在窗里；这一步做完就是下一步的「上一步」
	Banner.Failure = Banner.State == FGameTestTouch::EState::Failed ? InMessage : FString();
	Banner.PrevTitle = Banner.Title;
	Banner.PrevMs = (InNowSeconds - CurrentRecord.StartedAt) * 1000.0;
	Banner.bPrevOk = Banner.State == FGameTestTouch::EState::Succeeded;
	// 只改这一步自己碰的那个标记的成败：没碰控件的步骤不该把上一步的框染成自己的颜色
	if (bTouchPending)
	{
		const bool bOk = InStatus == EGameTestStepStatus::Succeeded || InStatus == EGameTestStepStatus::Already;
		Touch.State = bOk ? FGameTestTouch::EState::Succeeded : FGameTestTouch::EState::Failed;
		bTouchPending = false;
	}
	SkipGate.Reset();
	bVerifying = false;
	// 等条件的动作留下的稳住时长收进时间拆分（2.15.0），不留在 payload 里
	double SettledMs = 0.0;
	if (CurrentRecord.Payload.IsValid() && CurrentRecord.Payload->TryGetNumberField(GameTestStepTiming::SettlePayloadKey(), SettledMs))
	{
		CurrentRecord.SettleMs = SettledMs;
		CurrentRecord.Payload->RemoveField(GameTestStepTiming::SettlePayloadKey());
	}

	// run 期间攒下的事件（关掉的阻挡界面等）归到这一步：失败证据和报告里都看得到。
	if (PendingStepEvents.Num() > 0)
	{
		if (!CurrentRecord.Payload.IsValid())
		{
			CurrentRecord.Payload = MakeShared<FJsonObject>();
		}
		for (TPair<FString, TArray<TSharedPtr<FJsonValue>>>& Pair : PendingStepEvents)
		{
			CurrentRecord.Payload->SetArrayField(Pair.Key, Pair.Value);
		}
		PendingStepEvents.Reset();
	}

	// 收尾放在留证据之前：真实点击超时时鼠标键还按着，截图里不该带着这个半截状态，日志也该先写完收尾那几行。
	bStepInFlight = false;
	PendingPredicate = nullptr;
	if (PendingCleanup)
	{
		// 先挪出来再调：收尾里发的输入不该再碰到执行器的这个成员。
		const TFunction<void()> Cleanup = MoveTemp(PendingCleanup);
		PendingCleanup = nullptr;
		Cleanup();
	}

	if (!bCancelling)
	{
		AttachScriptErrors(CurrentRecord);
	}
	if (CurrentRecord.Status == EGameTestStepStatus::Failed && !bCancelling && OnStepFailed)
	{
		OnStepFailed(CurrentRecord, OutputDir);
	}
	if (CurrentRecord.Status == EGameTestStepStatus::Failed && !bCancelling)
	{
		NotifyStepFailed(CurrentRecord);
	}

	// 「确保游戏在跑」的结果抄到报告的 pie 上：面板卡片和 Agent 不用翻步骤就知道这次是沿用、新开还是重开的
	if (Report.Pie.IsValid() && CurrentRecord.Step.Action == FName(TEXT("pie.ensure")) && CurrentRecord.Payload.IsValid())
	{
		FString Text;
		if (CurrentRecord.Payload->TryGetStringField(TEXT("pie"), Text))
		{
			Report.Pie->SetStringField(TEXT("result"), Text);
		}
		if (CurrentRecord.Payload->TryGetStringField(TEXT("why"), Text))
		{
			Report.Pie->SetStringField(TEXT("restartWhy"), Text);
		}
		double Ms = 0.0;
		if (CurrentRecord.Payload->TryGetNumberField(TEXT("ms"), Ms))
		{
			Report.Pie->SetNumberField(TEXT("ms"), Ms);
		}
	}

	// 失败的 UI 操作也算：onFail=continue 时下一个 UI 操作同样要等界面缓过来。
	// 已达成跳过的步骤什么都没做，不算 UI 操作，不占间隔。
	if (InStatus != EGameTestStepStatus::Already && GameTestRunnerDetail::IsUiOperation(CurrentRecord.Step))
	{
		LastUiStepEndedAt = InNowSeconds;
	}

	Report.Steps.Add(CurrentRecord);
	// onFail（continue / retry / 往外传给块）、expectNoErrors 由 Flow 处理；它可能把这条记录改成失败。
	if (Flow.IsValid() && !bCancelling)
	{
		Flow->OnLeafFinished(Report.Steps.Last(), InNowSeconds);
		if (Flow->IsFinished())
		{
			FinishRun();
			return;
		}
	}

	// 成功才停：失败要么已经收尾（Stop），要么让人立刻看到现场（Continue），都不该再等。
	// 只在看得见的动作之后停（2.15.0）：步间隔是为了让人看清界面变化，set、if、lua、events.* 这些逻辑步骤后面停只会拖慢
	// 回合（碰杯测试一个回合 6–8 个逻辑步骤光等就 6–8 秒，短窗口因此错过）。
	LastLeafEndedAt = InNowSeconds;
	if (Report.Steps.Last().Status == EGameTestStepStatus::Succeeded && StepDelayMs > 0 && GameTestActions::IsVisible(Report.Steps.Last().Step.Action))
	{
		NextStepNotBefore = InNowSeconds + StepDelayMs / 1000.0;
		DelayNotBefore = NextStepNotBefore;
	}
}

void FGameTestRunner::AbortStepForGuard()
{
	bStepInFlight = false;
	PendingPredicate = nullptr;
	PendingFailure.Reset();
	SkipGate.Reset();
	bVerifying = false;
	if (PendingCleanup)
	{
		const TFunction<void()> Cleanup = MoveTemp(PendingCleanup);
		PendingCleanup = nullptr;
		Cleanup();
	}
}

void FGameTestRunner::AttachScriptErrors(FGameTestStepRecord& InOutRecord)
{
	// 跳过、没做的步骤不算：它们执行期间的报错归下一步
	if (InOutRecord.Status != EGameTestStepStatus::Succeeded && InOutRecord.Status != EGameTestStepStatus::Failed)
	{
		return;
	}
	const uint64 LogErrors = LogTap != nullptr ? LogTap->GetErrorSeq() - StepLogErrorSeq : 0;
	const uint64 LuaErrors = GameTestLuaBridge::ErrorSeq() - StepLuaErrorSeq;
	if (LogErrors == 0 && LuaErrors == 0)
	{
		return;
	}
	FString Last;
	if (LuaErrors > 0)
	{
		TArray<TSharedPtr<FJsonValue>> Items;
		FString Ignore;
		const TSharedPtr<FJsonObject>* First = nullptr;
		if (GameTestLuaBridge::Errors(StepLuaErrorSeq, 1, Items, Ignore) && Items.Num() > 0 && Items[0].IsValid() && Items[0]->TryGetObject(First) && First != nullptr && First->IsValid())
		{
			(*First)->TryGetStringField(TEXT("message"), Last);
		}
	}
	if (Last.IsEmpty() && LogErrors > 0 && LogTap != nullptr)
	{
		Last = LogTap->GetLastError();
	}
	if (!InOutRecord.Payload.IsValid())
	{
		InOutRecord.Payload = MakeShared<FJsonObject>();
	}
	// 以前这些只在 UE 日志里，步骤照样显示成功（碰杯测试里 SetPlotActorTransform 的报错就这样漏掉了）
	const TSharedPtr<FJsonObject> Errors = MakeShared<FJsonObject>();
	Errors->SetNumberField(TEXT("log"), static_cast<double>(LogErrors));
	Errors->SetNumberField(TEXT("lua"), static_cast<double>(LuaErrors));
	if (!Last.IsEmpty())
	{
		Errors->SetStringField(TEXT("last"), Last.Left(500));
	}
	InOutRecord.Payload->SetObjectField(TEXT("scriptErrors"), Errors);
	if (bFailOnScriptErrors && InOutRecord.Status == EGameTestStepStatus::Succeeded)
	{
		InOutRecord.Status = EGameTestStepStatus::Failed;
		InOutRecord.Message = FString::Printf(TEXT("%s；但执行期间出了 %llu 条错误日志、%llu 条 Lua 报错（运行配置 scriptErrors=fail）：%s"),
			*InOutRecord.Message, LogErrors, LuaErrors, *Last.Left(300));
	}
}

bool FGameTestRunner::IsChangingWorld() const
{
	if (!bActive || !bStepInFlight)
	{
		return false;
	}
	static const FName WorldActions[] = {
		FName(TEXT("pie.start")), FName(TEXT("pie.stop")), FName(TEXT("pie.ensure")), FName(TEXT("level.load")),
	};
	for (const FName& Action : WorldActions)
	{
		if (CurrentRecord.Step.Action == Action)
		{
			return true;
		}
	}
	return false;
}

void FGameTestRunner::AddEnvironmentEvent(const FString& InKind, const FString& InNote)
{
	if (!bActive)
	{
		return;
	}
	// 一次 run 最多记 100 条：失焦来回切几百次时报告不至于被撑爆
	constexpr int32 MaxEnvironmentEvents = 100;
	if (Report.Environment.Num() >= MaxEnvironmentEvents)
	{
		return;
	}
	const TSharedPtr<FJsonObject> Event = MakeShared<FJsonObject>();
	Event->SetStringField(TEXT("kind"), InKind);
	Event->SetNumberField(TEXT("atMs"), FMath::RoundToDouble((GameTestClock::Now() - StartedAtSeconds) * 1000.0));
	if (bStepInFlight)
	{
		Event->SetStringField(TEXT("step"), CurrentRecord.Step.Title.IsEmpty() ? CurrentRecord.Step.Label() : CurrentRecord.Step.Title);
	}
	if (!InNote.IsEmpty())
	{
		Event->SetStringField(TEXT("note"), InNote);
	}
	Report.Environment.Add(MakeShared<FJsonValueObject>(Event));
	AddStepEvent(TEXT("environment"), Event);
}

void FGameTestRunner::AbortForWorld(const FString& InReason)
{
	if (!bActive)
	{
		return;
	}
	if (!Report.bCancelled)
	{
		// 人先按了停止、收尾段里游戏又停了：结论仍是「已停止」，环境事件里照样记一笔
		Report.AbortedReason = InReason;
	}
	AddEnvironmentEvent(TEXT("aborted"), InReason);
	if (bStepInFlight)
	{
		// 按取消处理：不留失败证据（世界没了截不到图），也不让 onFail 重试
		bCancelling = true;
		CompleteCurrentStep(EGameTestStepStatus::Failed, FString::Printf(TEXT("游戏被停止：%s"), *InReason), GameTestClock::Now());
	}
	// 不跑收尾段：它要的世界已经没了，跑下去只会一串超时
	FinishRun();
}

void FGameTestRunner::AddStepEvent(const FString& InKey, const TSharedPtr<FJsonObject>& InEvent)
{
	if (!bActive || !InEvent.IsValid())
	{
		return;
	}
	PendingStepEvents.FindOrAdd(InKey).Add(MakeShared<FJsonValueObject>(InEvent));
}

void FGameTestRunner::Cancel(const FString& InReason)
{
	if (!bActive)
	{
		return;
	}

	// 先记下是人停的（2.21.0）：下面「失败即停」会直接走到 FinishRun，结论在那里定。不记的话结论是 failed，
	// 子系统会按 rerunOnFail 自动重跑——人刚按了停止，下一帧又从头点起来
	if (!Report.bCancelled)
	{
		Report.bCancelled = true;
		Report.AbortedReason = FString::Printf(TEXT("测试被人为停止，没跑完：%s"), *InReason);
	}

	// 只有**真的有步骤在执行**时才把它标失败。取消恰好落在两步之间（步间隔里就是这个窗口，
	// 默认 1 秒）时没有任何步骤在执行：此时不能去完成 CurrentRecord——那里面躺着的是**上一步
	// 已记入报告**的记录，再 Add 一次会让报告出现重复条目、把上一步的成功改写成失败，而中间
	// 那一步从报告里彻底消失（步数与场景对不上）。剩余步骤统一交给 FinishRun 标 skipped。
	if (bStepInFlight)
	{
		bCancelling = true;
		CompleteCurrentStep(EGameTestStepStatus::Failed,
			FString::Printf(TEXT("已取消：%s"), *InReason), GameTestClock::Now());
	}

	// 场景有收尾段（2.7.0）：第一次停止先跑完收尾段把状态恢复，再停；收尾段里再按一次停止就立刻结束。
	// 正在执行的那一步上面已经记了「已取消」，收尾段跑完后结论照样是「已停止」（aborted + cancelled）。
	if (bActive && Flow.IsValid() && !Flow->IsInTeardown() && Flow->BeginTeardown(FString::Printf(TEXT("已取消：%s"), *InReason), GameTestClock::Now()))
	{
		bCancelling = false;
		bHaveNextLeaf = false;
		NextStepNotBefore = 0.0;
		return;
	}

	FinishRun();
}

void FGameTestRunner::FinishRun()
{
	// 幂等：CompleteCurrentStep 在"失败即停"时已经收过一次尾（取消正在执行的步骤走的正是这条路），
	// 收过就不再重复——否则会重算时间戳、并再触发一次完成回调。
	if (!bActive)
	{
		return;
	}

	// 没轮到执行的步骤如实标成跳过、还开着的块记失败，而不是从报告里消失。
	if (Flow.IsValid())
	{
		Flow->Abort(Report.bCancelled ? TEXT("未执行（测试已停止）")
			: !Report.AbortedReason.IsEmpty() ? TEXT("未执行（游戏已停止）")
			: Flow->IsBlocked() ? TEXT("未执行（前置不满足）") : TEXT("未执行（前一步失败或整次 run 被取消）"), GameTestClock::Now());
		const TSharedPtr<FJsonObject> Guards = Flow->GuardCounts();
		Report.Guards = Guards.IsValid() && Guards->Values.Num() > 0 ? Guards : nullptr;
	}
	bHaveNextLeaf = false;

	Report.FinishedAtUtc = FDateTime::UtcNow().ToString(TEXT("%Y-%m-%dT%H:%M:%SZ"));
	Report.DurationMs = (GameTestClock::Now() - StartedAtSeconds) * 1000.0;
	Report.bSucceeded = Report.AbortedReason.IsEmpty()
		&& Report.CountByStatus(EGameTestStepStatus::Failed) == 0
		&& Report.CountByStatus(EGameTestStepStatus::Skipped) == 0;
	FillOutcome(Flow.IsValid() && Flow->IsBlocked());
	for (const TSharedRef<IGameTestRunObserver>& Observer : FGameTestRunObservers::Get().GetAll())
	{
		Observer->OnRunEnd(Report);
	}

	bActive = false;
	bStepInFlight = false;
	bHasReport = true;
	// events.watch 的监听只活到这次 run 结束：留着会让下一次 run 读到上一次的事件、委托继续回调
	GameTestEventWatch::Reset();
	SkipGate.Reset();
	bVerifying = false;
	NextStepNotBefore = 0.0;

	if (OnFinished)
	{
		// 先搬出来再调用：回调里如果再起一次 run，不能把这次的闭包覆盖掉。
		const FGameTestOnFinished Callback = MoveTemp(OnFinished);
		OnFinished = nullptr;
		Callback(Report);
	}
}

void FGameTestRunner::FillOutcome(bool bInBlocked)
{
	// 结论三种（2.8.0）：执行前没通过是 blocked「前置不满足」，要补前置而不是改脚本
	Report.BlockedStep.Reset();
	Report.BlockedReason.Reset();
	if (Report.bSucceeded && Report.Attempt > 1)
	{
		// 2.13.0：失败后自动重跑才通过 = 时好时坏。不算通过：先修稳定性（等待条件、动画），不许直接当没事
		Report.bSucceeded = false;
		Report.Outcome = TEXT("flaky");
		return;
	}
	if (Report.bSucceeded)
	{
		Report.Outcome = TEXT("passed");
		return;
	}
	// 2.10.0：游戏被停止 / 重开（不是脚本做的）是 aborted，和 blocked 一样不算测试失败；2.21.0 起人为停止的也是（另带 cancelled）
	if (!Report.AbortedReason.IsEmpty())
	{
		Report.Outcome = TEXT("aborted");
		return;
	}
	if (!bInBlocked)
	{
		Report.Outcome = TEXT("failed");
		return;
	}
	Report.Outcome = TEXT("blocked");
	for (const FGameTestStepRecord& Record : Report.Steps)
	{
		if (Record.Status == EGameTestStepStatus::Failed && !Record.bWarn && !Record.bSuperseded)
		{
			Report.BlockedStep = Record.Step.Title.IsEmpty() ? Record.Step.Label() : Record.Step.Title;
			Report.BlockedReason = Record.Message;
			break;
		}
	}
}

//~ 已达成就跳过 ---------------------------------------------------------------

void FGameTestRunner::TickSkipGate(double InNowSeconds)
{
	if (!SkipGate.IsValid())
	{
		return;
	}
	const EGameTestSkipGate Result = SkipGate->Tick(InNowSeconds);
	if (Result == EGameTestSkipGate::Skip)
	{
		const TSharedPtr<FJsonObject> Payload = MakeShared<FJsonObject>();
		Payload->SetObjectField(TEXT("skip"), SkipGate->MakeSkipPayload(InNowSeconds));
		CurrentRecord.Payload = Payload;
		const TSharedPtr<FJsonObject> SkipIf = GameTestSkipIf::Get(CurrentRecord.Step.Params);
		const int32 Also = SkipIf.IsValid() ? GameTestSkipIf::Also(*SkipIf) : 0;
		const FGameTestStep Leader = CurrentRecord.Step;
		CompleteCurrentStep(EGameTestStepStatus::Already, SkipGate->GetMessage(), InNowSeconds);
		SkipAlong(Also, Leader, InNowSeconds);
		return;
	}
	if (Result == EGameTestSkipGate::Proceed)
	{
		SkipGateNote = SkipGate->GetMessage();
		SkipGate.Reset();
		bStepInFlight = false;
		RunHandler(InNowSeconds);
		return;
	}
	CurrentRecord.Message = SkipGate->GetMessage();
	if (InNowSeconds >= StepDeadline)
	{
		CompleteCurrentStep(EGameTestStepStatus::Failed,
			FString::Printf(TEXT("等着判断是否已达成，超时（%d ms）：%s"), CurrentRecord.Step.TimeoutMs, *SkipGate->GetMessage()),
			InNowSeconds);
	}
}

void FGameTestRunner::FinishSucceeded(const FString& InMessage, double InNowSeconds)
{
	const TSharedPtr<FJsonObject> SkipIf = SkipOptions.bEnabled ? GameTestSkipIf::Get(CurrentRecord.Step.Params) : nullptr;
	if (!SkipIf.IsValid() || !GameTestSkipIf::ShouldVerify(*SkipIf, SkipOptions))
	{
		CompleteCurrentStep(EGameTestStepStatus::Succeeded, InMessage, InNowSeconds);
		return;
	}

	// 动作本身做完了：先收尾（真实点击按着的鼠标键要松开），再等条件成立
	PendingPredicate = nullptr;
	if (PendingCleanup)
	{
		const TFunction<void()> Cleanup = MoveTemp(PendingCleanup);
		PendingCleanup = nullptr;
		Cleanup();
	}
	VerifySkipIf = SkipIf;
	VerifyMessage = InMessage;
	VerifyTimeoutMs = GameTestSkipIf::VerifyTimeoutMs(*SkipIf, SkipOptions);
	StepDeadline = InNowSeconds + VerifyTimeoutMs / 1000.0;
	LastVerifyAt = -1.0;
	bVerifying = true;
	bStepInFlight = true;
	CurrentRecord.Message = FString::Printf(TEXT("%s；核对是否已达成"), *InMessage);
	TickVerify(InNowSeconds);
}

void FGameTestRunner::TickVerify(double InNowSeconds)
{
	if (!bVerifying || !VerifySkipIf.IsValid())
	{
		return;
	}
	// 解析选择器要采控件树，隔 0.1 秒看一次就够
	if (LastVerifyAt >= 0.0 && InNowSeconds - LastVerifyAt < 0.1 && InNowSeconds < StepDeadline)
	{
		return;
	}
	LastVerifyAt = InNowSeconds;
	FString Actual;
	if (GameTestSkipIf::Holds(*VerifySkipIf, CurrentRecord.Step, Handles, Actual))
	{
		bVerifying = false;
		if (!CurrentRecord.Payload.IsValid())
		{
			CurrentRecord.Payload = MakeShared<FJsonObject>();
		}
		CurrentRecord.Payload->SetStringField(TEXT("verified"), Actual);
		CompleteCurrentStep(EGameTestStepStatus::Succeeded,
			FString::Printf(TEXT("%s；做完核对：已达成（%s）"), *VerifyMessage, *Actual), InNowSeconds);
		return;
	}
	if (InNowSeconds >= StepDeadline)
	{
		bVerifying = false;
		CompleteCurrentStep(EGameTestStepStatus::Failed,
			FString::Printf(TEXT("%s；但做完 %.1f 秒内没达成：期望 %s，此刻 %s（点了没反应？条件刷新慢就调大 verifyTimeoutMs，或关掉做完核对）"),
				*VerifyMessage, VerifyTimeoutMs / 1000.0, *GameTestSkipIf::Describe(*VerifySkipIf), *Actual),
			InNowSeconds);
	}
}

void FGameTestRunner::SkipAlong(int32 InAlso, const FGameTestStep& InLeader, double InNowSeconds)
{
	// 连带跳过的是同一串里接下来的几步（块里也一样），由 Flow 记录并前进。
	if (bActive && Flow.IsValid())
	{
		Flow->SkipAlong(InAlso, InLeader, InNowSeconds);
	}
}

void FGameTestRunner::NotifyStepFailed(FGameTestStepRecord& InOutRecord)
{
	const TArray<TSharedRef<IGameTestRunObserver>>& Observers = FGameTestRunObservers::Get().GetAll();
	if (Observers.Num() == 0 || OutputDir.IsEmpty())
	{
		return;
	}
	FGameTestStepFailure Failure;
	Failure.RunDir = OutputDir;
	Failure.StepDir = FGameTestEvidence::StepDir(OutputDir, InOutRecord);
	Failure.Flow = Flow.IsValid() ? &Flow->GetContext() : nullptr;
	IFileManager::Get().MakeDirectory(*Failure.StepDir, /*Tree=*/true);
	for (const TSharedRef<IGameTestRunObserver>& Observer : Observers)
	{
		Observer->OnStepFailed(InOutRecord, Failure);
	}
}
