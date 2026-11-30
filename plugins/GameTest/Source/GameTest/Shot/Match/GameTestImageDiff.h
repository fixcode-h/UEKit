// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/** 比图的选项（2.13.0 `shot.match`）。 */
struct GAMETEST_API FGameTestImageDiffOptions
{
	/** 块边长（像素）：按块比平均，抗锯齿和压缩噪声只动零星几个像素，平均下来差得很少。 */
	int32 Block = 8;
	/** 一块算「不一样」的门槛（0–1，按亮度和色差算出的块差异）。 */
	float BlockThreshold = 0.06f;
	/** 不比的区域（像素，相对比较的这张图）：碰到它们的块整块跳过、不算进总数。 */
	TArray<FIntRect> Ignore;
};

/** 比图结果。 */
struct GAMETEST_API FGameTestImageDiffResult
{
	/** 参与比较的块数、不一样的块数、比例（不一样 / 参与）。 */
	int32 Blocks = 0;
	int32 DiffBlocks = 0;
	double Ratio = 0.0;
	/** 不一样的地方（相连的块合成一个矩形，像素），按面积从大到小，最多 MaxRegions 个。 */
	TArray<FIntRect> Regions;
	/** 差异热图（和输入同尺寸，BGRA）：底图是这次的画面压暗变灰，不一样的块涂红，不比的区域涂蓝。 */
	TArray<FColor> Heatmap;
};

/**
 * 感知差异比图（纯逻辑，可单测）：两张同尺寸的图按块比亮度和色差（YCbCr），不逐像素比。
 * 块差异 = 0.6 × 块内逐像素亮度差的平均 + 0.4 × 块平均色差（都归一到 0–1）：图标挪了几像素、字号变了，
 * 块内亮度差会明显变大；抗锯齿、JPEG 噪声只在边缘动一两个灰度，平均下来远低于门槛。
 */
class GAMETEST_API GameTestImageDiff
{
public:
	static constexpr int32 MaxRegions = 5;

	/** 尺寸不一致返回 false 并写清两边的尺寸；InCurrent / InBaseline 都是行优先的 BGRA。 */
	static bool Compare(const TArray<FColor>& InCurrent, const TArray<FColor>& InBaseline, const FIntPoint& InSize, const FGameTestImageDiffOptions& InOptions, FGameTestImageDiffResult& OutResult, FString& OutError);

	/** 从一张大图里裁一块（越界的部分收进图内；收完为空返回 false）。 */
	static bool Crop(const TArray<FColor>& InPixels, const FIntPoint& InSize, const FIntRect& InRect, TArray<FColor>& OutPixels, FIntPoint& OutSize);
};
