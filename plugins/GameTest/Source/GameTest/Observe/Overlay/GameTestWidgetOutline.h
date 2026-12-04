// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UWidget;
class FSlateWindowElementList;
struct FGeometry;

/**
 * 在视口覆盖层上给一个 UMG 控件描框（2.13.4 从 gt.highlight 抽出来共用）：
 * 面板控件树悬停 / 选中时的描边（gt.highlight）和跑测试时框出这一步操作的控件（运行覆盖层）用同一套算法，
 * 每帧按控件此刻的几何算，控件在动画、列表在滚也跟得住。
 */
namespace GameTestWidgetOutline
{
	/**
	 * 控件此刻在覆盖层本地坐标里的矩形。取控件上一次绘制的几何（和覆盖层同一个绘制空间），四个角都过渲染变换，
	 * 再过 AbsoluteToLocal 消掉窗口平移和 DPI 缩放；旋转过的控件取外接矩形。控件没在画（没构建、已移除）或矩形不到 1 个单位时返回 false。
	 */
	GAMETEST_API bool LocalRect(const UWidget* InWidget, const FGeometry& InOverlayGeometry, FVector2D& OutMin, FVector2D& OutMax);

	/** 绝对坐标矩形换成覆盖层本地坐标（控件已经没了、只剩记下的矩形时用）。 */
	GAMETEST_API void AbsoluteToLocal(const FGeometry& InOverlayGeometry, const FVector2D& InAbsMin, const FVector2D& InAbsMax, FVector2D& OutMin, FVector2D& OutMax);

	/** 沿矩形描一圈线。 */
	GAMETEST_API void Draw(FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FGeometry& InOverlayGeometry, const FVector2D& InMin, const FVector2D& InMax, const FLinearColor& InColor, float InThickness);
}
