// Copyright Epic Games, Inc. All Rights Reserved.

// explore 动作的执行：跨帧状态机。每帧先让监视器看一眼，再按阶段挑控件点、等、按返回键、等界面变。
// 动作说明见 GameTestExplore.h 和 docs/game-test.md 的 explore 一节。

#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestRunner.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Core/Script/GameTestValue.h"
#include "GameTest.h"
#include "Input/GameTestInput.h"
#include "Observe/GameTestWidgetNode.h"
#include "Observe/Ref/GameTestRefFor.h"
#include "Operate/Explore/GameTestExploreState.h"
#include "Operate/GameTestCodeClick.h"

#include "Components/Widget.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "InputCoreTypes.h"
#include "Widgets/SWidget.h"

namespace
{
	/** 谓词每帧要用的、不属于状态本身的东西（显式传，不靠大闭包）。 */
	struct FGameTestExploreEnv
	{
		TWeakObjectPtr<UWorld> World;
		FGameTestFlowContext* Flow = nullptr;
		TMap<FString, TWeakObjectPtr<UWidget>>* Handles = nullptr;
		TSharedPtr<FJsonObject> Payload;
		TSharedPtr<FString> Progress;
		TSharedPtr<FString> Failure;
		FString OutputDir;
		FString StepKey;
	};

	void AddExploreProblem(FGameTestExploreState& InState, FGameTestExploreProblem&& InProblem)
	{
		InProblem.AtClick = InState.Clicks;
		UE_LOG(LogGameTest, Warning, TEXT("乱点发现问题（%s）：%s"), *InProblem.Kind, *InProblem.Message);
		if (InState.Problems.Num() == 0)
		{
			// 复现序列定格在第一个问题出现的这一刻：从上次回到起始界面算起的那几下
			for (int32 Index = InState.ReproStart; Index < InState.Moves.Num(); ++Index)
			{
				InState.Repro.Add(InState.Moves[Index]);
			}
		}
		InState.Problems.Add(MoveTemp(InProblem));
		if (InState.Options.bStopOnProblem)
		{
			InState.EndedBy = TEXT("problem");
			InState.bFinished = true;
		}
	}

	/** 解析 in；没写 in 时 OutScope 为空、返回 true。界面不在了返回 false。 */
	bool ResolveExploreScope(const FGameTestExploreState& InState, const FGameTestExploreEnv& InEnv, UWidget*& OutScope)
	{
		OutScope = nullptr;
		if (InState.Options.Scope.IsEmpty())
		{
			return true;
		}
		TSharedPtr<FGameTestWidgetNode> Node;
		FString Message;
		if (!GameTestHandlers::TryResolveTarget(InState.Options.Scope, InEnv.Handles, Node, Message) || !Node.IsValid())
		{
			return false;
		}
		OutScope = Node->Widget.Get();
		return OutScope != nullptr;
	}

	/** 按下返回键（下一帧松开）。返回键没配、已经不管用时返回 false。 */
	bool PressExploreBack(FGameTestExploreState& InState, const FString& InSignature)
	{
		if (InState.Options.BackKey.IsEmpty() || InState.bBackBroken)
		{
			return false;
		}
		const FKey Key = FKey(FName(*InState.Options.BackKey));
		FString Message;
		if (!GameTestInput::SendKey(Key, /*bInDown=*/true, Message))
		{
			UE_LOG(LogGameTest, Warning, TEXT("乱点按返回键 %s 没发出去：%s"), *InState.Options.BackKey, *Message);
			InState.bBackBroken = true;
			return false;
		}
		FGameTestExploreMove Move;
		Move.Click = InState.Clicks;
		Move.bBack = true;
		Move.Label = FString::Printf(TEXT("按 %s"), *InState.Options.BackKey);
		InState.Moves.Add(MoveTemp(Move));
		++InState.Backs;
		InState.BackFrom = InSignature;
		InState.Phase = EGameTestExplorePhase::BackDown;
		return true;
	}

