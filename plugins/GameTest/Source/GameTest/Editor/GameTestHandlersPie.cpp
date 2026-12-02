// Copyright Epic Games, Inc. All Rights Reserved.

// pie.ensure（2.10.0）：预备段最前面自动插的「确保游戏在跑」。
// 脚本不用再手写 pie.start：没跑就开，跑着就沿用，地图不对或代码比 PIE 新（fresh）就重开。
// 2.18.0：脚本关联了测试地图（pie.map）时，开之前先看编辑器开的是不是这张图，不是就在编辑器里打开它再开 PIE
// （用户 2026-12-02：以前只把地图塞给 PIE，编辑器还停在别的图上，人看着像没切；地图名写错时一直等到超时）。

#include "Core/GameTestHandlerShared.h"

#include "Core/GameTestClock.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunConfig.h"
#include "Core/GameTestWorld.h"
#include "Core/Pie/GameTestCodeFreshness.h"
#include "Core/Pie/GameTestPie.h"
#include "Editor/GameTestEditorApi.h"
#include "Editor/GameTestEditorMap.h"
#include "Input/GameTestInput.h"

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

	/** 跨帧的进度：先停（重开时），再在编辑器里打开测试地图（不是这张图时），再开，再等全部世界可玩。 */
	enum class EPhase : uint8
	{
		Stopping,
		OpeningMap,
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

	/**
	 * PIE 没在跑时：测试地图不是编辑器当前开的这张，先在编辑器里打开它（下一帧加载，Phase 换成 OpeningMap，开 PIE 留给等待谓词）；
	 * 已经是这张、没关联地图、或打不开（当前关卡有没保存的改动、旧 UELink）时直接开 PIE。
	 * 打不开时不丢用户的改动：PIE 照样用测试地图起（GlobalMapOverride），编辑器里留着原来的关卡，原因写进 payload.mapNote。
	 */
	bool OpenMapOrStart(FState& InOutState, FJsonObject& InOutPayload, FString& OutMessage)
	{
		const FString& Package = InOutState.Request.Map;
		const FString EditorMap = GameTestEditor::GetEditorLevelPath();
		if (!Package.IsEmpty() && !EditorMap.Equals(Package, ESearchCase::IgnoreCase))
		{
			InOutPayload.SetStringField(TEXT("editorMap"), EditorMap);
			FString OpenError;
			TSharedPtr<FJsonObject> Out;
			if (!GameTestEditorMap::CanOpen())
			{
				OpenError = TEXT("UELink 版本太旧（2.22.0 以前没有 editor.map），编辑器里没换图");
			}
			else if (GameTestEditorMap::BeginOpen(Package, /*bInDiscard=*/false, Out, OpenError))
			{
				bool bAlready = false;
				if (!(Out.IsValid() && Out->TryGetBoolField(TEXT("already"), bAlready) && bAlready))
				{
					InOutPayload.SetStringField(TEXT("mapOpen"), TEXT("opened"));
					InOutState.Phase = EPhase::OpeningMap;
					OutMessage = FString::Printf(TEXT("编辑器开的是 %s，先打开测试地图 %s"), EditorMap.IsEmpty() ? TEXT("（没有地图）") : *EditorMap, *Package);
					return true;
				}
			}
			if (!OpenError.IsEmpty())
			{
				InOutPayload.SetStringField(TEXT("mapOpen"), TEXT("override"));
				InOutPayload.SetStringField(TEXT("mapNote"), OpenError);
			}
		}
		return RequestStart(InOutState, OutMessage);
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
		FString WantedMap;
		GameTestJson::TryGetString(Params, TEXT("map"), WantedMap);
		WantedMap.TrimStartAndEndInline();
		if (!WantedMap.IsEmpty())
		{
			// 先认出是哪张图：地图名写错、重名时马上失败（在预备段 = 前置不满足），不开一个起不来的 PIE 等到超时
			FString ResolveError;
			if (!GameTestEditorMap::Resolve(WantedMap, State->Request.Map, ResolveError))
			{
				InContext.Message = FString::Printf(TEXT("测试地图 %s 用不了：%s"), *WantedMap, *ResolveError);
				return StepFailed;
			}
			InContext.Payload->SetStringField(TEXT("mapSource"), TEXT("script"));
		}
		else
		{
			// 没关联测试地图：用编辑器当前开的这张，报告里写明，人和 Agent 一眼看出地图不对的原因
			InContext.Payload->SetStringField(TEXT("mapSource"), TEXT("editor"));
		}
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
		InContext.Payload->SetStringField(TEXT("map"), Map.IsEmpty() ? GameTestEditor::GetEditorLevelPath() : Map);
		const FString NoMapNote = Map.IsEmpty()
			? FString::Printf(TEXT("（脚本没关联测试地图，用编辑器当前的 %s）"), *GameTestEditor::GetEditorLevelPath())
			: FString();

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
				if (!Detail::OpenMapOrStart(*State, *Payload, Message))
				{
					Payload->SetStringField(TEXT("startError"), Message);
				}
				return false;
			}
			if (State->Phase == Detail::EPhase::OpeningMap)
			{
				double LoadMs = 0.0;
				FString OpenError;
				const EGameTestMapOpen Opened = GameTestEditorMap::Poll(LoadMs, OpenError);
				if (Opened == EGameTestMapOpen::Loading)
				{
					return false;
				}
				if (LoadMs > 0.0)
				{
					Payload->SetNumberField(TEXT("loadMs"), LoadMs);
				}
				if (Opened == EGameTestMapOpen::Failed)
				{
					// 编辑器里没打开：PIE 照样用测试地图起，原因留在报告里
					Payload->SetStringField(TEXT("mapOpen"), TEXT("override"));
					Payload->SetStringField(TEXT("mapNote"), OpenError);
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
			// 2.18.0：游戏起来后像人点一下画面那样激活它（窗口到前台、视口拿焦点），后面的按键才有反应
			FString FocusNote;
			GameTestInput::ActivateGame(/*bInForce=*/true, FocusNote);
			if (!FocusNote.IsEmpty())
			{
				Payload->SetStringField(TEXT("focus"), FocusNote);
			}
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
			InContext.Message = FString::Printf(TEXT("游戏已在跑，沿用%s"), *NoMapNote);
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
		if (!Detail::OpenMapOrStart(*State, *InContext.Payload, StartMessage))
		{
			InContext.Message = FString::Printf(TEXT("开不了游戏：%s"), *StartMessage);
			return StepFailed;
		}
		InContext.Payload->SetStringField(TEXT("pie"), TEXT("started"));
		InContext.Message = FString::Printf(TEXT("游戏没在跑，%s%s"), *StartMessage, *NoMapNote);
		return StepPending;
	}
}
