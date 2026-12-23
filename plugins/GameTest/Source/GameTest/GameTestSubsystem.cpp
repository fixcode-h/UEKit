// Copyright Epic Games, Inc. All Rights Reserved.

#include "GameTestSubsystem.h"
#include "Core/GameTestClock.h"
#include "Observe/Compare/GameTestCompareRegistry.h"
#include "Observe/Ref/GameTestState.h"
#include "Operate/Close/GameTestCloser.h"

#include "Core/Flow/GameTestFlow.h"
#include "Core/Flow/GameTestScriptParser.h"
#include "Core/GameTestAction.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunConfig.h"
#include "Core/GameTestScenario.h"
#include "Core/GameTestWorld.h"
#include "Core/Pie/GameTestCodeFreshness.h"
#include "Core/Pie/GameTestPie.h"
#include "Core/Run/GameTestRunCleanup.h"
#include "Core/Run/GameTestRunFiles.h"
#include "Core/Run/GameTestRunSnapshot.h"
#include "Editor/GameTestEditorApi.h"
#include "Core/GameTestHistory.h"
#include "Core/GameTestHooks.h"
#include "Core/Determinism/GameTestDeterminism.h"
#include "Input/GameTestInput.h"
#include "Observe/GameTestKeyPreview.h"
#include "Operate/GameTestMove.h"
#include "Operate/GameTestSkipIf.h"
#include "Shot/GameTestShot.h"
#include "GameTest.h"
#include "GameTestSettings.h"

#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/App.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Widgets/SWindow.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"

UGameTestSubsystem* UGameTestSubsystem::Get()
{
	return GEngine != nullptr ? GEngine->GetEngineSubsystem<UGameTestSubsystem>() : nullptr;
}

// 构造与析构定义在这里而不是头文件里：成员里的 TUniquePtr 都在这个翻译单元里析构。
UGameTestSubsystem::UGameTestSubsystem() = default;
UGameTestSubsystem::~UGameTestSubsystem() = default;

void UGameTestSubsystem::Initialize(FSubsystemCollectionBase& InCollection)
{
	Super::Initialize(InCollection);

	Runner = MakeUnique<FGameTestRunner>();
	Overlay = MakeUnique<FGameTestRunOverlay>();
	LogTap.Attach();
	Evidence = MakeUnique<FGameTestEvidence>(LogTap);
	if (const UGameTestSettings* Settings = GetDefault<UGameTestSettings>())
	{
		RunHistory.SetCapacity(Settings->MaxRunHistory);
	}
	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateUObject(this, &UGameTestSubsystem::Tick), 0.0f);

	// 2.10.0：盯着 PIE 开始 / 结束（记开始时间给 fresh=code 用；run 中途不是脚本停的就中止 run）和编辑器焦点
	const TWeakObjectPtr<UGameTestSubsystem> WeakThis(this);
	GameTestEditor::BindPieEvents([WeakThis](bool bInStarted)
	{
		if (UGameTestSubsystem* Self = WeakThis.Get())
		{
			Self->OnPieEvent(bInStarted);
		}
	});
	if (GameTestEditor::IsPieRunning())
	{
		// 插件晚于 PIE 加载（热重载）：开始时间不知道，按「现在」算，宁可漏判一次重开也不误判
		GameTestPieState::NotePieStarted();
	}
	if (FSlateApplication::IsInitialized())
	{
		ActivationHandle = FSlateApplication::Get().OnApplicationActivationStateChanged().AddLambda([WeakThis](const bool bInActive)
		{
			if (UGameTestSubsystem* Self = WeakThis.Get())
			{
				Self->OnActivationChanged(bInActive);
			}
		});
	}

	UE_LOG(LogGameTest, Display, TEXT("GameTest 就绪（%s 进程）"), GIsEditor ? TEXT("编辑器") : TEXT("游戏"));
}

void UGameTestSubsystem::Deinitialize()
{
	if (TickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
		TickerHandle.Reset();
	}

	GameTestEditor::UnbindPieEvents();
	if (ActivationHandle.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().OnApplicationActivationStateChanged().Remove(ActivationHandle);
	}
	ActivationHandle.Reset();

	RootedObjects.Reset();
	Handles.Reset();
	Overlay.Reset();
	Runner.Reset();
	if (Evidence.IsValid())
	{
		// 还在等「之后」那半截的日志立刻写完，文件不留「还在收集」
		Evidence->FlushAll();
		Evidence.Reset();
	}
	LogTap.Detach();

	Super::Deinitialize();
}

void UGameTestSubsystem::LogFinishedSteps()
{
	const TArray<FGameTestStepRecord>& Steps = Runner->GetReport().Steps;
	// 开新 run 时在 StartRun 前清零；这里再兜一次：报告比记到的还短，说明换了一个 run。
	if (Steps.Num() < LastLoggedStepCount - 1)
	{
		LastLoggedStepCount = 0;
	}
	for (int32 Index = LastLoggedStepCount; Index < Steps.Num(); ++Index)
	{
		const FGameTestStepRecord& Record = Steps[Index];
		UE_LOG(LogGameTest, Display, TEXT("%s %s %s：%s"), *Record.Step.Label(), *Record.Step.Action.ToString(),
			GameTestStatus::ToString(Record.Status), *Record.Message.Left(300));
	}
	LastLoggedStepCount = FMath::Max(LastLoggedStepCount, Steps.Num());
}

