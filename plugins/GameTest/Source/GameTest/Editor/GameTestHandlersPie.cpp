// Copyright Epic Games, Inc. All Rights Reserved.

// pie.ensure（2.10.0）：预备段最前面自动插的「确保游戏在跑」。
// 脚本不用再手写 pie.start：没跑就开，跑着就沿用，地图不对或代码比 PIE 新（fresh）就重开。

#include "Core/GameTestHandlerShared.h"

#include "Core/GameTestClock.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunConfig.h"
#include "Core/GameTestWorld.h"
#include "Core/Pie/GameTestCodeFreshness.h"
#include "Core/Pie/GameTestPie.h"
#include "Editor/GameTestEditorApi.h"

#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"

namespace GameTestPieEnsureDetail
{
	/** 地图写法对得上：`/Game/Map/A`、`/Game/Map/A.A`、只写短名 `A` 都算同一张。 */
	bool SameMap(const FString& InWanted, const FString& InRunning)
	{
		if (InWanted.IsEmpty())
		{
			return true;
		}
		FString Wanted = InWanted;
		int32 Dot = INDEX_NONE;
		if (Wanted.FindChar(TEXT('.'), Dot))
		{
			Wanted.LeftInline(Dot);
		}
		if (!Wanted.Contains(TEXT("/")))
		{
			return FPackageName::GetShortName(InRunning).Equals(Wanted, ESearchCase::IgnoreCase);
		}
		return Wanted.Equals(InRunning, ESearchCase::IgnoreCase);
	}

	/** 跨帧的进度：先停（重开时）再开，再等全部世界可玩。 */
	enum class EPhase : uint8
	{
		Stopping,
		WaitPlayable,
	};

	struct FState
	{
		EPhase Phase = EPhase::WaitPlayable;
		FGameTestPieRequest Request;
		double StartedAt = 0.0;
		TArray<TStrongObjectPtr<UObject>>* RootedObjects = nullptr;
	};

	/** 发启动请求；临时 play settings 要活到会话起来（同 pie.start）。 */
	bool RequestStart(FState& InOutState, FString& OutMessage)
	{
		UObject* KeepAlive = nullptr;
		if (!GameTestEditor::StartPIE(InOutState.Request, KeepAlive, OutMessage))
		{
			return false;
		}
		if (KeepAlive != nullptr && InOutState.RootedObjects != nullptr)
		{
			InOutState.RootedObjects->Empty();
			InOutState.RootedObjects->Emplace(KeepAlive);
		}
		InOutState.Phase = EPhase::WaitPlayable;
		return true;
	}
}

