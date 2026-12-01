// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/GameTestRunner.h"

class FGameTestFloatWindow;
class SWidget;

/**
 * 运行窗（2.14.0，用户 2026-12-01 要求「改成编辑器视口外的悬浮窗，加快捷按钮」；2.17.0 按用户选的 A 卡片式重画）：
 * 跑测试时在游戏视口上方开一个悬浮小窗，一眼看到「现在在做哪一步、做到哪了、在等什么」——
 * 标题栏是状态（正在执行 / 已暂停 / 通过 / 失败）、场景名、总用时、暂停 / 继续、单步、停止；
 * 下面是预备 / 开始 / 结束三段进度条、「第 N / 共 M 步 · 哪一段 · 第几轮」、最大字号的步骤名称、步骤 id / 动作 / 目标标签、
 * 说明、在等界面时等什么和等了多久；失败时原因写在窗里；底栏是上一步和它的用时。
 * 控件框和点击标记仍画在视口里（要对准控件）。
 *
 * 窗口外壳和录制工具栏共用（FGameTestFloatWindow）：可拖到任何地方、编辑器开着期间记住拖到的位置、不抢游戏焦点、不进截图。
 * 按钮走和面板调试按钮同一个入口（执行器的 Pause / Resume / Step、子系统的 CancelCurrentRun）。只在游戏线程上用。
 */
class FGameTestRunWindow : public TSharedFromThis<FGameTestRunWindow>
{
public:
	struct FState
	{
		/** 执行器的「正在执行哪一步」，每帧整份拷过来。 */
		FGameTestStepBanner Banner;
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