bool UGameTestSubsystem::Tick(float InDeltaSeconds)
{
	// 子系统正在关（Deinitialize 先摘 ticker，但模块热重载等路径上顺序不保证）：没有执行器就什么都不做。
	if (!Runner.IsValid() || !Evidence.IsValid())
	{
		return true;
	}

	const double Now = GameTestClock::Now();
	++TickCount;
	if (!PendingAbortReason.IsEmpty())
	{
		const FString Reason = MoveTemp(PendingAbortReason);
		PendingAbortReason.Reset();
		if (Runner->IsBusy())
		{
			// 人停了游戏：整批也停，不然下一份的「确保游戏在跑」又把游戏开起来
			Batch.Cancel();
			Runner->AbortForWorld(Reason);
			UE_LOG(LogGameTest, Display, TEXT("run 已中止：%s"), *Reason);
		}
	}
	HoldFocus(Now);
	Runner->Tick(Now);
	LogFinishedSteps();
	Evidence->Tick(Now);
	DrivePendingRerun();
	DriveBatch();
	if (Overlay.IsValid())
	{
		Overlay->Tick(Runner->GetTouch(), Runner->GetBanner(), Runner->IsBusy(), Now);
	}

	// run 期间每 5 秒记一条：编辑器被节流/卡住时，这是唯一能确认"游戏线程还在走"的证据。
	if (Runner->IsBusy() && Now - LastHeartbeatLog > 5.0)
	{
		LastHeartbeatLog = Now;
		UE_LOG(LogGameTest, Display, TEXT("run 进行中：已完成 %d/%d 步（tick %lld，帧 %llu，线程 %u）"),
			Runner->GetReport().Steps.Num(), Runner->GetQueueLength(), TickCount, GFrameCounter,
			FPlatformTLS::GetCurrentThreadId());
	}

	// job 快照在"步骤数变了"或"忙碌状态变了"时刷新：读方和推送拿到的是一份自洽的报告，
	// 游戏线程也不用每帧序列化。只看步骤数会漏掉"最后一步完成、run 收尾"那次状态翻转。
	// 还要看 runId：gt.run 里会立刻推进一次，第一步就失败的 run 在两次 Tick 之间已经开始又结束，
	// 忙碌状态没变过；步骤数又碰巧和上一次 run 一样时，不看 runId 就永远不推「结束」，面板一直显示运行中。
	// 批量运行时两个场景之间执行器是空的，但整件事还没完：busy 要连着批量算，面板才不会在两个场景之间显示「已结束」
	const FGameTestReport& Report = Runner->GetReport();
	// 失败后等着自动重跑的那一帧也算忙：不然 Agent 在两次之间读到第一次的失败就当成结论了
	const bool bBusy = Runner->IsBusy() || Batch.IsActive() || PendingRerun.IsSet();
	// 走到哪一步、停没停：块里跑着、调试暂停时步骤数不变，也要刷新快照（gt.job 的 at）。
	const FGameTestFlow* Flow = Runner->GetFlow();
	const FString At = Flow != nullptr ? Flow->GetAt() : FString();
	const bool bPaused = Flow != nullptr && Flow->IsPaused();
	if (Report.Steps.Num() != LastSnapshotStepCount || bBusy != LastSnapshotBusy || CurrentRunId != LastSnapshotRunId
		|| Batch.GetSerial() != LastSnapshotBatchSerial || At != LastSnapshotAt || bPaused != LastSnapshotPaused)
	{
		LastSnapshotAt = At;
		LastSnapshotPaused = bPaused;
		LastSnapshotStepCount = Report.Steps.Num();
		LastSnapshotBusy = bBusy;
		LastSnapshotRunId = CurrentRunId;
		LastSnapshotBatchSerial = Batch.GetSerial();

		const TSharedPtr<FJsonObject> Snapshot = Report.ToJson();
		Snapshot->SetBoolField(TEXT("busy"), bBusy);
		Snapshot->SetStringField(TEXT("runId"), CurrentRunId);
		// 一共几步（total 是已完成的步数）：面板画进度条要用。
		Snapshot->SetNumberField(TEXT("planned"), Runner->GetQueueLength());
		Snapshot->SetStringField(TEXT("status"), bPaused ? TEXT("paused")
			: bBusy ? TEXT("running") : (Report.Steps.Num() > 0 ? TEXT("finished") : TEXT("idle")));
		if (bBusy && !At.IsEmpty())
		{
			Snapshot->SetStringField(TEXT("at"), At);
			// 正在跑的那一步本身（2.16.0）：面板卡片要显示「现在在跑哪个节点」，at 只是个 key，子脚本里的对不上名字
			const TSharedPtr<FJsonObject> Current = Flow != nullptr ? Flow->CurrentJson() : nullptr;
			if (Current.IsValid())
			{
				Snapshot->SetObjectField(TEXT("current"), Current);
			}
		}
		if (Flow != nullptr)
		{
			// 三段各自的进度（2.8.0）：面板显示「执行 第 3/5 步」，planned / total 留给旧面板
			if (bBusy)
			{
				Snapshot->SetStringField(TEXT("phase"), Flow->GetPhase());
			}
			Snapshot->SetObjectField(TEXT("phases"), Flow->PhaseCounts());
			const TSharedPtr<FJsonObject> Guards = Flow->GuardCounts();
			if (Guards.IsValid() && Guards->Values.Num() > 0)
			{
				Snapshot->SetObjectField(TEXT("guards"), Guards);
			}
		}
		if (Batch.HasData())
		{
			Snapshot->SetObjectField(TEXT("batch"), Batch.ToJson());
		}

		{
			FScopeLock Lock(&JobLock);
			JobSnapshot = Snapshot;
		}
		// 推给订阅方（UELink 的 gt.job 事件）：面板据此刷新进度，不用轮询。
		GameTestHooks::OnJobChanged().Broadcast(Snapshot.ToSharedRef());
	}

	return true;
}

void UGameTestSubsystem::ApplyBackgroundThrottleOverride()
{
	if (bThrottleOverridden)
	{
		return;
	}

	bool bPrevious = false;
	if (GameTestEditor::SetBackgroundThrottleEnabled(/*bInEnabled=*/false, bPrevious))
	{
		bThrottleOverridden = true;
		bPreviousThrottleValue = bPrevious;
		UE_LOG(LogGameTest, Display, TEXT("已关掉后台节流（编辑器不在前台时也要持续 Tick）"));
	}
}

void UGameTestSubsystem::RestoreBackgroundThrottle()
{
	if (!bThrottleOverridden)
	{
		return;
	}

	bool bIgnored = false;
	GameTestEditor::SetBackgroundThrottleEnabled(bPreviousThrottleValue, bIgnored);
	bThrottleOverridden = false;
}

