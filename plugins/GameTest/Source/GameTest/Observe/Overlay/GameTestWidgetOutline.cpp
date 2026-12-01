// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Overlay/GameTestWidgetOutline.h"

#include "Components/Widget.h"
#include "Layout/Geometry.h"
#include "Rendering/DrawElements.h"

bool GameTestWidgetOutline::LocalRect(const UWidget* InWidget, const FGeometry& InOverlayGeometry, FVector2D& OutMin, FVector2D& OutMax)
{
	if (InWidget == nullptr || !InWidget->GetCachedWidget().IsValid())
	{
		return false;
	}
	const FGeometry& Cached = InWidget->GetCachedGeometry();
	const FVector2D AbsMin = FVector2D(Cached.GetAbsolutePosition());
	const FVector2D AbsMax = AbsMin + FVector2D(Cached.GetAbsoluteSize());
	if (AbsMax.X - AbsMin.X < 1.0 || AbsMax.Y - AbsMin.Y < 1.0)
	{
		return false;
	}
	AbsoluteToLocal(InOverlayGeometry, AbsMin, AbsMax, OutMin, OutMax);
	return true;
}

void GameTestWidgetOutline::AbsoluteToLocal(const FGeometry& InOverlayGeometry, const FVector2D& InAbsMin, const FVector2D& InAbsMax, FVector2D& OutMin, FVector2D& OutMax)
{
	OutMin = FVector2D(InOverlayGeometry.AbsoluteToLocal(InAbsMin));
	OutMax = FVector2D(InOverlayGeometry.AbsoluteToLocal(InAbsMax));
}

void GameTestWidgetOutline::Draw(FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FGeometry& InOverlayGeometry, const FVector2D& InMin, const FVector2D& InMax, const FLinearColor& InColor, float InThickness)
{
	const TArray<FVector2D> Outline = { FVector2D(InMin.X, InMin.Y), FVector2D(InMax.X, InMin.Y), FVector2D(InMax.X, InMax.Y), FVector2D(InMin.X, InMax.Y), FVector2D(InMin.X, InMin.Y) };
	FSlateDrawElement::MakeLines(OutDrawElements, InLayerId, InOverlayGeometry.ToPaintGeometry(), Outline, ESlateDrawEffect::None, InColor, /*bAntialias=*/true, InThickness);
}