	/** 挑一个：没点过的优先（点得少的里面随机挑），覆盖面才大。 */
	int32 PickExploreCandidate(FGameTestExploreState& InState, const TArray<FGameTestExploreCandidate>& InCandidates)
	{
		int32 Least = MAX_int32;
		TArray<int32> Pool;
		for (int32 Index = 0; Index < InCandidates.Num(); ++Index)
		{
			const UWidget* Widget = InCandidates[Index].Widget.Get();
			const int32* Count = Widget != nullptr ? InState.ClickCounts.Find(Widget->GetPathName()) : nullptr;
			const int32 Times = Count != nullptr ? *Count : 0;
			if (Times < Least)
			{
				Least = Times;
				Pool.Reset();
			}
			if (Times == Least)
			{
				Pool.Add(Index);
			}
		}
		return Pool.Num() > 0 ? Pool[InState.Random.RandRange(0, Pool.Num() - 1)] : INDEX_NONE;
	}

	void ClickExploreCandidate(FGameTestExploreState& InState, const FGameTestExploreEnv& InEnv, const FGameTestExploreCandidate& InCandidate)
	{
		UWidget* Widget = InCandidate.Widget.Get();
		if (Widget == nullptr)
		{
			return;
		}
		FGameTestExploreMove Move;
		Move.Click = InState.Clicks + 1;
		Move.Label = InCandidate.Label;
		// 引用要在点之前写：点完界面可能就关了，控件跟着没了
		if (InEnv.Flow != nullptr)
		{
			FGameTestRefForResult Ref;
			if (GameTestRefFor::ForWidget(Widget, *InEnv.Flow, Ref))
			{
				if (Ref.Target.IsValid())
				{
					Move.Target = Ref.Target;
				}
				else if (Ref.Ref.IsValid())
				{
					Move.Target = MakeShared<FJsonObject>();
					Move.Target->SetObjectField(TEXT("obj"), Ref.Ref);
				}
			}
		}

		FJsonObject ClickPayload;
		FString Message;
		const bool bClicked = GameTestCodeClick::Click(Widget->GetCachedWidget(), InCandidate.Screen, ClickPayload, Message);
		if (!bClicked)
		{
			// 点不动不算游戏的问题（控件这一刻没有点击入口），记一笔接着点别的
			UE_LOG(LogGameTest, Display, TEXT("乱点 %s 没点动：%s"), *InCandidate.Label, *Message);
		}
		++InState.Clicks;
		++InState.DepthSinceBase;
		InState.ClickCounts.FindOrAdd(Widget->GetPathName())++;
		InState.LastClick = InCandidate.Label;
		InState.Moves.Add(MoveTemp(Move));
		InState.NextAt = InState.ActiveSeconds + InState.Options.IntervalMs / 1000.0;
		InState.Phase = EGameTestExplorePhase::Wait;
	}

	/** 挑控件这一阶段：回到起始界面就重新数复现序列；钻太深或没地方点时按返回键。 */
	void TickExplorePick(FGameTestExploreState& InState, const FGameTestExploreEnv& InEnv, UWorld& InWorld)
	{
		UWidget* Scope = nullptr;
		if (!ResolveExploreScope(InState, InEnv, Scope))
		{
			InState.EndedBy = TEXT("scopeClosed");
			InState.bFinished = true;
			return;
		}

		TArray<FGameTestExploreCandidate> Candidates;
		int32 Denied = 0;
		GameTestExploreCandidates::Collect(InWorld, Scope, InState.Options, Candidates, Denied);
		InState.Denied = FMath::Max(InState.Denied, Denied);
		const FString Signature = GameTestExploreCandidates::Signature(Candidates);
		if (!InState.bStarted)
		{
			InState.bStarted = true;
			InState.BaseSignature = Signature;
			InState.BaseCandidates = Candidates.Num();
		}
		if (Signature == InState.BaseSignature)
		{
			InState.ReproStart = InState.Moves.Num();
			InState.DepthSinceBase = 0;
		}

		const bool bAway = Signature != InState.BaseSignature;
		if (Candidates.Num() == 0 || (bAway && InState.DepthSinceBase >= InState.Options.Depth))
		{
			if (PressExploreBack(InState, Signature))
			{
				return;
			}
			if (Candidates.Num() == 0)
			{
				InState.EndedBy = TEXT("noCandidates");
				InState.bFinished = true;
				return;
			}
		}

		const int32 Picked = PickExploreCandidate(InState, Candidates);
		if (Picked != INDEX_NONE)
		{
			ClickExploreCandidate(InState, InEnv, Candidates[Picked]);
		}
	}

