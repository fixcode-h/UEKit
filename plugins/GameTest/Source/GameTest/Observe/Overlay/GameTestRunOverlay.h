// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

struct FGameTestTouch;

/**
 * 运行覆盖层（2.12.0，取代以前子系统里只描一个框的高亮层）：跑测试时在游戏视口最上层画
 * - 这一步操作的控件：描框（做着是黄、成功绿、失败红）+ 一块标签「第 3 步 · 点购买 / 控件名（类）/ 规则」；
 * - 点在哪：点击位置一个十字圈加一圈扩散的波纹，旁边小字写怎么点的（真实鼠标 / 虚拟鼠标 / 代码点击）。
 * 人看着画面就能核对「点的是不是我想点的那个」。
 *
 * 不接输入（HitTestInvisible），不改游戏控件；跑完留 2.5 秒淡出，停止时立刻撤掉。
 * 截证据图时（`FHideScope`）不画：截图另有自己的标注，标签文字混进去会干扰 OCR。
 * 没有游戏视口（命令行、无头）时什么都不做。只在游戏线程上用。
 */
class GAMETEST_API FGameTestRunOverlay
{
public:
	FGameTestRunOverlay();
	~FGameTestRunOverlay();

	/** 运行配置 `overlay`（默认开）：关掉时立刻撤掉，之后不再画。 */
	void SetEnabled(bool bInEnabled);
	bool IsEnabled() const { return bEnabled; }

	/** 每帧调：看执行器的「刚碰过的控件」和最近一次点击有没有新的，更新要画的东西、到点淡出。 */
	void Tick(const FGameTestTouch& InTouch, bool bInRunBusy, double InNowSeconds);

	/** 撤掉覆盖层（停止、模块关闭、视口换了）。 */
	void Clear();

	/** 这个作用域里覆盖层不画（截证据图时用）：截图会重绘窗口，画面上的标签不进图。可以嵌套。 */
	struct FHideScope
	{
		FHideScope();
		~FHideScope();
	};

private:
	struct FHolder;
	TUniquePtr<FHolder> Holder;
	bool bEnabled = true;
	/** 已经画过的 touch 序号、点击序号：同一个只画一次，到点摘掉后不再重画。 */
	int64 SeenTouchSerial = -1;
	int64 SeenClickSerial = -1;
};
