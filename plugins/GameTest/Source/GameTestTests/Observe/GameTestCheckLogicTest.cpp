// Copyright Epic Games, Inc. All Rights Reserved.

#include "CQTest.h"

#include "Observe/Checks/Lint/GameTestUiLint.h"
#include "Observe/Perf/GameTestPerfWatch.h"
#include "Shot/Match/GameTestImageDiff.h"

#if WITH_AUTOMATION_WORKER

namespace
{
	// 64x64 的灰底图，给比图用例当基线。
	TArray<FColor> MakeFlat(const FIntPoint& InSize, const FColor& InColor)
	{
		TArray<FColor> Pixels;
		Pixels.Init(InColor, InSize.X * InSize.Y);
		return Pixels;
	}

	void FillRect(TArray<FColor>& InOutPixels, const FIntPoint& InSize, const FIntRect& InRect, const FColor& InColor)
	{
		for (int32 Y = InRect.Min.Y; Y < InRect.Max.Y; ++Y)
		{
			for (int32 X = InRect.Min.X; X < InRect.Max.X; ++X)
			{
				InOutPixels[Y * InSize.X + X] = InColor;
			}
		}
	}
}

TEST_CLASS_WITH_FLAGS(GameTestCheckLogicTest, "GameTest.Checks",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
{
	TEST_METHOD(ImageDiff_SameImageHasNoDiff)
	{
		const FIntPoint Size(64, 64);
		const TArray<FColor> Base = MakeFlat(Size, FColor(120, 120, 120, 255));
		FGameTestImageDiffResult Result;
		FString Error;
		ASSERT_THAT(IsTrue(GameTestImageDiff::Compare(Base, Base, Size, FGameTestImageDiffOptions(), Result, Error), *Error));
		ASSERT_THAT(AreEqual(64, Result.Blocks));
		ASSERT_THAT(AreEqual(0, Result.DiffBlocks));
		ASSERT_THAT(IsTrue(Result.Regions.Num() == 0));
	}

	TEST_METHOD(ImageDiff_NoiseIsIgnored)
	{
		// 零星几个像素差一两个灰度（抗锯齿、压缩噪声）不算差异。
		const FIntPoint Size(64, 64);
		const TArray<FColor> Base = MakeFlat(Size, FColor(120, 120, 120, 255));
		TArray<FColor> Noisy = Base;
		for (int32 Index = 0; Index < Noisy.Num(); Index += 7)
		{
			Noisy[Index] = FColor(122, 121, 119, 255);
		}
		FGameTestImageDiffResult Result;
		FString Error;
		ASSERT_THAT(IsTrue(GameTestImageDiff::Compare(Noisy, Base, Size, FGameTestImageDiffOptions(), Result, Error), *Error));
		ASSERT_THAT(AreEqual(0, Result.DiffBlocks));
	}

	TEST_METHOD(ImageDiff_ChangedAreaFoundAndIgnoreSkipsIt)
	{
		const FIntPoint Size(64, 64);
		const TArray<FColor> Base = MakeFlat(Size, FColor(120, 120, 120, 255));
		TArray<FColor> Changed = Base;
		FillRect(Changed, Size, FIntRect(16, 16, 32, 32), FColor(240, 40, 40, 255));
		FGameTestImageDiffResult Result;
		FString Error;
		ASSERT_THAT(IsTrue(GameTestImageDiff::Compare(Changed, Base, Size, FGameTestImageDiffOptions(), Result, Error), *Error));
		ASSERT_THAT(AreEqual(4, Result.DiffBlocks, TEXT("16x16 的红块正好占 4 个 8x8 块")));
		ASSERT_THAT(AreEqual(1, Result.Regions.Num(), TEXT("相连的块合成一个区域")));
		ASSERT_THAT(IsTrue(Result.Regions[0] == FIntRect(16, 16, 32, 32), TEXT("区域就是红块那一片")));

		FGameTestImageDiffOptions Options;
		Options.Ignore.Add(FIntRect(16, 16, 32, 32));
		ASSERT_THAT(IsTrue(GameTestImageDiff::Compare(Changed, Base, Size, Options, Result, Error), *Error));
		ASSERT_THAT(AreEqual(0, Result.DiffBlocks, TEXT("不比的区域里的变化不算")));
		ASSERT_THAT(AreEqual(60, Result.Blocks, TEXT("碰到不比区域的块不算进总数")));
	}

	TEST_METHOD(ImageDiff_SizeMismatchIsError)
	{
		const TArray<FColor> Base = MakeFlat(FIntPoint(64, 64), FColor::Black);
		const TArray<FColor> Small = MakeFlat(FIntPoint(32, 32), FColor::Black);
		FGameTestImageDiffResult Result;
		FString Error;
		ASSERT_THAT(IsFalse(GameTestImageDiff::Compare(Small, Base, FIntPoint(64, 64), FGameTestImageDiffOptions(), Result, Error)));
		ASSERT_THAT(IsFalse(Error.IsEmpty()));
	}

	TEST_METHOD(PerfHistogram_Percentiles)
	{
		FGameTestPerfHistogram Histogram;
		for (int32 Index = 1; Index <= 100; ++Index)
		{
			Histogram.Add(static_cast<float>(Index));
		}
		ASSERT_THAT(AreEqual(100, Histogram.Count));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(Histogram.Percentile(0.5), 50.0, 0.2)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(Histogram.Percentile(0.95), 95.0, 0.2)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(Histogram.Average(), 50.5, 0.001)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(static_cast<double>(Histogram.Max), 100.0, 0.001)));
		ASSERT_THAT(IsTrue(Histogram.Percentile(1.0) <= Histogram.Max + 0.001, TEXT("百分位不超过最大值")));
	}

	TEST_METHOD(PerfHistogram_EmptyIsZero)
	{
		const FGameTestPerfHistogram Histogram;
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(Histogram.Percentile(0.95), 0.0, 0.0001)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(Histogram.Average(), 0.0, 0.0001)));
	}

	TEST_METHOD(UiLint_LocKeyHeuristic)
	{
		ASSERT_THAT(IsTrue(GameTestUiLint::LooksLikeLocKey(TEXT("#Shop_Title"))));
		ASSERT_THAT(IsTrue(GameTestUiLint::LooksLikeLocKey(TEXT("Shop_Title_Buy"))));
		ASSERT_THAT(IsTrue(GameTestUiLint::LooksLikeLocKey(TEXT("ui.shop.title"))));
		ASSERT_THAT(IsFalse(GameTestUiLint::LooksLikeLocKey(TEXT("购买"))));
		ASSERT_THAT(IsFalse(GameTestUiLint::LooksLikeLocKey(TEXT("Buy"))));
		ASSERT_THAT(IsFalse(GameTestUiLint::LooksLikeLocKey(TEXT("v1.2"))));
		ASSERT_THAT(IsFalse(GameTestUiLint::LooksLikeLocKey(TEXT("Lv.10"))));
		ASSERT_THAT(IsFalse(GameTestUiLint::LooksLikeLocKey(TEXT("Start Game"))));
	}

	TEST_METHOD(UiLint_RectOverlapAndOutside)
	{
		FGameTestLintRect A;
		A.Min = FVector2D(0, 0);
		A.Max = FVector2D(10, 10);
		FGameTestLintRect B;
		B.Min = FVector2D(5, 0);
		B.Max = FVector2D(25, 10);
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(A.OverlapFraction(B), 0.5, 0.0001), TEXT("按较小那个的面积算")));
		FGameTestLintRect Bounds;
		Bounds.Min = FVector2D(0, 0);
		Bounds.Max = FVector2D(20, 20);
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(A.OutsideBy(Bounds), 0.0, 0.0001)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(B.OutsideBy(Bounds), 5.0, 0.0001)));
	}
};

#endif