TSharedPtr<FGameTestScript> UGameTestSubsystem::BuildScript(const FGameTestScenarioRun& InRun, const FGameTestRunConfig& InConfig, TSharedPtr<FJsonObject>& OutResult, TSharedPtr<FJsonObject>& OutPie) const
{
	OutPie.Reset();
	FGameTestDiagSink Sink;
	FGameTestScriptParser Parser(UGameTestSettings::ResolveScenarioRootDir(), Sink, InConfig.ScriptOptions);
	const FString RunName = InRun.Name.IsEmpty() ? TEXT("run") : InRun.Name;
	// 从场景文件跑：整份场景（params、vars、objects、guards、块）；临时步骤只有步骤。
	const TSharedRef<FGameTestScript> Script = InRun.Json.IsValid() ? Parser.ParseScript(InRun.Json, InRun.Scenario)
		: Parser.ParseSteps(InRun.Steps, RunName);

	// 前置步骤（运行配置的 setup）：只在从场景文件跑时加在最前面，场景写了 "setup": false 的不加；
	// 「从这一步开始运行」和 Agent 直接给步骤的临时运行没有场景路径，也不加——它们接着当前状态跑。
	if (!InRun.Scenario.IsEmpty() && !InRun.bSkipSetup && InConfig.Setup.Num() > 0)
	{
		const TSharedRef<FGameTestScript> Setup = Parser.ParseSteps(InConfig.Setup, TEXT("_settings"), TEXT("_settings.setup"));
		for (const TSharedRef<FGameTestNode>& Node : Setup->Steps.Nodes)
		{
			Node->Step.bSetup = true;
		}
		Script->Setup.Nodes.Insert(Setup->Steps.Nodes, 0);
	}

	// 2.10.0：确保游戏在跑。插在项目前置步骤前面（前置里的 GM 要游戏世界）；只在从场景文件跑时插，
	// 临时步骤和「从这一步开始运行」接着当前状态跑。脚本自己写了 pie.start / level.load 的不插（见 GameTestPiePlan::Resolve）
	if (!InRun.Scenario.IsEmpty() && InRun.Json.IsValid())
	{
		const FGameTestPiePlan Plan = GameTestPiePlan::Resolve(*Script, InRun.Json->TryGetField(TEXT("pie")), InConfig.Pie, InRun.Params);
		OutPie = Plan.ToJson();
		const TArray<TSharedPtr<FJsonObject>> PieSteps = GameTestPiePlan::MakeSteps(Plan);
		if (PieSteps.Num() > 0)
		{
			const TSharedRef<FGameTestScript> Auto = Parser.ParseSteps(PieSteps, TEXT("_pie"), TEXT("_pie.setup"));
			for (const TSharedRef<FGameTestNode>& Node : Auto->Steps.Nodes)
			{
				Node->Step.bSetup = true;
				Node->Step.bAuto = true;
			}
			Script->Setup.Nodes.Insert(Auto->Steps.Nodes, 0);
		}
	}

	Script->CalledPaths = Parser.GetCalledPaths();

	if (Sink.HasErrors())
	{
		TArray<FString> Lines;
		Sink.AppendErrorLines(Lines);
		OutResult = MakeShared<FJsonObject>();
		OutResult->SetBoolField(TEXT("ok"), false);
		OutResult->SetStringField(TEXT("error"), FString::Printf(TEXT("%s 写错了（gt.validate 看全部）：%s"),
			InRun.Scenario.IsEmpty() ? *RunName : *InRun.Scenario, *FString::Join(Lines, TEXT("；"))));
		TArray<TSharedPtr<FJsonValue>> Diagnostics;
		for (const FGameTestDiag& Diag : Sink.GetAll())
		{
			Diagnostics.Add(MakeShared<FJsonValueObject>(Diag.ToJson()));
		}
		OutResult->SetArrayField(TEXT("diagnostics"), Diagnostics);
		return nullptr;
	}
	return Script;
}

