// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/GameTestRunner.h"

class FGameTestFloatWindow;
class SWidget;

/**
 * 运行窗（2.14.0，用户 2026-12-01 要求「改成编辑器视口外的悬浮窗，加快捷按钮」）：跑测试时在游戏视口上方开一个悬浮小窗，
 * 显示场景名、正在执行的「第 N 步 · 名称」、步骤说明，带暂停 / 继续、单步、停止按钮。
 * 以前这些画在视口里的横幅上，PIE 视口小时看不清；控件框和点击标记仍画在视口里（要对准控件）。
 *
 * 窗口外壳和录制工具栏共用（FGameTestFloatWindow）：可拖到任何地方、编辑器开着期间记住拖到的位置、不抢游戏焦点、不进截图。
 * 按钮走和面板调试按钮同一个入口（执行器的 Pause / Resume / Step、子系统的 CancelCurrentRun）。只在游戏线程上用。
 */
class FGameTestRunWindow : public TSharedFromThis<FGameTestRunWindow>
{
public:
	struct FState
	{
		FString RunName;
		FString StepText;
		FString Detail;
		FGameTestTouch::EState Result = FGameTestTouch::EState::Running;
		/** 文字放大倍数（运行配置 overlayScale）。 */
		float Scale = 1.0f;
	};

	FGameTestRunWindow();

	/** 更新内容；没开窗口或游戏视口换了就在当前游戏视口上方开一个。 */
	void Sync(const FState& InState);
	void Hide();

private:
	TSharedRef<SWidget> Build();

	TSharedRef<FState> State = MakeShared<FState>();
	TSharedRef<FGameTestFloatWindow> Window;
};
