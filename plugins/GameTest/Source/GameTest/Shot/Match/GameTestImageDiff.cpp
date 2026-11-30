// Copyright Epic Games, Inc. All Rights Reserved.

#include "Shot/Match/GameTestImageDiff.h"

namespace GameTestImageDiffImpl
{
	/** 一个像素的 Y、Cb、Cr（0–255，BT.601）。 */
	void ToYCbCr(const FColor& InColor, float& OutY, float& OutCb, float& OutCr)
	{
		const float R = InColor.R;
		const float G = InColor.G;
		const float B = InColor.B;
		OutY = 0.299f * R + 0.587f * G + 0.114f * B;
		OutCb = 128.0f - 0.168736f * R - 0.331264f * G + 0.5f * B;
		OutCr = 128.0f + 0.5f * R - 0.418688f * G - 0.081312f * B;
	}

	/** 块 (BlockX, BlockY) 在图里的像素矩形（最后一行 / 列的块可能不满）。 */
	FIntRect BlockRect(int32 InBlockX, int32 InBlockY, int32 InBlock, const FIntPoint& InSize)
	{
		const int32 X0 = InBlockX * InBlock;
		const int32 Y0 = InBlockY * InBlock;
		return FIntRect(X0, Y0, FMath::Min(X0 + InBlock, InSize.X), FMath::Min(Y0 + InBlock, InSize.Y));
	}

	bool Touches(const FIntRect& InA, const FIntRect& InB)
	{
		return InA.Min.X < InB.Max.X && InB.Min.X < InA.Max.X && InA.Min.Y < InB.Max.Y && InB.Min.Y < InA.Max.Y;
	}

	void Paint(TArray<FColor>& InOutPixels, const FIntPoint& InSize, const FIntRect& InRect, const FColor& InColor, float InAlpha)
	{
		for (int32 Y = InRect.Min.Y; Y < InRect.Max.Y; ++Y)
		{
			for (int32 X = InRect.Min.X; X < InRect.Max.X; ++X)
			{
				FColor& Pixel = InOutPixels[Y * InSize.X + X];
				Pixel.R = static_cast<uint8>(FMath::Lerp(static_cast<float>(Pixel.R), static_cast<float>(InColor.R), InAlpha));
				Pixel.G = static_cast<uint8>(FMath::Lerp(static_cast<float>(Pixel.G), static_cast<float>(InColor.G), InAlpha));
				Pixel.B = static_cast<uint8>(FMath::Lerp(static_cast<float>(Pixel.B), static_cast<float>(InColor.B), InAlpha));
			}
		}
	}
}