bool UGameTestSubsystem::StartRunOnGameThread(const FGameTestScenarioRun& InRun, FString& OutRunId, bool& bOutAlreadyFinished, TSharedPtr<FJsonObject>& OutResult)
{
	bOutAlreadyFinished = false;
	OutRunId.Reset();
	const FString& InName = InRun.Name;
	const int32 InRevision = InRun.Revision;
	const int32 InStepDelayMs = InRun.StepDelayMs;

	// 项目运行配置（场景根的 _settings.json）：守护、UI 等待上限、脚本开关。写错了整次不跑——
	// 守护没生效却照跑，弹窗挡住时只会看到一串莫名其妙的超时。
	FGameTestRunConfig RunConfig;
	FString ConfigError;
	if (!GameTestRunConfig::Load(RunConfig, ConfigError))
	{
		OutResult = MakeShared<FJsonObject>();
		OutResult->SetBoolField(TEXT("ok"), false);
		OutResult->SetStringField(TEXT("error"), ConfigError);
		return false;
	}

	// 整棵脚本先解析好（块、条件、表达式、call 的子脚本）：错在配置上，让它整体失败比跑一半更安全。
	TSharedPtr<FJsonObject> PiePlan;
	const TSharedPtr<FGameTestScript> Script = BuildScript(InRun, RunConfig, OutResult, PiePlan);
	if (!Script.IsValid())
	{
		return false;
	}

	const FString RunName = InName.IsEmpty() ? TEXT("run") : InName;
	const int32 RunSequence = RunCounter.Increment();
	OutRunId = GameTestRun::MakeRunId(RunName, RunSequence);

	// 目录名清掉非法字符、带行名和运行序号（2.21.0）：同一秒里跑几次也各有各的目录
	const FString OutputDir = GameTestRunFiles::MakeDir(GameTestShot::GetOutputRootDir(), RunName, InRun.Row, FDateTime::UtcNow(), RunSequence);

	ApplyBackgroundThrottleOverride();

	FGameTestRunRequest Request;
	Request.Name = RunName;
	Request.Scenario = InRun.Scenario;
	Request.RunId = OutRunId;
	Request.Revision = InRevision;
	Request.Row = InRun.Row;
	Request.OutputDir = OutputDir;
	Request.Script = Script;
	Request.Params = InRun.Params;
	Request.Debug = InRun.Debug;
	Request.ScenarioRoot = UGameTestSettings::ResolveScenarioRootDir();
	Request.ScriptOptions = RunConfig.ScriptOptions;
	Request.Guards = RunConfig.ParsedGuards;
	Request.Pie = PiePlan;
	// 2.15.0：开跑那一刻的场景、被 call 的子脚本、运行配置拷进 run 目录（版本管理外的场景也留得下这次跑的是哪一版）
	Request.Snapshot = GameTestRunSnapshot::Save(Request.ScenarioRoot, InRun.Scenario, Script->CalledPaths, OutputDir);
	Request.bFailOnScriptErrors = RunConfig.ScriptErrors == TEXT("fail");
	// 失败前回放（2.13.0）和第几次跑（rerunOnFail 自动重跑时 > 1）
	Request.bReplay = RunConfig.bReplay;
	Request.ReplayFps = RunConfig.ReplayFps;
	Request.ReplaySeconds = RunConfig.ReplaySeconds;
	Request.ReplayMaxWidth = RunConfig.ReplayMaxWidth;
	Request.Attempt = InRun.Attempt;
	Request.FirstRunId = InRun.FirstRunId;
	const int32 Reruns = RerunsFor(InRun, RunConfig.RerunOnFail);
	bHoldFocus = RunConfig.Focus == TEXT("hold");
	if (Overlay.IsValid())
	{
		Overlay->SetEnabled(RunConfig.bOverlay);
		Overlay->SetScale(RunConfig.OverlayScale);
		Overlay->SetLineWidth(RunConfig.OverlayLineWidth);
		Overlay->SetStepWindow(RunConfig.bStepWindow);
	}
	FocusLostAt = 0.0;
	if (const UGameTestSettings* Settings = GetDefault<UGameTestSettings>())
	{
		Request.DefaultStepTimeoutMs = Settings->DefaultStepTimeoutMs;
		Request.StepDelayMs = Settings->StepDelayMs;
	}
	if (InStepDelayMs >= 0)
	{
		Request.StepDelayMs = InStepDelayMs;
	}

	// UI 等待上限：场景 > 运行配置 > 项目设置
	Request.UiWaitTimeoutMs = InRun.UiWaitTimeoutMs >= 0 ? InRun.UiWaitTimeoutMs
		: RunConfig.UiWaitTimeoutMs >= 0 ? RunConfig.UiWaitTimeoutMs
		: (GetDefault<UGameTestSettings>() != nullptr ? GetDefault<UGameTestSettings>()->UiWaitTimeoutMs : 0);
	// 点击方式：场景 > 运行配置 > 默认 code（不动鼠标）
	Request.ClickVia = !InRun.ClickVia.IsEmpty() ? InRun.ClickVia : !RunConfig.ClickVia.IsEmpty() ? RunConfig.ClickVia : FString(TEXT("code"));
	// move 步骤的默认设置：场景的 move 段盖在运行配置的 move 段上
	Request.MoveDefaults = GameTestMove::MergeDefaults(RunConfig.Move, InRun.Move);
	// UI 操作间隔：运行配置 > 默认 1 秒（和录制时的手速无关，录的场景 stepDelayMs 是 0）
	Request.UiStepGapMs = RunConfig.UiStepGapMs >= 0 ? RunConfig.UiStepGapMs : GameTestRunConfig::DefaultUiStepGapMs;
	// 已达成就跳过：运行配置 > 场景顶层 > 这次运行的「全部照做」（两处都在读文件时校验过，这里不会失败）
	{
		FString SkipError;
		if (RunConfig.SkipIf.IsValid())
		{
			GameTestSkipIf::ApplyOptions(*RunConfig.SkipIf, Request.SkipIf, SkipError);
		}
		if (InRun.SkipIf.IsValid())
		{
			GameTestSkipIf::ApplyOptions(*InRun.SkipIf, Request.SkipIf, SkipError);
		}
		if (InRun.bIgnoreSkipIf)
		{
			Request.SkipIf.bEnabled = false;
		}
	}

	// 种子：gt.run seed > 运行配置 randomSeed > 按时间现生成（GameTestDeterminism，报告里记下来）
	GameTestDeterminism::ApplySeed(InRun.Seed, RunConfig.RandomSeed, Request);
	UE_LOG(LogGameTest, Display, TEXT("run '%s' 随机种子 %d（%s）"), *RunName, Request.RandomSeed.Get(0), Request.bSeedFixed ? TEXT("固定") : TEXT("按时间"));
	// 时间缩放：脚本顶层 timeScale（2.15.0）> 运行配置 timeScale
	Request.TimeScale = Script->TimeScale > 0.0f ? Script->TimeScale : RunConfig.TimeScale;
	Request.UiLint = RunConfig.UiLint;

	FString StartError;
	FGameTestRuntimeState RuntimeState;
	RuntimeState.Handles = &Handles;
	RuntimeState.RootedObjects = &RootedObjects;
	RuntimeState.LogTap = &LogTap;
	// 块进出、循环第几轮、守护、暂停：推给面板（UELink 的 gt.flow 事件），调试视图不用轮询。
	RuntimeState.OnFlowEvent = [](const TSharedRef<FJsonObject>& InEvent)
	{
		GameTestHooks::OnFlowEvent().Broadcast(InEvent);
	};
	Evidence->BeginRun();
	const UGameTestSettings* EvidenceSettings = GetDefault<UGameTestSettings>();
	if (EvidenceSettings == nullptr || EvidenceSettings->bCaptureFailureEvidence)
	{
		RuntimeState.OnStepFailed = [this](FGameTestStepRecord& InOutRecord, const FString& InRunDir)
		{
			// 失败这一步先写进日志再留证据：证据里「失败前」的日志要看得到前面每一步和这一步为什么失败。
			// 这时记录还没进报告，记下它已经写过，后面按报告补日志时跳过它。
			if (Runner.IsValid())
			{
				LogFinishedSteps();
				UE_LOG(LogGameTest, Display, TEXT("%s %s %s：%s"), *InOutRecord.Step.Label(), *InOutRecord.Step.Action.ToString(),
					GameTestStatus::ToString(InOutRecord.Status), *InOutRecord.Message.Left(300));
				LastLoggedStepCount = Runner->GetReport().Steps.Num() + 1;
			}
			// 留证据只是附加信息：子系统正在关时没有 Evidence，跳过就好，不影响这一步的结论。
			if (Evidence.IsValid())
			{
				Evidence->Capture(InOutRecord, InRunDir, &Handles);
			}
		};
	}

	LastLoggedStepCount = 0;
	// 不用真实鼠标的 run 用虚拟光标：input.cursor、拖动、滚轮、鼠标键都不移系统光标
	GameTestInput::SetVirtualCursor(!Request.ClickVia.Equals(TEXT("pointer"), ESearchCase::IgnoreCase));
	const bool bStarted = Runner->StartRun(
		Request,
		RuntimeState,
		[this, OutputDir, Reruns, RunCopy = InRun](const FGameTestReport& InReport)
		{
			RestoreBackgroundThrottle();
			// 可选模块在这里清掉本次 run 留下的状态（EnhancedInput 模块停掉输入注入）。
			GameTestInput::ReleaseHeldKeys();
			// 虚拟光标回到默认、忘掉这次 run 摆过的位置（要在松键之后：松鼠标键还要用这个位置）。
			// 不清的话，run 外单独发的鼠标事件会落在上一次 run 最后点的地方。
			GameTestInput::SetVirtualCursor(/*bInVirtual=*/true);
			GameTestHooks::OnRunFinished().Broadcast();
			GameTestCodeFreshness::ClearRunStale();
			WriteReportFile(InReport, OutputDir);
			// 历史里记下产物目录（相对项目根）：面板据此找截图和 report.json。
			const FString OutputRelative = GameTestShot::ToProjectRelative(OutputDir);
			const TSharedPtr<FJsonObject> Summary = InReport.ToJson();
			Summary->SetStringField(TEXT("outputDir"), OutputRelative);
			RunHistory.Add(Summary);
			// 失败了还能自动重跑（2.13.0）：这一次不进历史、不记批量的账，下一帧原样再跑；以重跑的结论为准
			// （再跑通过记 flaky「时好时坏」，还失败记 failed），两次的报告都留在 gt.runs 里
			// 人为停止的不重跑（2.21.0）：以前停止也算失败，点了停止下一帧又自动从头跑一遍
			if (InReport.ShouldRerun(Reruns))
			{
				FGameTestScenarioRun Next = RunCopy;
				Next.Attempt = RunCopy.Attempt + 1;
				Next.FirstRunId = RunCopy.FirstRunId.IsEmpty() ? InReport.RunId : RunCopy.FirstRunId;
				Next.RerunOnFail = Reruns - 1;
				// 用同一个种子再跑：随机数一样还时好时坏，才说明是时序、等待这类不稳定，不是随机到了别的分支
				if (InReport.Seed.IsSet() && !Next.Seed.IsSet())
				{
					Next.Seed = InReport.Seed;
				}
				PendingRerun = MoveTemp(Next);
				PendingRerunReport = InReport;
				PendingRerunOutputDir = OutputRelative;
				UE_LOG(LogGameTest, Display, TEXT("run '%s' 失败，按 rerunOnFail 原样再跑一次（第 %d 次）"), *InReport.Name, RunCopy.Attempt + 1);
			}
			else
			{
				// 按场景文件的历史（跨会话，列表上的历史条）和批量运行的记账
				GameTestHistory::Record(InReport, OutputRelative);
				Batch.OnRunFinished(InReport);
			}
			PruneOldRuns();
			LogFinishedSteps();
			UE_LOG(LogGameTest, Display, TEXT("run '%s' 结束：ok=%d，步骤 %d 条"),
				*InReport.Name, InReport.bSucceeded ? 1 : 0, InReport.Steps.Num());
		},
		StartError);

	if (!bStarted)
	{
		RestoreBackgroundThrottle();

		OutResult = MakeShared<FJsonObject>();
		OutResult->SetBoolField(TEXT("ok"), false);
		OutResult->SetStringField(TEXT("error"), StartError);
		return false;
	}

	CurrentRunId = OutRunId;
	NoteCodeFreshness(RunConfig);

	// 立刻推进一次：同步步骤不需要等下一帧，调用方一次调用就能拿到结果。
	Runner->Tick(GameTestClock::Now());
	bOutAlreadyFinished = !Runner->IsBusy();
	return true;
}

