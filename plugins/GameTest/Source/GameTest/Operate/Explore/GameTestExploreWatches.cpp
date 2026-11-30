// Copyright Epic Games, Inc. All Rights Reserved.

// explore 的监视器注册表：内置三种第一次用到时登记，可选模块（GAS、项目自己的）可以再往里加。

#include "Operate/Explore/GameTestExplore.h"

#include "Operate/Explore/Watches/GameTestExploreWatchBuiltins.h"

namespace
{
	struct FGameTestExploreWatchEntry
	{
		FName Name;
		GameTestExploreWatches::FFactory Factory;
	};

	TArray<FGameTestExploreWatchEntry>& GetExploreWatchRegistry()
	{
		static TArray<FGameTestExploreWatchEntry> GRegistry = {
			{ TEXT("errors"), &GameTestExploreBuiltinWatches::MakeErrors },
			{ TEXT("hitch"), &GameTestExploreBuiltinWatches::MakeHitch },
			{ TEXT("world"), &GameTestExploreBuiltinWatches::MakeWorld },
		};
		return GRegistry;
	}
}

namespace GameTestExploreWatches
{
	void Register(FName InName, FFactory InFactory)
	{
		TArray<FGameTestExploreWatchEntry>& Registry = GetExploreWatchRegistry();
		Registry.RemoveAll([InName](const FGameTestExploreWatchEntry& Entry) { return Entry.Name == InName; });
		Registry.Add({ InName, MoveTemp(InFactory) });
	}

	void Unregister(FName InName)
	{
		GetExploreWatchRegistry().RemoveAll([InName](const FGameTestExploreWatchEntry& Entry) { return Entry.Name == InName; });
	}

	TArray<TSharedRef<IGameTestExploreWatch>> CreateAll()
	{
		TArray<TSharedRef<IGameTestExploreWatch>> Out;
		for (const FGameTestExploreWatchEntry& Entry : GetExploreWatchRegistry())
		{
			if (Entry.Factory)
			{
				Out.Add(Entry.Factory());
			}
		}
		return Out;
	}

	TArray<FName> GetNames()
	{
		TArray<FName> Out;
		for (const FGameTestExploreWatchEntry& Entry : GetExploreWatchRegistry())
		{
			Out.Add(Entry.Name);
		}
		return Out;
	}
}