bool GameTestImageDiff::Compare(const TArray<FColor>& InCurrent, const TArray<FColor>& InBaseline, const FIntPoint& InSize, const FGameTestImageDiffOptions& InOptions, FGameTestImageDiffResult& OutResult, FString& OutError)
{
	namespace Impl = GameTestImageDiffImpl;
	OutResult = FGameTestImageDiffResult();
	const int32 Expected = InSize.X * InSize.Y;
	if (InSize.X <= 0 || InSize.Y <= 0 || InCurrent.Num() < Expected)
	{
		OutError = TEXT("这次的图是空的");
		return false;
	}
	if (InBaseline.Num() != InCurrent.Num())
	{
		OutError = FString::Printf(TEXT("和基线尺寸不一样（这次 %dx%d，基线 %d 个像素）"), InSize.X, InSize.Y, InBaseline.Num());
		return false;
	}

	const int32 Block = FMath::Clamp(InOptions.Block, 2, 64);
	const int32 BlocksX = FMath::DivideAndRoundUp(InSize.X, Block);
	const int32 BlocksY = FMath::DivideAndRoundUp(InSize.Y, Block);

	// 热图底图：这次的画面变灰压暗，红块才显眼
	OutResult.Heatmap.SetNumUninitialized(Expected);
	for (int32 Index = 0; Index < Expected; ++Index)
	{
		const FColor& Pixel = InCurrent[Index];
		const uint8 Gray = static_cast<uint8>((static_cast<int32>(Pixel.R) * 77 + static_cast<int32>(Pixel.G) * 150 + static_cast<int32>(Pixel.B) * 29) >> 9);
		OutResult.Heatmap[Index] = FColor(Gray, Gray, Gray, 255);
	}

	// 0 = 不比、1 = 一样、2 = 不一样
	TArray<uint8> Marks;
	Marks.SetNumZeroed(BlocksX * BlocksY);
	for (int32 BlockY = 0; BlockY < BlocksY; ++BlockY)
	{
		for (int32 BlockX = 0; BlockX < BlocksX; ++BlockX)
		{
			const FIntRect Rect = Impl::BlockRect(BlockX, BlockY, Block, InSize);
			const bool bIgnored = InOptions.Ignore.ContainsByPredicate([&Rect](const FIntRect& InIgnore) { return Impl::Touches(Rect, InIgnore); });
			if (bIgnored)
			{
				Impl::Paint(OutResult.Heatmap, InSize, Rect, FColor(60, 120, 255), 0.35f);
				continue;
			}

			double LumaDiff = 0.0;
			double CbA = 0.0;
			double CrA = 0.0;
			double CbB = 0.0;
			double CrB = 0.0;
			int32 Count = 0;
			for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
			{
				for (int32 X = Rect.Min.X; X < Rect.Max.X; ++X)
				{
					float YA = 0.0f;
					float CbPixelA = 0.0f;
					float CrPixelA = 0.0f;
					float YB = 0.0f;
					float CbPixelB = 0.0f;
					float CrPixelB = 0.0f;
					Impl::ToYCbCr(InCurrent[Y * InSize.X + X], YA, CbPixelA, CrPixelA);
					Impl::ToYCbCr(InBaseline[Y * InSize.X + X], YB, CbPixelB, CrPixelB);
					LumaDiff += FMath::Abs(YA - YB);
					CbA += CbPixelA;
					CrA += CrPixelA;
					CbB += CbPixelB;
					CrB += CrPixelB;
					++Count;
				}
			}
			if (Count == 0)
			{
				continue;
			}
			const double Chroma = (FMath::Abs(CbA - CbB) + FMath::Abs(CrA - CrB)) / (2.0 * Count);
			const double Score = (0.6 * LumaDiff / Count + 0.4 * Chroma) / 255.0;
			++OutResult.Blocks;
			const bool bDiff = Score > InOptions.BlockThreshold;
			Marks[BlockY * BlocksX + BlockX] = bDiff ? 2 : 1;
			if (bDiff)
			{
				++OutResult.DiffBlocks;
				Impl::Paint(OutResult.Heatmap, InSize, Rect, FColor(255, 40, 40), static_cast<float>(FMath::Clamp(0.45 + Score * 2.0, 0.45, 0.9)));
			}
		}
	}
	OutResult.Ratio = OutResult.Blocks > 0 ? static_cast<double>(OutResult.DiffBlocks) / OutResult.Blocks : 0.0;

	// 相连的不一样的块（上下左右）合成一个区域：报告里说「哪几处不一样」，而不是几百个块
	TArray<bool> Visited;
	Visited.SetNumZeroed(Marks.Num());
	TArray<int32> Stack;
	for (int32 Start = 0; Start < Marks.Num(); ++Start)
	{
		if (Marks[Start] != 2 || Visited[Start])
		{
			continue;
		}
		FIntRect Region(INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN);
		Stack.Reset();
		Stack.Add(Start);
		Visited[Start] = true;
		while (Stack.Num() > 0)
		{
			const int32 Cell = Stack.Pop();
			const int32 CellX = Cell % BlocksX;
			const int32 CellY = Cell / BlocksX;
			const FIntRect Rect = Impl::BlockRect(CellX, CellY, Block, InSize);
			Region.Min.X = FMath::Min(Region.Min.X, Rect.Min.X);
			Region.Min.Y = FMath::Min(Region.Min.Y, Rect.Min.Y);
			Region.Max.X = FMath::Max(Region.Max.X, Rect.Max.X);
			Region.Max.Y = FMath::Max(Region.Max.Y, Rect.Max.Y);
			const int32 Neighbors[4][2] = { { CellX - 1, CellY }, { CellX + 1, CellY }, { CellX, CellY - 1 }, { CellX, CellY + 1 } };
			for (const int32* Neighbor : Neighbors)
			{
				if (Neighbor[0] < 0 || Neighbor[0] >= BlocksX || Neighbor[1] < 0 || Neighbor[1] >= BlocksY)
				{
					continue;
				}
				const int32 Next = Neighbor[1] * BlocksX + Neighbor[0];
				if (Marks[Next] == 2 && !Visited[Next])
				{
					Visited[Next] = true;
					Stack.Add(Next);
				}
			}
		}
		OutResult.Regions.Add(Region);
	}
	OutResult.Regions.Sort([](const FIntRect& InA, const FIntRect& InB) { return InA.Area() > InB.Area(); });
	if (OutResult.Regions.Num() > MaxRegions)
	{
		OutResult.Regions.SetNum(MaxRegions);
	}
	return true;
}

bool GameTestImageDiff::Crop(const TArray<FColor>& InPixels, const FIntPoint& InSize, const FIntRect& InRect, TArray<FColor>& OutPixels, FIntPoint& OutSize)
{
	const FIntRect Clipped(FMath::Clamp(InRect.Min.X, 0, InSize.X), FMath::Clamp(InRect.Min.Y, 0, InSize.Y), FMath::Clamp(InRect.Max.X, 0, InSize.X), FMath::Clamp(InRect.Max.Y, 0, InSize.Y));
	OutSize = FIntPoint(Clipped.Width(), Clipped.Height());
	OutPixels.Reset();
	if (OutSize.X <= 0 || OutSize.Y <= 0 || InPixels.Num() < InSize.X * InSize.Y)
	{
		OutSize = FIntPoint::ZeroValue;
		return false;
	}
	OutPixels.Reserve(OutSize.X * OutSize.Y);
	for (int32 Y = Clipped.Min.Y; Y < Clipped.Max.Y; ++Y)
	{
		OutPixels.Append(&InPixels[Y * InSize.X + Clipped.Min.X], OutSize.X);
	}
	return true;
}