TSharedPtr<FJsonObject> UGameTestSubsystem::BuildOutcomeJson(bool bInAlreadyFinished) const
{
	const FGameTestReport& Report = Runner->GetReport();

	const TSharedPtr<FJsonObject> Result = Report.ToJson();
	Result->SetBoolField(TEXT("ok"), bInAlreadyFinished ? Report.bSucceeded : false);
	Result->SetBoolField(TEXT("finished"), bInAlreadyFinished);
	Result->SetStringField(TEXT("runId"), CurrentRunId);

	// 已经跑完（或单步立刻出结果）时，把最后一条记录摊到顶层：
	// 调用方最关心的就是"这一步成不成、说了什么、看什么"。
	if (bInAlreadyFinished && Report.Steps.Num() > 0)
	{
		const FGameTestStepRecord& Last = Report.Steps.Last();
		Result->SetStringField(TEXT("status"), GameTestStatus::ToString(Last.Status));
		Result->SetStringField(TEXT("message"), Last.Message);
		Result->SetStringField(TEXT("action"), Last.Step.Action.ToString());
		if (Last.Payload.IsValid())
		{
			Result->SetObjectField(TEXT("payload"), Last.Payload);
		}
	}
	else
	{
		Result->SetStringField(TEXT("hint"), TEXT("步骤还没跑完：进度会推送 gt.job 事件，也可以用 gt.job 查"));
	}

	return Result;
}

void UGameTestSubsystem::RunStepInline(const TSharedPtr<FJsonObject>& InStepJson, TSharedPtr<FJsonObject>& OutResult)
{
	checkf(IsInGameThread(), TEXT("GameTest 的入口必须在游戏线程上调用（UELink 的操作本来就在游戏线程执行）"));

	if (RefuseDuringBatch(OutResult))
	{
		return;
	}

	FGameTestScenarioRun Run;
	Run.Steps.Add(InStepJson);
	Run.Name = TEXT("step");

	FString RunId;
	bool bAlreadyFinished = false;
	if (!StartRunOnGameThread(Run, RunId, bAlreadyFinished, OutResult))
	{
		return;
	}

	OutResult = BuildOutcomeJson(bAlreadyFinished);
}

bool UGameTestSubsystem::BeginScenarioRun(const TArray<TSharedPtr<FJsonObject>>& InSteps, const FString& InName, int32 InRevision, FString& OutRunId, TSharedPtr<FJsonObject>& OutResult, int32 InStepDelayMs)
{
	checkf(IsInGameThread(), TEXT("GameTest 的入口必须在游戏线程上调用（UELink 的操作本来就在游戏线程执行）"));

	FGameTestScenarioRun Run;
	Run.Steps = InSteps;
	Run.Name = InName;
	Run.Revision = InRevision;
	Run.StepDelayMs = InStepDelayMs;
	return BeginScenarioFileRun(Run, OutRunId, OutResult);
}

bool UGameTestSubsystem::BeginScenarioFileRun(const FGameTestScenarioRun& InRun, FString& OutRunId, TSharedPtr<FJsonObject>& OutResult)
{
	checkf(IsInGameThread(), TEXT("GameTest 的入口必须在游戏线程上调用（UELink 的操作本来就在游戏线程执行）"));

	if (RefuseDuringBatch(OutResult))
	{
		return false;
	}

	bool bAlreadyFinished = false;
	if (!StartRunOnGameThread(InRun, OutRunId, bAlreadyFinished, OutResult))
	{
		return false;
	}

	OutResult = BuildOutcomeJson(bAlreadyFinished);
	return true;
}

bool UGameTestSubsystem::RefuseDuringBatch(TSharedPtr<FJsonObject>& OutResult)
{
	if (Batch.IsActive())
	{
		OutResult = MakeShared<FJsonObject>();
		OutResult->SetBoolField(TEXT("ok"), false);
		OutResult->SetStringField(TEXT("error"), TEXT("批量运行还在进行：等它跑完，或先 gt.stop 取消整批"));
		return true;
	}
	// 单独跑一个场景或一步：上一份批量的结果不再挂在作业快照上，免得面板把它当成这次的
	Batch.Clear();
	return false;
}

bool UGameTestSubsystem::BeginBatch(const TArray<FString>& InScenarios, const FString& InLabel, TSharedPtr<FJsonObject>& OutResult)
{
	checkf(IsInGameThread(), TEXT("GameTest 的入口必须在游戏线程上调用（UELink 的操作本来就在游戏线程执行）"));

	OutResult = MakeShared<FJsonObject>();
	if (Batch.IsActive() || Runner->IsBusy())
	{
		OutResult->SetBoolField(TEXT("ok"), false);
		OutResult->SetStringField(TEXT("error"), TEXT("已经有 run 或批量在跑：等它结束，或先 gt.stop"));
		return false;
	}
	if (InScenarios.Num() == 0)
	{
		OutResult->SetBoolField(TEXT("ok"), false);
		OutResult->SetStringField(TEXT("error"), TEXT("没有要跑的场景"));
		return false;
	}

	const FString BatchId = GameTestRun::MakeRunId(TEXT("batch"), RunCounter.Increment());
	Batch.Start(BatchId, InLabel, InScenarios);
	UE_LOG(LogGameTest, Display, TEXT("批量运行 %s（%s）：%d 个场景"), *BatchId, *InLabel, InScenarios.Num());

	// 立刻起第一个：和单个场景一样，第一步能同步做完的在这次调用里就有结果
	DriveBatch();

	OutResult->SetBoolField(TEXT("ok"), true);
	OutResult->SetStringField(TEXT("batchId"), BatchId);
	OutResult->SetObjectField(TEXT("batch"), Batch.ToJson());
	return true;
}

