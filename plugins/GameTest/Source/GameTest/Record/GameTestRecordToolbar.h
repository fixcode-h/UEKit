// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FGameTestFloatWindow;
class SWidget;

/**
 * 录制时的一小条工具栏：录移动、记下位置、在这附近、断言、检查点、停止。
 *
 * 窗口外壳（独立小窗、可拖、不抢焦点、跟着视口）是共用的 FGameTestFloatWindow（2.14.0 起和运行窗共用），
 * 这里只管工具栏的内容。一开始停在游戏视口的中下方，拖动和点按钮的按下、松开都落在工具栏上，录制器照「点在工具栏上不录」跳过。
 *
 * **为什么在 UE 里放界面**（UEKit「界面在面板网页里做」的例外，用户 2026-11-17 同意）：录移动时人在游戏窗口里走，
 * 走到了要马上点「结束」，切到浏览器点会让游戏失焦、鼠标被游戏锁住时根本切不过去。
 * 只在录制时出现、不进 Shipping、不存任何设置（拖动位置只在内存里），回放时没有它。
 * 鼠标被游戏锁住（射击类视角）时用快捷键 Alt+数字，效果一样。只在游戏线程上用。
 */
class FGameTestRecordToolbar : public TSharedFromThis<FGameTestRecordToolbar>
{
public:
	/** 工具栏显示的内容：由录制器每帧填。 */
	struct FState
	{
		FString Status;
		bool bMoving = false;
		bool bHotkeys = true;
		bool bPickArmed = false;
		/** 拾取模式时提示行显示的话（「下一次点击录成断言」「……录成等到」） */
		FString PickHint;
		FString Notice;
	};

	FGameTestRecordToolbar();

	/** 更新内容；没开窗口或游戏视口换了（PIE 重开）就在当前游戏视口旁边开一个。没有游戏视口时什么都不做。 */
	void Sync(const FState& InState);

	/** 关掉工具栏窗口。 */
	void Hide();

	/** 屏幕坐标是不是落在工具栏上。 */
	bool Contains(const FVector2D& InScreenPosition) const;

private:
	TSharedRef<SWidget> Build();

	TSharedRef<FState> State = MakeShared<FState>();
	TSharedRef<FGameTestFloatWindow> Window;
};
