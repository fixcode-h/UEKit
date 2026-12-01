// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Misc/DateTime.h"

class FJsonObject;

/** 一组目录里最新的文件（GameTestCodeFreshness::ScanNewest 的结果）。 */
struct GAMETEST_API FGameTestNewestFile
{
	/** 最新文件的修改时间（UTC）；Ticks 为 0 表示一个文件都没有。 */
	FDateTime AtUtc = FDateTime(0);
	/** 最新的那个文件（相对项目根，`/` 分隔）。 */
	FString File;
	/** 扫过的文件数。 */
	int32 Files = 0;
	/** 文件太多没扫完（结果按扫到的算）。 */
	bool bTruncated = false;
};

/**
 * 代码新鲜度（2.15.0，O10 / O11）：项目自己的 Lua 编译工具没通知 GameTest 时，靠看目录的修改时间兜底。
 *
 * `_settings.json` 的两个字段（都是相对项目根的目录，最多 8 个）：
 * - `codeDirs`：游戏真正读的产物（UnLua 项目常见 `Content/ScriptBytecode`、`Content/ScriptConversion`）。
 *   `pie.fresh=code`（默认）时，产物比这次 PIE 新就重开——不管是谁编译的。
 * - `sourceDirs`：源码（`Content/Script`）。开跑时源码比产物新（改了还没编译），报告 `environment` 记一条 `codeStale`，
 *   失败的步骤分诊归到 env 并提示「先编译 Lua」，免得跑旧代码白跑还误判成脚本问题。
 *
 * 面板编译、导表完成后调 `gt.artifacts` 的那条路照旧（GameTestPieState），这里只是兜底，两条谁先发现都算。
 * 只在游戏线程用；扫目录只在 run 开始、确保游戏在跑时各一次，不每帧扫。
 */
class GAMETEST_API GameTestCodeFreshness
{
public:
	/** 校验并读 `codeDirs` / `sourceDirs`（运行配置 FromJson 调）。没写算成功、输出为空。 */
	static bool ParseConfig(const FJsonObject& InJson, TArray<FString>& OutCodeDirs, TArray<FString>& OutSourceDirs, FString& OutError);

	/** 写回 `codeDirs` / `sourceDirs`（运行配置 ToJson 调；空的不写）。 */
	static void WriteConfig(const TArray<FString>& InCodeDirs, const TArray<FString>& InSourceDirs, FJsonObject& OutJson);

	/** 扫一组目录（相对项目根）里最新的文件；不存在的目录跳过。 */
	static FGameTestNewestFile ScanNewest(const TArray<FString>& InProjectRelativeDirs);

	/**
	 * `codeDirs` 里有比这次 PIE 新的产物（pie.ensure 的 fresh=code 用）。读运行配置；没配 codeDirs、PIE 开始时间不知道时返回 false。
	 * OutWhat 写「Content/ScriptBytecode/Foo.lua 08:44:06（UTC）比这次 PIE（08:40:00）新」。
	 */
	static bool AreCodeDirsNewerThanPie(FString& OutWhat);

	/**
	 * run 开始时比较源码和产物（O11）：都配了、源码比产物新（超过 2 秒）时返回 true，OutWhat 写清哪个文件、差多少。
	 * 结果记进进程状态，这次 run 的分诊（GetRunStale）据此把失败归到 env；没配或不旧时清掉。
	 */
	static bool CheckAtRunStart(const TArray<FString>& InCodeDirs, const TArray<FString>& InSourceDirs, FString& OutWhat);

	/** 这次 run 开始时源码比产物新（CheckAtRunStart 记的）。 */
	static bool GetRunStale(FString& OutWhat);

	/** run 结束时清掉（下一次 run 重新判断）。 */
	static void ClearRunStale();

	/** 目录数上限。 */
	static constexpr int32 MaxDirs = 8;
	/** 一组目录最多扫这么多个文件：再多就按扫到的算（报告里标 truncated），开跑不能被一个巨大目录拖住。 */
	static constexpr int32 MaxScanFiles = 100000;
};