int32 UGameTestSubsystem::RerunsFor(const FGameTestScenarioRun& InRun, int32 InConfigRerun) const
{
	// 临时步骤、调试跑法不重跑：前者是 Agent 探路，后者是人在看现场，自动重跑只会打乱
	const FGameTestDebugOptions& Debug = InRun.Debug;
	if (InRun.Scenario.IsEmpty() || Debug.bPauseOnFail || !Debug.From.IsEmpty() || !Debug.To.IsEmpty() || !Debug.Through.IsEmpty() || Debug.Breakpoints.Num() > 0)
	{
		return 0;
	}
	if (InRun.RerunOnFail >= 0)
	{
		return FMath::Clamp(InRun.RerunOnFail, 0, 3);
	}
	// 没指定：批量（含夜间回归）按运行配置，默认 1；单跑默认不重跑（人或 Agent 正看着）
	return Batch.IsActive() ? (InConfigRerun >= 0 ? FMath::Clamp(InConfigRerun, 0, 3) : 1) : 0;
}

void UGameTestSubsystem::DrivePendingRerun()
{
	if (!PendingRerun.IsSet() || Runner->IsBusy())
	{
		return;
	}
	const FGameTestScenarioRun Run = PendingRerun.GetValue();
	PendingRerun.Reset();
	FString RunId;
	bool bAlreadyFinished = false;
	TSharedPtr<FJsonObject> Result;
	if (!StartRunOnGameThread(Run, RunId, bAlreadyFinished, Result))
	{
		// 重跑没能开始（文件被改坏了…）：按第一次的失败收账，批量接着往下走
		FString Reason;
		UE_LOG(LogGameTest, Warning, TEXT("自动重跑没能开始（%s），按第一次的失败算"),
			Result.IsValid() && Result->TryGetStringField(TEXT("error"), Reason) ? *Reason : TEXT("原因不明"));
		GameTestHistory::Record(PendingRerunReport, PendingRerunOutputDir);
		Batch.OnRunFinished(PendingRerunReport);
		return;
	}
	CurrentRunId = RunId;
}

bool UGameTestSubsystem::BeginBatchItems(TArray<FGameTestBatchItem>&& InItems, const FString& InLabel, TSharedPtr<FJsonObject>& OutResult)
{
	checkf(IsInGameThread(), TEXT("GameTest 的入口必须在游戏线程上调用（UELink 的操作本来就在游戏线程执行）"));

	OutResult = MakeShared<FJsonObject>();
	if (Batch.IsActive() || Runner->IsBusy())
	{
		OutResult->SetBoolField(TEXT("ok"), false);
		OutResult->SetStringField(TEXT("error"), TEXT("已经有 run 或批量在跑：等它结束，或先 gt.stop"));
		return false;
	}
	if (InItems.Num() == 0)
	{
		OutResult->SetBoolField(TEXT("ok"), false);
		OutResult->SetStringField(TEXT("error"), TEXT("参数表里没有要跑的行"));
		return false;
	}

	const FString BatchId = GameTestRun::MakeRunId(TEXT("batch"), RunCounter.Increment());
	const int32 RowCount = InItems.Num();
	Batch.StartItems(BatchId, InLabel, MoveTemp(InItems));
	UE_LOG(LogGameTest, Display, TEXT("按表跑 %s（%s）：%d 行"), *BatchId, *InLabel, RowCount);
	DriveBatch();

	OutResult->SetBoolField(TEXT("ok"), true);
	OutResult->SetStringField(TEXT("batchId"), BatchId);
	OutResult->SetObjectField(TEXT("batch"), Batch.ToJson());
	return true;
}

void UGameTestSubsystem::DriveBatch()
{
	if (!Batch.IsActive() || Runner->IsBusy() || PendingRerun.IsSet())
	{
		return;
	}

	const int32 Index = Batch.TakeNext();
	if (Index == INDEX_NONE)
	{
		if (Batch.FinishIfDone())
		{
			UE_LOG(LogGameTest, Display, TEXT("批量运行结束：通过 %d，失败 %d"),
				Batch.Count(TEXT("passed")), Batch.Count(TEXT("failed")) + Batch.Count(TEXT("error")));
		}
		return;
	}

	// 一帧只起一个：前一个刚收尾，给 UMG 和 PIE 一帧喘气（上一个场景可能刚 pie.stop）
	FGameTestScenarioRun Run;
	FString Error;
	if (!GameTestScenario::LoadForRun(UGameTestSettings::ResolveScenarioRootDir(), Batch.GetItem(Index).Scenario, Run, Error))
	{
		Batch.MarkError(Index, Error);
		return;
	}
	// 按表跑（2.13.0）：这一行的参数盖在场景 params 的默认值上，和单跑时 gt.run params 一样
	const FGameTestBatchItem& Item = Batch.GetItem(Index);
	if (Item.Params.IsValid())
	{
		Run.Params = Item.Params;
	}
	Run.Row = Item.Row;

	FString RunId;
	bool bAlreadyFinished = false;
	TSharedPtr<FJsonObject> Result;
	if (!StartRunOnGameThread(Run, RunId, bAlreadyFinished, Result))
	{
		FString Reason;
		Batch.MarkError(Index, Result.IsValid() && Result->TryGetStringField(TEXT("error"), Reason) ? Reason : TEXT("run 没能开始"));
		return;
	}
	Batch.MarkStarted(Index, RunId, Run.Name);
}

void UGameTestSubsystem::CancelCurrentRun()
{
	// 等着自动重跑的不跑了：按第一次的失败收账
	if (PendingRerun.IsSet())
	{
		PendingRerun.Reset();
		GameTestHistory::Record(PendingRerunReport, PendingRerunOutputDir);
		Batch.OnRunFinished(PendingRerunReport);
	}
	// 先停批量再停当前 run：不然当前 run 一收尾，下一帧批量又起下一个
	Batch.Cancel();
	if (Runner.IsValid())
	{
		Runner->Cancel(TEXT("收到 stop 请求"));
	}
	// 人按了停止：画面上 GameTest 画的东西立刻撤掉，不留「最后一步」的余影（正常跑完才留 2.5 秒给人看）。
	if (Overlay.IsValid())
	{
		Overlay->Clear();
	}
	GameTestKeyPreview::Clear();
}

