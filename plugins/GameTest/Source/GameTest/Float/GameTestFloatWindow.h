// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Layout/Margin.h"

class SBorder;
class SWidget;
class SWindow;
class UGameViewportClient;

/**
 * GameTest 的悬浮小窗外壳（2.14.0 从录制工具栏抽出来，录制工具栏和运行窗共用）。
 *
 * 编辑器的一个独立小窗口（不带系统标题栏的 SWindow，作为游戏视口所在窗口的子窗口），不是游戏界面：
 * 不挂在游戏视口里，不会被游戏自己的界面盖住、不混进游戏的控件树、不进视口截图；可以拖到屏幕任何地方。
 * 没拖过时按锚点跟着游戏视口摆；拖过之后留在拖到的位置（FOptions::bRememberPlace 时下次打开也回到那里，只在内存里记）。
 * 窗口不抢焦点（ActivationPolicy Never、按钮不可聚焦）：点它不会让游戏失去键盘焦点。
 * 窗口大小每帧按内容算。只在游戏线程上用。
 *
 * **为什么在 UE 里放界面**（UEKit「界面在面板网页里做」的例外）：录制工具栏（用户 2026-11-17 同意）、
 * 运行窗（用户 2026-12-01 要求）都是人盯着游戏画面时要马上看、马上点的，切到浏览器会让游戏失焦、鼠标被锁住时切不过去。
 */
class GAMETEST_API FGameTestFloatWindow : public TSharedFromThis<FGameTestFloatWindow>
{
public:
	enum class EAnchor : uint8
	{
		/** 视口里面、贴着底边居中（录制工具栏）。 */
		InsideBottom,
		/** 视口外面、贴着顶边上方居中；上面放不下（视口顶着屏幕）时放进视口顶边里面（运行窗）。 */
		AboveTop,
	};

	struct FOptions
	{
		FString Title;
		EAnchor Anchor = EAnchor::InsideBottom;
		/** 离视口边的距离（Slate 单位，按视口的 DPI 缩放）。 */
		double Gap = 8.0;
		/** 面板内边距。 */
		FMargin Padding = FMargin(8.0f, 4.0f, 4.0f, 4.0f);
		/** 拖过的位置下次打开还用（编辑器开着期间，不存盘）。 */
		bool bRememberPlace = false;
	};

	explicit FGameTestFloatWindow(const FOptions& InOptions);

	/**
	 * 每帧调：没开窗口或游戏视口换了（PIE 重开）就在当前游戏视口旁边开一个，内容用 InBuildContent 建（只在开窗时建一次，
	 * 内容里的文字用 _Lambda 每帧取）。没有游戏视口时什么都不做，返回 false。
	 */
	bool Sync(const TFunction<TSharedRef<SWidget>()>& InBuildContent);

	/** 关掉窗口。 */
	void Hide();

	bool IsOpen() const;

	/** 屏幕坐标是不是落在窗口上。 */
	bool Contains(const FVector2D& InScreenPosition) const;

private:
	bool Open(UGameViewportClient* InViewport, const TFunction<TSharedRef<SWidget>()>& InBuildContent);
	/** 没拖过时按锚点把窗口摆到游戏视口旁边（视口移动、缩放后每帧跟上）。 */
	void FollowViewport();
	/** 把窗口大小改成正好包住内容（每帧，差一个像素以上才改）。 */
	void FitToContent();
	/** 内容外面包一层可以按住拖的面板。 */
	TSharedRef<SWidget> Wrap(const TSharedRef<SWidget>& InContent);
	/** 拖动目标夹在整个桌面里，窗口不会整个出屏幕找不回来。 */
	FVector2D ClampToDesktop(const FVector2D& InTarget) const;

	FOptions Options;
	TSharedPtr<SWindow> Window;
	TSharedPtr<SBorder> Panel;
	TWeakObjectPtr<UGameViewportClient> Viewport;

	bool bPlaced = false;
	/** 拖到的位置（屏幕像素），bRememberPlace 时重开窗口回到这里。 */
	FVector2D PlacedAt = FVector2D::ZeroVector;
	/** 按下时鼠标相对窗口左上角的位置（屏幕像素），拖动中保持不变。 */
	FVector2D GrabOffset = FVector2D::ZeroVector;
	bool bDragging = false;
};
