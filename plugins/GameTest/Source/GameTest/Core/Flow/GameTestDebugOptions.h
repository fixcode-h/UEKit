// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/** gt.run / gt.debug 给的调试选项（协议第 10 节）。 */
struct GAMETEST_API FGameTestDebugOptions
{
	/** 断点（步骤 id 或路径）：执行到它之前暂停。 */
	TSet<FString> Breakpoints;
	/** 从这一步开始：主流程里它之前的步骤不跑（外层块只走包含它的那一串一次）。 */
	FString From;
	/**
	 * 跑到这一步之前暂停。2.10.0 起也可以写段名：`setup` = 预备段跑完停（开始段第一步之前），
	 * `steps` = 开始段跑完停（结束段之前，游戏现场留着）。
	 */
	FString To;
	/** 跑完这一步再暂停（2.10.0，含这一步；`to` 是不含）：Agent 说「只跑到第 3 步」用它。 */
	FString Through;
	/** 失败时先暂停等人看，继续后再按 onFail 处理。 */
	bool bPauseOnFail = false;
};