	/** 返回键松开以后：界面变了就接着点，等到 backWaitMs 还没变记「退不出」。 */
	void TickExploreBackWait(FGameTestExploreState& InState, const FGameTestExploreEnv& InEnv, UWorld& InWorld)
	{
		UWidget* Scope = nullptr;
		if (!ResolveExploreScope(InState, InEnv, Scope))
		{
			InState.EndedBy = TEXT("scopeClosed");
			InState.bFinished = true;
			return;
		}
		TArray<FGameTestExploreCandidate> Candidates;
		int32 Denied = 0;
		GameTestExploreCandidates::Collect(InWorld, Scope, InState.Options, Candidates, Denied);
		const FString Signature = GameTestExploreCandidates::Signature(Candidates);
		if (Signature != InState.BackFrom)
		{
			InState.Phase = EGameTestExplorePhase::Pick;
			return;
		}
		if (InState.ActiveSeconds < InState.BackDeadline)
		{
			return;
		}
		InState.bBackBroken = true;
		InState.Phase = EGameTestExplorePhase::Pick;
		FGameTestExploreProblem Problem;
		Problem.Kind = TEXT("stuck");
		Problem.Message = FString::Printf(TEXT("按 %s 等了 %d 毫秒界面没变（%s），返回键退不出"),
			*InState.Options.BackKey, InState.Options.BackWaitMs,
			InState.LastClick.IsEmpty() ? TEXT("还没点过") : *FString::Printf(TEXT("最后点的是 %s"), *InState.LastClick));
		AddExploreProblem(InState, MoveTemp(Problem));
	}

	/** 每帧一次：帧间隔、监视器、上限、按阶段推进。返回 true 表示结束。 */
	bool TickExplore(FGameTestExploreState& InState, const FGameTestExploreEnv& InEnv)
	{
		const double Now = FPlatformTime::Seconds();
		// 上一帧没跑到这里（断点暂停、执行器等别的）时不算间隔：不然暂停一下就被当成卡死
		const bool bConsecutive = InState.LastFrame != 0 && GFrameCounter == InState.LastFrame + 1;
		const double Gap = bConsecutive ? Now - InState.LastTime : 0.0;
		InState.LastTime = Now;
		InState.LastFrame = GFrameCounter;
		InState.ActiveSeconds += FMath::Min(Gap, 1.0);

		UWorld* World = InEnv.World.Get();
		FGameTestExploreTick Tick;
		Tick.FrameGap = Gap;
		Tick.World = World;
		Tick.LogTap = InEnv.Flow != nullptr ? InEnv.Flow->LogTap : nullptr;
		Tick.Clicks = InState.Clicks;
		Tick.LastClick = InState.LastClick;
		if (InState.Watches.Num() == 0)
		{
			InState.Watches = GameTestExploreWatches::CreateAll();
			for (const TSharedRef<IGameTestExploreWatch>& Watch : InState.Watches)
			{
				Watch->Begin(InState.Options, Tick);
			}
		}
		for (const TSharedRef<IGameTestExploreWatch>& Watch : InState.Watches)
		{
			FGameTestExploreProblem Problem;
			if (Watch->Check(Tick, Problem))
			{
				AddExploreProblem(InState, MoveTemp(Problem));
				if (InState.bFinished)
				{
					return true;
				}
			}
		}
		if (World == nullptr)
		{
			InState.EndedBy = TEXT("problem");
			return true;
		}

		const bool bClicksDone = InState.Options.Clicks > 0 && InState.Clicks >= InState.Options.Clicks;
		const bool bTimeDone = InState.Options.Seconds > 0.0 && InState.ActiveSeconds >= InState.Options.Seconds;
		if ((bClicksDone || bTimeDone) && InState.Phase != EGameTestExplorePhase::BackDown)
		{
			InState.EndedBy = bClicksDone ? TEXT("clicks") : TEXT("seconds");
			return true;
		}

		switch (InState.Phase)
		{
		case EGameTestExplorePhase::Wait:
			if (InState.ActiveSeconds >= InState.NextAt)
			{
				InState.Phase = EGameTestExplorePhase::Pick;
			}
			break;
		case EGameTestExplorePhase::BackDown:
		{
			FString Message;
			GameTestInput::SendKey(FKey(FName(*InState.Options.BackKey)), /*bInDown=*/false, Message);
			InState.BackDeadline = InState.ActiveSeconds + InState.Options.BackWaitMs / 1000.0;
			InState.Phase = EGameTestExplorePhase::BackWait;
			break;
		}
		case EGameTestExplorePhase::BackWait:
			TickExploreBackWait(InState, InEnv, *World);
			break;
		case EGameTestExplorePhase::Pick:
		default:
			TickExplorePick(InState, InEnv, *World);
			break;
		}
		*InEnv.Progress = FString::Printf(TEXT("点了 %d 下，问题 %d 个"), InState.Clicks, InState.Problems.Num());
		return InState.bFinished;
	}

