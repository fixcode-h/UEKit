// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

struct FGameTestReport;

/**
 * run 的产物目录（2.21.0）：起名、写报告。
 *
 * 目录都在产物根（默认 `Saved/GameTest`）下，一层一个 run：`<场景名>[-<行名>]-<UTC 年月日-时分秒>-<运行序号>`。
 * 以前只有场景名和到秒的时间：按表跑、失败自动重跑时同一秒里的几次共用一个目录，报告和截图互相覆盖；场景名里有 `?`、`:`、`/`
 * 时目录建不出来或者多出一层，这次 run 就没有报告。
 */
class GAMETEST_API GameTestRunFiles
{
public:
	/** 目录名（纯逻辑）：名字和行名里文件系统不认的字符换成 `_`，各自限长；序号在本次编辑器会话里递增。 */
	static FString MakeDirName(const FString& InName, const FString& InRow, const FDateTime& InNowUtc, int32 InSequence);

	/** 产物目录的绝对路径。正好已经有同名的（同一个项目开了两个编辑器，各自从 1 数）就在后面接 `-2`、`-3`，不和别人共用。 */
	static FString MakeDir(const FString& InRoot, const FString& InName, const FString& InRow, const FDateTime& InNowUtc, int32 InSequence);

	/**
	 * 把报告写进 `<InDir>/report.json`。写不了返回 false，OutError 说清楚哪一步没成、怎么办（会放进返回给用户看）。
	 * 报告是证物，不是被测对象：存不下不改判 run 的结论。
	 */
	static bool WriteReport(const FGameTestReport& InReport, const FString& InDir, FString& OutError);

	static constexpr int32 MaxNameChars = 48;
	static constexpr int32 MaxRowChars = 24;
};
