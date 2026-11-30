// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Run/GameTestRunObserver.h"

#include "Core/Script/GameTestBuiltins.h"

TGameTestRegistry<IGameTestRunObserver>& FGameTestRunObservers::Get()
{
	static TGameTestRegistry<IGameTestRunObserver> Registry;
	GameTestBuiltins::EnsureRegistered();
	return Registry;
}