	/** 结束：写文件、结果进 payload、saveAs、有问题时按 failOnProblem 判失败。 */
	void FinishExplore(FGameTestExploreState& InState, const FGameTestExploreEnv& InEnv)
	{
		if (InState.Phase == EGameTestExplorePhase::BackDown)
		{
			FString Message;
			GameTestInput::SendKey(FKey(FName(*InState.Options.BackKey)), /*bInDown=*/false, Message);
		}
		const FString File = GameTestExploreResult::WriteFull(InState, InEnv.OutputDir, InEnv.StepKey);
		const TSharedRef<FJsonObject> Result = GameTestExploreResult::Build(InState, File);
		InEnv.Payload->SetObjectField(TEXT("explore"), Result);
		const FString Summary = GameTestExploreResult::Summary(InState);
		InEnv.Payload->SetStringField(TEXT("summary"), Summary);
		if (!InState.Options.SaveAs.IsEmpty() && InEnv.Flow != nullptr)
		{
			InEnv.Flow->SetVar(InState.Options.SaveAs, FGameTestValue::FromJson(MakeShared<FJsonValueObject>(Result)));
		}
		if (InState.Problems.Num() > 0 && InState.Options.bFailOnProblem)
		{
			*InEnv.Failure = Summary;
		}
		UE_LOG(LogGameTest, Display, TEXT("%s"), *Summary);
	}
}

namespace GameTestHandlers
{
	EGameTestStepStatus HandleExplore(FGameTestStepContext& InContext)
	{
		const TSharedRef<FGameTestExploreState> State = MakeShared<FGameTestExploreState>();
		if (!FGameTestExploreOptions::Parse(*InContext.Step->Params, State->Options, InContext.Message))
		{
			return StepFailed;
		}
		if (InContext.World == nullptr)
		{
			InContext.Message = TEXT("explore 要在游戏里点：先开 PIE（预备段写 pie.start）");
			return StepFailed;
		}
		if (!State->Options.bSeedGiven)
		{
			State->Options.Seed = static_cast<int32>(FPlatformTime::Cycles() & 0x7fffffff);
		}
		State->Random.Initialize(State->Options.Seed);

		const TSharedRef<FGameTestExploreEnv> Env = MakeShared<FGameTestExploreEnv>();
		Env->World = InContext.World;
		Env->Flow = InContext.Flow;
		Env->Handles = InContext.Handles;
		Env->Payload = InContext.Payload;
		Env->OutputDir = InContext.OutputDir;
		Env->StepKey = InContext.Step->Id.IsEmpty() ? FString::Printf(TEXT("%02d"), InContext.Step->Index) : InContext.Step->Id;
		InContext.PendingProgress = MakeShared<FString>();
		InContext.PendingFailure = MakeShared<FString>();
		Env->Progress = InContext.PendingProgress;
		Env->Failure = InContext.PendingFailure;

		// 自己按 clicks / seconds 停，不靠单步超时；步骤写了 timeoutMs 时执行器照样按它截断
		InContext.DefaultTimeoutMs = -1;
		InContext.Message = FString::Printf(TEXT("乱点（种子 %d）"), State->Options.Seed);
		InContext.PendingPredicate = [State, Env](double)
		{
			if (State->bFinished || TickExplore(*State, *Env))
			{
				State->bFinished = true;
				FinishExplore(*State, *Env);
				return true;
			}
			return false;
		};
		InContext.PendingCleanup = [State]()
		{
			// 超时或被停时返回键可能还按着
			if (State->Phase == EGameTestExplorePhase::BackDown)
			{
				FString Message;
				GameTestInput::SendKey(FKey(FName(*State->Options.BackKey)), /*bInDown=*/false, Message);
			}
		};
		return StepPending;
	}
}
