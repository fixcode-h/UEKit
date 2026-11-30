// Copyright Epic Games, Inc. All Rights Reserved.

// 乱点时盯游戏世界：点着点着 PIE 停了、崩了、地图被切走，都记成问题（点到了退出游戏的按钮也在这里露出来）。

#include "Operate/Explore/Watches/GameTestExploreWatchBuiltins.h"

#include "Operate/Explore/GameTestExplore.h"

#include "Engine/World.h"

namespace
{
	class FGameTestExploreWatchWorld final : public IGameTestExploreWatch
	{
	public:
		virtual void Begin(const FGameTestExploreOptions& InOptions, const FGameTestExploreTick& InTick) override
		{
			StartWorld = InTick.World;
		}

		virtual bool Check(const FGameTestExploreTick& InTick, FGameTestExploreProblem& OutProblem) override
		{
			const UWorld* World = StartWorld.Get();
			if (World != nullptr && !World->bIsTearingDown && InTick.World == World)
			{
				return false;
			}
			OutProblem.Kind = TEXT("world");
			OutProblem.Message = InTick.LastClick.IsEmpty()
				? TEXT("游戏世界没了（PIE 被停、崩了或切了地图）")
				: FString::Printf(TEXT("点了 %s 之后游戏世界没了（PIE 被停、崩了或切了地图）"), *InTick.LastClick);
			return true;
		}

	private:
		TWeakObjectPtr<UWorld> StartWorld;
	};
}

namespace GameTestExploreBuiltinWatches
{
	TSharedRef<IGameTestExploreWatch> MakeWorld()
	{
		return MakeShared<FGameTestExploreWatchWorld>();
	}
}
