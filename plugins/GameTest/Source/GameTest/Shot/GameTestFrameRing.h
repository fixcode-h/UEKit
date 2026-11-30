// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * 失败前回放的一帧（2.13.0，M5）：画面（JPEG，和前一帧一样时共用一份）和当时的步骤、点击、框。
 * 坐标都归一化到游戏视口（0–1），面板直接按比例叠在图上。
 */
struct GAMETEST_API FGameTestReplayFrame
{
	TSharedPtr<TArray64<uint8>> Jpeg;
	int32 Width = 0;
	int32 Height = 0;
	/** 从 run 开始算的秒数。 */
	double RunSeconds = 0.0;
	/** 「第 3 步 · 点使用」（运行覆盖层同一句）。 */
	FString Step;
	bool bClick = false;
	FVector2D Click = FVector2D::ZeroVector;
	FString ClickKind;
	bool bBox = false;
	FVector2D BoxMin = FVector2D::ZeroVector;
	FVector2D BoxMax = FVector2D::ZeroVector;
	/** running / ok / failed */
	FString BoxState;
};

/**
 * 环形缓冲（纯逻辑，可单测）：按时间间隔收帧，超过容量丢最老的。截图由观察者做，这里只管存和取。
 */
class GAMETEST_API FGameTestFrameRing
{
public:
	/** InFps 每秒几帧（1–5），InSeconds 留几秒（2–30）。 */
	void Reset(int32 InFps, int32 InSeconds);

	/** 到没到该收下一帧的时候（上一帧之后过了 1/fps 秒）。 */
	bool IsDue(double InRunSeconds) const;

	void Push(FGameTestReplayFrame&& InFrame);

	const TArray<FGameTestReplayFrame>& GetFrames() const { return Frames; }
	int32 Capacity() const { return MaxFrames; }
	double Interval() const { return IntervalSeconds; }
	/** 最后一帧的画面（画面没变时新帧共用它）。 */
	TSharedPtr<TArray64<uint8>> LastJpeg() const;
	void Clear() { Frames.Reset(); }

private:
	TArray<FGameTestReplayFrame> Frames;
	int32 MaxFrames = 20;
	double IntervalSeconds = 0.5;
	double LastAt = -1.0;
};
