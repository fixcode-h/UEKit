// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Events/Sources/GameTestEventSource.h"

#include "Core/Script/GameTestBuiltins.h"

TGameTestRegistry<IGameTestEventSource>& GameTestEventSources::Get()
{
	static TGameTestRegistry<IGameTestEventSource> Registry;
	GameTestBuiltins::EnsureRegistered();
	return Registry;
}

void GameTestEventSources::TickAll(FGameTestFlowContext& InContext, double InNowSeconds)
{
	for (const TSharedRef<IGameTestEventSource>& Source : Get().GetAll())
	{
		Source->Tick(InContext, InNowSeconds);
	}
}

void GameTestEventSources::UnbindWatch(const FString& InWatch)
{
	for (const TSharedRef<IGameTestEventSource>& Source : Get().GetAll())
	{
		Source->Stop(InWatch);
	}
}

void GameTestEventSources::UnbindAll()
{
	for (const TSharedRef<IGameTestEventSource>& Source : Get().GetAll())
	{
		Source->StopAll();
	}
}