TSharedPtr<FJsonObject> UGameTestSubsystem::BuildHealthJson() const
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("ok"), true);
	Json->SetStringField(TEXT("plugin"), TEXT("GameTest"));
	Json->SetStringField(TEXT("process"), GIsEditor ? TEXT("editor") : TEXT("game"));
	Json->SetBoolField(TEXT("busy"), Runner.IsValid() && Runner->IsBusy());
	Json->SetStringField(TEXT("runId"), CurrentRunId);
	// 活性证据：AI 用它区分"编辑器真的卡死"与"只是这一步还没跑完"。
	Json->SetNumberField(TEXT("ticks"), static_cast<double>(TickCount));
	Json->SetNumberField(TEXT("frame"), static_cast<double>(GFrameCounter));
	Json->SetObjectField(TEXT("editor"), GameTestEditor::BuildStatusJson());
	// 2.10.0：PIE 什么时候开的、代码是不是比它新（fresh=code 据此重开）
	Json->SetObjectField(TEXT("pie"), GameTestPieState::ToJson(GameTestEditor::IsPieRunning()));

	UWorld* World = GameTestWorld::FindGameWorld();
	Json->SetBoolField(TEXT("worldPresent"), World != nullptr);
	Json->SetBoolField(TEXT("playable"), GameTestWorld::IsPlayable(World));
	if (World != nullptr)
	{
		Json->SetStringField(TEXT("map"), World->GetOutermost()->GetName());
	}

	// 可选模块的字段（如 EnhancedInput 的 activeInjections）。
	GameTestHooks::OnHealth().Broadcast(*Json);
	return Json;
}

TSharedPtr<FJsonObject> UGameTestSubsystem::BuildJobJson() const
{
	FScopeLock Lock(&JobLock);
	if (!JobSnapshot.IsValid())
	{
		const TSharedPtr<FJsonObject> Idle = MakeShared<FJsonObject>();
		Idle->SetStringField(TEXT("status"), TEXT("idle"));
		Idle->SetBoolField(TEXT("busy"), false);
		return Idle;
	}

	return JobSnapshot;
}

TSharedPtr<FJsonObject> UGameTestSubsystem::BuildActionsJson() const
{
	const TSharedPtr<FJsonObject> Json = GameTestActions::DescribeAll();
	Json->SetBoolField(TEXT("editorAvailable"), GameTestEditor::IsAvailable());
	// 2.0.0：对象引用的比较、算出状态、关闭方式（docs/game-test-ref.md 3.2 / 3.4 / 5.2），面板按它核对自己的表
	const TSharedRef<FJsonObject> Compares = FGameTestCompareRegistry::Describe();
	const TArray<TSharedPtr<FJsonValue>>* CompareItems = nullptr;
	if (Compares->TryGetArrayField(TEXT("compares"), CompareItems) && CompareItems != nullptr)
	{
		Json->SetArrayField(TEXT("compares"), *CompareItems);
	}
	TArray<TSharedPtr<FJsonValue>> States;
	for (const TSharedRef<IGameTestState>& State : FGameTestStateRegistry::Get().GetAll())
	{
		const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("prop"), TEXT(":") + State->GetKey().ToString());
		Item->SetStringField(TEXT("kind"), FGameTestPropKind::Name(State->GetKind()));
		const EGameTestStateScope Scope = State->GetScope();
		Item->SetStringField(TEXT("on"), Scope == EGameTestStateScope::Widget ? TEXT("widget") : Scope == EGameTestStateScope::Actor ? TEXT("actor") : TEXT("any"));
		Item->SetStringField(TEXT("summary"), State->GetSummary());
		if (!State->IsStable())
		{
			Item->SetBoolField(TEXT("changing"), true);
		}
		States.Add(MakeShared<FJsonValueObject>(Item));
	}
	Json->SetArrayField(TEXT("states"), States);
	TArray<TSharedPtr<FJsonValue>> Closers;
	for (const TSharedRef<IGameTestCloser>& Closer : GameTestClosers::Get().GetAll())
	{
		const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("by"), Closer->GetKey().ToString());
		Item->SetStringField(TEXT("summary"), Closer->GetSummary());
		TArray<TSharedPtr<FJsonValue>> Fields;
		for (const FString& Field : Closer->GetFields())
		{
			Fields.Add(MakeShared<FJsonValueString>(Field));
		}
		Item->SetArrayField(TEXT("fields"), Fields);
		Closers.Add(MakeShared<FJsonValueObject>(Item));
	}
	Json->SetArrayField(TEXT("closers"), Closers);
	return Json;
}

TSharedPtr<FJsonObject> UGameTestSubsystem::BuildScenariosJson() const
{
	const FString RootDir = UGameTestSettings::ResolveScenarioRootDir();
	// rootDir 给人看：在项目里就写相对项目的路径，在项目外（ProjectDoc）就写绝对路径
	FString RelativeRoot = RootDir;
	FPaths::MakePathRelativeTo(RelativeRoot, *FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()));
	if (RelativeRoot.StartsWith(TEXT("..")))
	{
		RelativeRoot = RootDir;
	}

	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("rootDir"), RelativeRoot);
	Json->SetStringField(TEXT("absoluteRootDir"), RootDir);

	TArray<TSharedPtr<FJsonValue>> Items;
	for (const FGameTestScenarioInfo& Info : GameTestScenario::ScanDirectory(RootDir))
	{
		const TSharedPtr<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("name"), Info.Name);
		Item->SetStringField(TEXT("relativePath"), Info.RelativePath);
		Item->SetStringField(TEXT("_note"), Info.Note);
		Item->SetNumberField(TEXT("steps"), Info.StepCount);
		Item->SetNumberField(TEXT("revision"), Info.Revision);

		TArray<TSharedPtr<FJsonValue>> TagValues;
		TagValues.Reserve(Info.Tags.Num());
		for (const FString& Tag : Info.Tags)
		{
			TagValues.Add(MakeShared<FJsonValueString>(Tag));
		}
		Item->SetArrayField(TEXT("tags"), TagValues);

		if (!Info.ParseError.IsEmpty())
		{
			// 坏场景仍进清单：静默跳过会让"我明明写了这个文件"变成查不出来的问题。
			Item->SetStringField(TEXT("parseError"), Info.ParseError);
		}

		Items.Add(MakeShared<FJsonValueObject>(Item));
	}

	Json->SetArrayField(TEXT("scenarios"), Items);
	Json->SetNumberField(TEXT("total"), Items.Num());
	return Json;
}

TSharedPtr<FJsonObject> UGameTestSubsystem::BuildRunsJson() const
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();

	TArray<TSharedPtr<FJsonValue>> Items;
	for (const TSharedPtr<FJsonObject>& Summary : RunHistory.ListSummaries())
	{
		Items.Add(MakeShared<FJsonValueObject>(Summary));
	}

	Json->SetArrayField(TEXT("runs"), Items);
	Json->SetNumberField(TEXT("total"), Items.Num());
	if (Items.Num() == 0)
	{
		Json->SetStringField(TEXT("hint"), TEXT("本次会话还没有跑过任何 run（历史只保留内存里的最近若干次；产物目录下的 report.json 不受影响）"));
	}

	return Json;
}

