// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Determinism/GameTestDeterminism.h"

#include "Core/Run/GameTestRunObserver.h"
#include "Core/GameTestTypes.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/PlatformTime.h"
#include "Kismet/GameplayStatics.h"

namespace
{
	float GDeterminismTimeScale = 1.0f;
	int32 GDeterminismSeed = 0;
	/** 设过缩放的世界和它原来的值：run 收尾按它还原；世界没了就跳过。 */
	TArray<TPair<TWeakObjectPtr<UWorld>, float>> GDeterminismOriginals;
}

void GameTestDeterminism::ApplySeed(const TOptional<int32>& InRunSeed, const TOptional<int32>& InConfigSeed, FGameTestRunRequest& InOutRequest)
{
	const TOptional<int32> Fixed = InRunSeed.IsSet() ? InRunSeed : InConfigSeed;
	if (Fixed.IsSet())
	{
		// 固定引擎的全局随机（蓝图 Random 节点、FMath::Rand / FRand）：抽卡、掉落走它的场景每次一样。
		// 游戏自己的 FRandomStream、Lua 的 math.random 管不到，用前置步骤里的 GM 或 Random.Seed 接口固定。
		FMath::RandInit(Fixed.GetValue());
		FMath::SRandInit(Fixed.GetValue());
		InOutRequest.RandomSeed = Fixed.GetValue();
		InOutRequest.bSeedFixed = true;
	}
	else
	{
		// 没固定也记一个：脚本里的 random() 从它出发，失败后用它重跑就能复现脚本自己的随机
		InOutRequest.RandomSeed = static_cast<int32>(FPlatformTime::Cycles() & 0x7fffffff);
		InOutRequest.bSeedFixed = false;
	}
	GDeterminismSeed = InOutRequest.RandomSeed.GetValue();
}

float GameTestDeterminism::GetTimeScale()
{
	return GDeterminismTimeScale;
}

int32 GameTestDeterminism::GetSeed()
{
	return GDeterminismSeed;
}

namespace GameTestDeterminismImpl
{
	/** 还原设过缩放的世界（世界没了就跳过）。 */
	void RestoreTimeScale()
	{
		for (const TPair<TWeakObjectPtr<UWorld>, float>& Pair : GDeterminismOriginals)
		{
			UWorld* World = Pair.Key.Get();
			if (World != nullptr && !World->bIsTearingDown)
			{
				UGameplayStatics::SetGlobalTimeDilation(World, Pair.Value);
			}
		}
		GDeterminismOriginals.Reset();
		GDeterminismTimeScale = 1.0f;
	}

	/** 新出现的游戏世界设一次缩放，记下原值。 */
	void ApplyTimeScaleToNewWorlds()
	{
		if (GEngine == nullptr || FMath::IsNearlyEqual(GDeterminismTimeScale, 1.0f))
		{
			return;
		}
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (World == nullptr || World->bIsTearingDown || (Context.WorldType != EWorldType::PIE && Context.WorldType != EWorldType::Game))
			{
				continue;
			}
			const bool bSeen = GDeterminismOriginals.ContainsByPredicate([World](const TPair<TWeakObjectPtr<UWorld>, float>& InPair) { return InPair.Key.Get() == World; });
			AWorldSettings* Settings = bSeen ? nullptr : World->GetWorldSettings();
			if (Settings == nullptr)
			{
				continue;
			}
			GDeterminismOriginals.Emplace(World, Settings->TimeDilation);
			UGameplayStatics::SetGlobalTimeDilation(World, GDeterminismTimeScale);
		}
	}

	/** 换了缩放（块上的 timeScale）：所有游戏世界马上设成新值，没记过原值的先记下，收尾照常还原。 */
	void ApplyTimeScaleToAllWorlds()
	{
		if (GEngine == nullptr)
		{
			return;
		}
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (World == nullptr || World->bIsTearingDown || (Context.WorldType != EWorldType::PIE && Context.WorldType != EWorldType::Game))
			{
				continue;
			}
			AWorldSettings* Settings = World->GetWorldSettings();
			if (Settings == nullptr)
			{
				continue;
			}
			const bool bSeen = GDeterminismOriginals.ContainsByPredicate([World](const TPair<TWeakObjectPtr<UWorld>, float>& InPair) { return InPair.Key.Get() == World; });
			if (!bSeen)
			{
				GDeterminismOriginals.Emplace(World, Settings->TimeDilation);
			}
			UGameplayStatics::SetGlobalTimeDilation(World, GDeterminismTimeScale);
		}
	}

	/** run 观察者：开始时挂缩放、每帧给新世界设上、结束时还原并把种子和缩放写进报告。 */
	class FDeterminismObserver final : public IGameTestRunObserver
	{
	public:
		virtual FName GetKey() const override { return TEXT("determinism"); }

		virtual void OnRunBegin(const FGameTestRunRequest& InRequest, const FGameTestRunner& InRunner) override
		{
			RestoreTimeScale();
			Seed = InRequest.RandomSeed;
			bSeedFixed = InRequest.bSeedFixed;
			GDeterminismSeed = Seed.Get(GDeterminismSeed);
			GDeterminismTimeScale = InRequest.TimeScale > 0.0f ? FMath::Clamp(InRequest.TimeScale, GameTestDeterminism::MinTimeScale, GameTestDeterminism::MaxTimeScale) : 1.0f;
			RunTimeScale = GDeterminismTimeScale;
			// 世界已经在跑的话这一帧就设上：预备段的第一个等待也按缩放后的时间走
			ApplyTimeScaleToNewWorlds();
		}

		virtual void OnFrame(const FGameTestRunner& InRunner, double InNowSeconds) override
		{
			ApplyTimeScaleToNewWorlds();
		}

		virtual void OnRunEnd(FGameTestReport& InOutReport) override
		{
			RestoreTimeScale();
			InOutReport.Seed = Seed;
			InOutReport.bSeedFixed = bSeedFixed;
			InOutReport.TimeScale = RunTimeScale;
		}

	private:
		TOptional<int32> Seed;
		bool bSeedFixed = false;
		float RunTimeScale = 1.0f;
	};
}

float GameTestDeterminism::SetBlockTimeScale(float InScale)
{
	const float Previous = GDeterminismTimeScale;
	GDeterminismTimeScale = FMath::Clamp(InScale, MinTimeScale, MaxTimeScale);
	GameTestDeterminismImpl::ApplyTimeScaleToAllWorlds();
	return Previous;
}

void GameTestDeterminism::RestoreBlockTimeScale(float InPrevious)
{
	GDeterminismTimeScale = FMath::Clamp(InPrevious, MinTimeScale, MaxTimeScale);
	GameTestDeterminismImpl::ApplyTimeScaleToAllWorlds();
}

namespace GameTestBuiltin
{
	void RegisterObserverDeterminism()
	{
		FGameTestRunObservers::Get().Register(MakeShared<GameTestDeterminismImpl::FDeterminismObserver>());
	}
}
