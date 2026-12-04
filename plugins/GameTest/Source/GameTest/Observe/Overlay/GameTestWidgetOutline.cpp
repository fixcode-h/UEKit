// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Overlay/GameTestWidgetOutline.h"

#include "Components/Widget.h"
#include "Layout/Geometry.h"
#include "Rendering/DrawElements.h"
#include "Widgets/SWidget.h"

bool GameTestWidgetOutline::LocalRect(const UWidget* InWidget, const FGeometry& InOverlayGeometry, FVector2D& OutMin, FVector2D& OutMax)
{
	if (InWidget == nullptr)
	{
		return false;
	}
	const TSharedPtr<SWidget> Slate = InWidget->GetCachedWidget();
	if (!Slate.IsValid())
	{
		return false;
	}
	// 2.20.0：用绘制空间的几何、四个角都过渲染变换（用户 2026-12-04 报框和控件对不上）。
	// 以前取 GetCachedGeometry（tick 空间）的 GetAbsolutePosition / Size：只算布局变换，按钮带缩放、平移的渲染变换
	// （按下动画、弹出动画、UMG 里调的 Render Transform）时框还在没变换的位置；tick 空间和覆盖层 OnPaint 拿到的
	// 绘制空间也不总是同一个（重定向窗口、DPI 缩放的视口）。绘制空间和覆盖层同一帧、同一个空间，画出来就贴着控件。
	const FGeometry& Paint = Slate->GetPaintSpaceGeometry();
	const FVector2D Size = FVector2D(Paint.GetLocalSize());
	if (Size.X < 1.0 || Size.Y < 1.0)
	{
		return false;
	}
	const FVector2D Corners[4] = { FVector2D(Paint.LocalToAbsolute(FVector2D(0.0, 0.0))), FVector2D(Paint.LocalToAbsolute(FVector2D(Size.X, 0.0))), FVector2D(Paint.LocalToAbsolute(FVector2D(Size.X, Size.Y))), FVector2D(Paint.LocalToAbsolute(FVector2D(0.0, Size.Y))) };
	// 旋转过的控件取外接矩形：框是轴对齐的，至少把控件整个圈进来
	FVector2D AbsMin = Corners[0];
	FVector2D AbsMax = Corners[0];
	for (const FVector2D& Corner : Corners)
	{
		AbsMin = FVector2D(FMath::Min(AbsMin.X, Corner.X), FMath::Min(AbsMin.Y, Corner.Y));
		AbsMax = FVector2D(FMath::Max(AbsMax.X, Corner.X), FMath::Max(AbsMax.Y, Corner.Y));
	}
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
