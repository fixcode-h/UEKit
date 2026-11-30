// Copyright Epic Games, Inc. All Rights Reserved.

#include "Shot/GameTestFrameRing.h"

void FGameTestFrameRing::Reset(int32 InFps, int32 InSeconds)
{
	const int32 Fps = FMath::Clamp(InFps, 1, 5);
	const int32 Seconds = FMath::Clamp(InSeconds, 2, 30);
	IntervalSeconds = 1.0 / Fps;
	MaxFrames = Fps * Seconds;
	LastAt = -1.0;
	Frames.Reset();
}

bool FGameTestFrameRing::IsDue(double InRunSeconds) const
{
	// 留一点余量：帧率不稳时 0.499 秒也算到点，不然 2 帧 / 秒会掉成 1 帧多
	return LastAt < 0.0 || InRunSeconds - LastAt >= IntervalSeconds * 0.95;
}

void FGameTestFrameRing::Push(FGameTestReplayFrame&& InFrame)
{
	LastAt = InFrame.RunSeconds;
	Frames.Add(MoveTemp(InFrame));
	if (Frames.Num() > MaxFrames)
	{
		// 容量只有几十帧：挪数组比维护环形下标简单，代价可以忽略
		Frames.RemoveAt(0, Frames.Num() - MaxFrames);
	}
}

TSharedPtr<TArray64<uint8>> FGameTestFrameRing::LastJpeg() const
{
	return Frames.Num() > 0 ? Frames.Last().Jpeg : nullptr;
}
