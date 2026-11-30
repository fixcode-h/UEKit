// Copyright Epic Games, Inc. All Rights Reserved.

// 乱点时盯卡死：一帧超过 hitchMs（默认 2 秒）。断点、暂停期间这一步没被调，帧间隔记 0，不会误报。

#include "Operate/Explore/Watches/GameTestExploreWatchBuiltins.h"

#include "Operate/Explore/GameTestExplore.h"

namespace
{
	class FGameTestExploreWatchHitch final : public IGameTestExploreWatch
	{
	public:
		virtual void Begin(const FGameTestExploreOptions& InOptions, const FGameTestExploreTick& InTick) override
		{
			LimitSeconds = InOptions.HitchMs / 1000.0;
		}

		virtual bool Check(const FGameTestExploreTick& InTick, FGameTestExploreProblem& OutProblem) override
		{
			if (InTick.FrameGap <= LimitSeconds)
			{
				return false;
			}
			OutProblem.Kind = TEXT("hitch");
			const int32 GapMs = static_cast<int32>(InTick.FrameGap * 1000.0);
			OutProblem.Message = InTick.LastClick.IsEmpty()
				? FString::Printf(TEXT("卡了 %d 毫秒（一帧）"), GapMs)
				: FString::Printf(TEXT("点了 %s 之后卡了 %d 毫秒（一帧）"), *InTick.LastClick, GapMs);
			return true;
		}

	private:
		double LimitSeconds = 2.0;
	};
}

namespace GameTestExploreBuiltinWatches
{
	TSharedRef<IGameTestExploreWatch> MakeHitch()
	{
		return MakeShared<FGameTestExploreWatchHitch>();
	}
}