TSharedPtr<FJsonObject> UGameTestSubsystem::BuildRunJson(const FString& InRunId) const
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();

	// 2.10.0：还在跑的 run 也认，给当前快照并标 running（以前回「历史里没有」，Agent 以为 runId 写错了）
	if (Runner.IsValid() && Runner->IsBusy() && InRunId == CurrentRunId)
	{
		const TSharedPtr<FJsonObject> Live = Runner->GetReport().ToJson();
		Live->SetBoolField(TEXT("running"), true);
		const FGameTestFlow* Flow = Runner->GetFlow();
		if (Flow != nullptr)
		{
			Live->SetStringField(TEXT("phase"), Flow->GetPhase());
			Live->SetStringField(TEXT("at"), Flow->GetAt());
		}
		Json->SetBoolField(TEXT("ok"), true);
		Json->SetObjectField(TEXT("report"), Live);
		return Json;
	}

	const TSharedPtr<FJsonObject> Report = RunHistory.Find(InRunId);
	if (!Report.IsValid())
	{
		Json->SetBoolField(TEXT("ok"), false);
		Json->SetStringField(TEXT("error"), FString::Printf(
			TEXT("历史里没有 runId '%s'（只有本次会话最近 %d 次；完整清单见 gt.runs）"), *InRunId, RunHistory.Num()));
		return Json;
	}

	Json->SetBoolField(TEXT("ok"), true);
	Json->SetObjectField(TEXT("report"), Report);
	return Json;
}

void UGameTestSubsystem::NoteCodeFreshness(const FGameTestRunConfig& InConfig)
{
	// 2.15.0（O11）：源码比游戏读的产物新 = 改了还没编译，跑的是旧代码。只提醒、不拦：
	// 报告 environment 记一条 codeStale，失败步骤的分诊据此归到 env（GameTestTriageEnv）
	FString Stale;
	if (GameTestCodeFreshness::CheckAtRunStart(InConfig.CodeDirs, InConfig.SourceDirs, Stale))
	{
		UE_LOG(LogGameTest, Warning, TEXT("%s"), *Stale);
		NoteEnvironment(TEXT("codeStale"), Stale);
	}
}

void UGameTestSubsystem::NoteEnvironment(const FString& InKind, const FString& InNote)
{
	if (Runner.IsValid() && Runner->IsBusy())
	{
		Runner->AddEnvironmentEvent(InKind, InNote);
	}
}

void UGameTestSubsystem::OnPieEvent(bool bInStarted)
{
	if (bInStarted)
	{
		GameTestPieState::NotePieStarted();
	}
	else
	{
		GameTestPieState::NotePieEnded();
	}
	if (!Runner.IsValid() || !Runner->IsBusy())
	{
		return;
	}
	const bool bExpected = Runner->IsChangingWorld();
	const TCHAR* Kind = bInStarted ? TEXT("pieStarted") : TEXT("pieEnded");
	if (bExpected)
	{
		Runner->AddEnvironmentEvent(Kind, TEXT("脚本自己开 / 停的"));
		return;
	}
	if (bInStarted)
	{
		// 不是脚本开的 PIE：前面结束时已经中止过；这里只记一笔（比如 pie=none 的编辑器测试期间有人开了游戏）
		Runner->AddEnvironmentEvent(Kind, TEXT("不是脚本开的"));
		return;
	}
	// pie=none（只测编辑器）的 run 不要游戏世界，PIE 停了和它无关
	const TSharedPtr<FJsonObject>& Pie = Runner->GetReport().Pie;
	FString Mode;
	if (Pie.IsValid() && Pie->TryGetStringField(TEXT("mode"), Mode) && Mode == TEXT("none"))
	{
		Runner->AddEnvironmentEvent(Kind, TEXT("脚本不要游戏世界，照常跑"));
		return;
	}
	PendingAbortReason = FString::Printf(TEXT("游戏在 %s 停了，不是脚本停的（用户或别的工具停了 PIE）：重跑就好，不用改脚本"),
		*FDateTime::Now().ToString(TEXT("%H:%M:%S")));
}

void UGameTestSubsystem::OnActivationChanged(bool bInActive)
{
	if (!Runner.IsValid() || !Runner->IsBusy())
	{
		FocusLostAt = 0.0;
		return;
	}
	if (bInActive)
	{
		FocusLostAt = 0.0;
		Runner->AddEnvironmentEvent(TEXT("focusBack"), FString());
		return;
	}
	FocusLostAt = GameTestClock::Now();
	// 有的项目在应用失活时自己退出玩法（碰杯测试的 Interrupted 就是这样）：记下来，后面的失败一看就知道是环境问题
	Runner->AddEnvironmentEvent(TEXT("focusLost"), bHoldFocus
		? TEXT("编辑器被切到后台，1 秒后拉回前台（运行配置 focus=hold）")
		: TEXT("编辑器被切到后台；游戏若在失活时自己退出玩法，之后的失败是环境问题，重跑时别切走（或运行配置写 focus=hold）"));
}

void UGameTestSubsystem::HoldFocus(double InNowSeconds)
{
	if (!bHoldFocus || FocusLostAt <= 0.0 || InNowSeconds - FocusLostAt < 1.0 || !Runner->IsBusy())
	{
		return;
	}
	FocusLostAt = 0.0;
	UGameViewportClient* ViewportClient = GEngine != nullptr ? GEngine->GameViewport : nullptr;
	const TSharedPtr<SWindow> Window = ViewportClient != nullptr ? ViewportClient->GetWindow() : nullptr;
	if (!Window.IsValid())
	{
		return;
	}
	// 系统可能不让后台进程抢前台（Windows 的前台锁）：拉不回来就只是记了一笔，不影响 run
	Window->BringToFront(/*bForce=*/true);
	Runner->AddEnvironmentEvent(TEXT("focusPulled"), TEXT("已尝试把游戏窗口拉回前台"));
}

void UGameTestSubsystem::WriteReportFile(const FGameTestReport& InReport, const FString& InOutputDir)
{
	FString Error;
	if (InOutputDir.IsEmpty() || GameTestRunFiles::WriteReport(InReport, InOutputDir, Error))
	{
		return;
	}
	// 存不下证物不该改判被测结论，但必须让人知道：日志留一行，返回和报告里也带上原因
	UE_LOG(LogGameTest, Warning, TEXT("%s（本次 run 的结论不受影响）"), *Error);
	if (Runner.IsValid())
	{
		Runner->NoteReportError(Error);
	}
}

void UGameTestSubsystem::PruneOldRuns() const
{
	const UGameTestSettings* Settings = GetDefault<UGameTestSettings>();
	if (Settings == nullptr || Settings->MaxRunDirs <= 0)
	{
		return;
	}
	// 内存里还能回看的那几次（gt.runs）总要留着：它们的截图、证据在磁盘上
	GameTestRunCleanup::PruneRunsInBackground(GameTestShot::GetOutputRootDir(), GameTestHistory::FilePath(), FMath::Max(Settings->MaxRunDirs, Settings->MaxRunHistory));
}
