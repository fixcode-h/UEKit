// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UWorld;
struct FGameTestWidgetNode;

/**
 * 截图。
 *
 * 走 `FSlateApplication::TakeScreenshot(游戏窗口)`——同步拿到像素、文件落在我们指定的绝对路径、
 * 还能把控件框画上去。引擎自带的 `FScreenshotRequest` 是异步的、路径由引擎决定
 * （`Saved/Screenshots/<平台>/`），而且拿不到像素就没法标注；不过它的 "含 UI" 分支
 * 本身就是调同一个 Slate 接口（`UGameViewportClient::ProcessScreenShots`），所以两者画面一致。
 *
 * 前提：**必须有真实 RHI**。`-nullrhi` 下 Slate 用空渲染器，截图会是全 0 像素。
 */
class GAMETEST_API GameTestShot
{
public:
	/** 产物根目录（项目 Saved 下），绝对路径。 */
	static FString GetOutputRootDir();

	/** 相对项目根的路径，给 AI 读图用。 */
	static FString ToProjectRelative(const FString& InAbsolutePath);

	/**
	 * 截当前游戏视口（含 UMG；2.5.0 起只截视口，PIE 开在选中的视口里时不会把整个编辑器截进来）。
	 * @param InAnnotateNodes 非空时按控件在视口里的位置画编号框，图例写进 OutPayload 的 boxes。
	 */
	/**
	 * 只拿像素、不存盘（2.13.0，`shot.match` 比图用）：截当前游戏视口，像素是 BGRA（FColor），行优先。
	 * OutOrigin 是截图左上角在 Slate 绝对坐标里的位置、OutScale 是「像素 / Slate 单位」：控件快照的 Position / Size 按
	 * (Position - OutOrigin) * OutScale 换成截图里的像素矩形。
	 */
	static bool CapturePixels(UWorld* InWorld, TArray<FColor>& OutPixels, FIntPoint& OutSize, FVector2D& OutOrigin, float& OutScale, FString& OutMessage);

	static bool CaptureGameWindow(UWorld* InWorld, const FString& InAbsolutePath, const TArray<TSharedPtr<FGameTestWidgetNode>>* InAnnotateNodes, FString& OutMessage, TSharedPtr<FJsonObject>& OutPayload);
};
