// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class IGameTestExploreWatch;

/** 内置监视器的工厂（一种一个文件，在 GameTestExploreWatches.cpp 里第一次用到时登记）。 */
namespace GameTestExploreBuiltinWatches
{
	/** 错误日志：Lua 报错、Ensure、任何类别的 Error（Watches/GameTestExploreWatchErrors.cpp）。 */
	TSharedRef<IGameTestExploreWatch> MakeErrors();

	/** 卡死：一帧超过 hitchMs（Watches/GameTestExploreWatchHitch.cpp）。 */
	TSharedRef<IGameTestExploreWatch> MakeHitch();

	/** 游戏世界没了：PIE 被停、崩了、地图切走（Watches/GameTestExploreWatchWorld.cpp）。 */
	TSharedRef<IGameTestExploreWatch> MakeWorld();
}