namespace GameTestHandlers
{
	EGameTestStepStatus HandlePieEnsure(FGameTestStepContext& InContext)
	{
		namespace Detail = GameTestPieEnsureDetail;
		const FJsonObject& Params = *InContext.Step->Params;

		FString FreshText = TEXT("code");
		GameTestJson::TryGetString(Params, TEXT("fresh"), FreshText);
		EGameTestPieFresh Fresh = EGameTestPieFresh::Code;
		if (!GameTestPiePlan::ParseFresh(FreshText, Fresh))
		{
			InContext.Message = TEXT("pie.ensure 的 fresh 只能是 code / always / never");
			return StepFailed;
		}

		// 独立游戏进程：开不了 PIE，只看有没有能玩的世界
		if (!GameTestEditor::IsAvailable() || !GIsEditor)
		{
			InContext.Payload->SetStringField(TEXT("pie"), TEXT("game"));
			if (GameTestWorld::IsPlayable(GameTestWorld::FindGameWorld()))
			{
				InContext.Message = TEXT("游戏进程里已经有能玩的世界");
				return StepSucceeded;
			}
			InContext.DefaultTimeoutMs = 60000;
			InContext.PendingPredicate = [](double)
			{
				return GameTestWorld::IsPlayable(GameTestWorld::FindGameWorld());
			};
			InContext.Message = TEXT("游戏进程里还没有能玩的世界，等它起来");
			return StepPending;
		}

		// 编辑器开着模态框时开不了 PIE：直接说清楚，在预备段失败 = 前置不满足（blocked），不算测试失败
		FString ReadyMessage;
		if (!GameTestEditor::CheckReady(/*bInRequireAssetsLoaded=*/false, /*bInRequireNoModal=*/true, ReadyMessage))
		{
			InContext.Message = FString::Printf(TEXT("开不了游戏：%s（先关掉对话框再跑）"), *ReadyMessage);
			return StepFailed;
		}

		const TSharedRef<Detail::FState> State = MakeShared<Detail::FState>();
		State->RootedObjects = InContext.RootedObjects;
		State->StartedAt = GameTestClock::Now();
		GameTestJson::TryGetString(Params, TEXT("map"), State->Request.Map);
		if (!GameTestJson::TryGetString(Params, TEXT("window"), State->Request.Window) || State->Request.Window.IsEmpty())
		{
			FGameTestRunConfig RunConfig;
			FString ConfigError;
			if (GameTestRunConfig::Load(RunConfig, ConfigError))
			{
				State->Request.Window = RunConfig.PieWindow;
			}
		}
		const FString Map = State->Request.Map;
		if (!Map.IsEmpty())
		{
			InContext.Payload->SetStringField(TEXT("map"), Map);
		}

		const bool bRunning = GameTestEditor::IsPieRunning() || GameTestEditor::IsPieQueued();
		FString Restart;
		if (bRunning)
		{
			const FString RunningMap = GameTestEditor::GetPieMapPath();
			FString Stale;
			if (!RunningMap.IsEmpty() && !Detail::SameMap(Map, RunningMap))
			{
				Restart = FString::Printf(TEXT("在跑的是 %s，脚本要 %s"), *RunningMap, *Map);
			}
			else if (Fresh == EGameTestPieFresh::Always)
			{
				Restart = TEXT("脚本要求每次重开（fresh=always）");
			}
			else if (Fresh == EGameTestPieFresh::Code && GameTestPieState::IsStale(Stale))
			{
				Restart = FString::Printf(TEXT("代码有更新：%s"), *Stale);
			}
			else if (Fresh == EGameTestPieFresh::Code && GameTestCodeFreshness::AreCodeDirsNewerThanPie(Stale))
			{
				// 2.15.0：项目自己的编译工具没调 gt.artifacts 时，看运行配置 codeDirs 里产物的修改时间兜底
				Restart = FString::Printf(TEXT("代码产物有更新：%s"), *Stale);
			}
		}

		const auto FinishPredicate = [State, Payload = InContext.Payload](double) -> bool
		{
			if (State->Phase == Detail::EPhase::Stopping)
			{
				if (GameTestEditor::IsPieRunning() || GameTestEditor::IsPieQueued())
				{
					return false;
				}
				FString Message;
				if (!Detail::RequestStart(*State, Message))
				{
					Payload->SetStringField(TEXT("startError"), Message);
				}
				return false;
			}
			if (!GameTestWorld::AreAllGameWorldsPlayable())
			{
				return false;
			}
			Payload->SetNumberField(TEXT("ms"), FMath::RoundToDouble((GameTestClock::Now() - State->StartedAt) * 1000.0));
			const FString Running = GameTestEditor::GetPieMapPath();
			if (!Running.IsEmpty())
			{
				Payload->SetStringField(TEXT("map"), Running);
			}
			return true;
		};

		// 起不来（启动请求被拒）要马上失败，不等到超时
		InContext.PendingFailure = MakeShared<FString>();
		const TSharedPtr<FString> Failure = InContext.PendingFailure;
		InContext.PendingPredicate = [FinishPredicate, Failure, Payload = InContext.Payload](double InNow) -> bool
		{
			FString StartError;
			if (Payload->TryGetStringField(TEXT("startError"), StartError) && !StartError.IsEmpty())
			{
				*Failure = FString::Printf(TEXT("开不了游戏：%s"), *StartError);
				return true;
			}
			return FinishPredicate(InNow);
		};
		// 开 PIE 要加载地图、编译着色器，比一般步骤慢得多
		InContext.DefaultTimeoutMs = 180000;

		if (bRunning && Restart.IsEmpty())
		{
			InContext.Payload->SetStringField(TEXT("pie"), TEXT("reused"));
			InContext.Message = TEXT("游戏已在跑，沿用");
			return StepPending;
		}

		if (!Restart.IsEmpty())
		{
			FString StopMessage;
			if (!GameTestEditor::StopPIE(StopMessage))
			{
				InContext.Message = FString::Printf(TEXT("要重开游戏（%s），但停不下来：%s"), *Restart, *StopMessage);
				return StepFailed;
			}
			State->Phase = Detail::EPhase::Stopping;
			InContext.Payload->SetStringField(TEXT("pie"), TEXT("restarted"));
			InContext.Payload->SetStringField(TEXT("why"), Restart);
			InContext.Message = FString::Printf(TEXT("重开游戏（%s）"), *Restart);
			return StepPending;
		}

		FString StartMessage;
		if (!Detail::RequestStart(*State, StartMessage))
		{
			InContext.Message = FString::Printf(TEXT("开不了游戏：%s"), *StartMessage);
			return StepFailed;
		}
		InContext.Payload->SetStringField(TEXT("pie"), TEXT("started"));
		InContext.Message = FString::Printf(TEXT("游戏没在跑，%s"), *StartMessage);
		return StepPending;
	}
}
