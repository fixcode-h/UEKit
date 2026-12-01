// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Fonts/SlateFontInfo.h"

class SWidget;
struct FButtonStyle;
struct FSlateBrush;

/**
 * GameTest 悬浮小窗（录制工具栏、运行窗）共用的样式和小部件（2.14.0 从录制工具栏抽出来）。
 * 颜色是线性空间（Slate 画的时候再转 sRGB），对着 UE 编辑器深色主题的面板和按钮调；不依赖编辑器样式，独立游戏进程里也有。
 */
namespace GameTestFloatStyle
{
	extern GAMETEST_API const FLinearColor PanelColor;
	extern GAMETEST_API const FLinearColor TextColor;
	extern GAMETEST_API const FLinearColor DimColor;
	extern GAMETEST_API const FLinearColor DangerColor;
	extern GAMETEST_API const FLinearColor NoticeColor;
	/** 步骤的成败色：做着黄、成功绿、失败红（运行窗的状态灯和视口里的控件框、横幅同一套）。 */
	extern GAMETEST_API const FLinearColor RunningColor;
	extern GAMETEST_API const FLinearColor SuccessColor;
	extern GAMETEST_API const FLinearColor FailureColor;
	/** 「停止」按钮的字色：淡红底上的浅红字。 */
	extern GAMETEST_API const FLinearColor StopLabelColor;

	/** 一排控件的统一高度：按钮、把手、分隔线都按它对齐。 */
	constexpr float RowHeight = 24.0f;

	/** 圆角深色面板加一圈很淡的描边（窗口不透明，底色也不透明）。 */
	GAMETEST_API const FSlateBrush* PanelBrush();
	/** 普通按钮：平时透明只有字，悬停出浅底、按下再深一点。 */
	GAMETEST_API const FButtonStyle& ButtonStyle();
	/** 「停止」按钮：淡红底，不容易误点又一眼找得到。 */
	GAMETEST_API const FButtonStyle& StopButtonStyle();
	GAMETEST_API FSlateFontInfo Font(int32 InSize, bool bInBold = false);

	/** 把手：2×3 个小点，告诉用户这里可以按住拖。不接点击，按下落到外层的面板上处理。 */
	GAMETEST_API TSharedRef<SWidget> MakeGrip();
	/** 竖分隔线：把几组操作分开。 */
	GAMETEST_API TSharedRef<SWidget> MakeSeparator();
	/** 实心小圆点（状态灯），颜色每帧取，可以呼吸闪。 */
	GAMETEST_API TSharedRef<SWidget> MakeDot(TFunction<FLinearColor()> InColor, float InSize = 8.0f);

	/**
	 * 按钮：不拿键盘焦点（点完焦点还在游戏上，快捷键、录按键不受影响）。InKeys 非空时用暗色小字跟在后面、也进提示，
	 * InShowKeys 返回 false 时不显示小字。InLabel 每帧取（「暂停 / 继续」这种会变的按钮）。
	 */
	GAMETEST_API TSharedRef<SWidget> MakeButton(TFunction<FString()> InLabel, const FString& InKeys, TFunction<bool()> InShowKeys, TFunction<void()> InOnClick, const FButtonStyle& InStyle, const FLinearColor& InLabelColor, TFunction<bool()> InEnabled = nullptr);
}
