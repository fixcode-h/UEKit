// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FJsonObject;

/**
 * 产物根（默认 `Saved/GameTest`）的清理（2.21.0）：旧的 run 目录按份数清，超长返回写的文件覆盖或按份数清。
 * 以前只增不减：每天跑批量测试，几周后堆出上千个目录和几千份没人看的回包，面板按编号找报告也越来越慢。
 *
 * 只删自己写的、认得出名字的东西：
 * - run 目录：名字以 `-年月日-时分秒`（后面可以再有 `-序号`）结尾，里面有 report.json；没有 report.json 的（正在跑，或跑到一半编辑器崩了）
 *   三天以内不动——同一个项目可能开着另一个编辑器在跑。
 * - 运行历史（history.json）还引用着的不删；历史读不出来时这一次什么都不删。
 * - 基线（baselines/）、录制截图（shots/）、用户自己放的文件和目录都不动。要长期留某一次的 run 目录，在目录名后面加几个字就行。
 */
class GAMETEST_API GameTestRunCleanup
{
public:
	/** 是不是 run 的产物目录；OutStamp 是名字里的 `年月日-时分秒`（UTC），排新旧用，不用逐个去读目录时间。 */
	static bool ParseRunDirName(const FString& InDirName, FString& OutStamp);

	/** 纯逻辑：最新的 InMaxRuns 个之外、历史没引用的目录名，旧的在前。InMaxRuns ≤ 0 表示不清理，返回空。 */
	static TArray<FString> PickStale(const TArray<FString>& InDirNames, const TSet<FString>& InReferenced, int32 InMaxRuns);

	/** 历史里引用着的 run 目录名（`outputDir` 的最后一段）。 */
	static TSet<FString> ReferencedDirs(const FJsonObject& InHistory);

	/** 清一遍 run 目录，返回删了几个。在哪个线程调都行（只碰文件）。 */
	static int32 PruneRuns(const FString& InRoot, const FString& InHistoryFile, int32 InMaxRuns);

	/** 放到后台线程清：几百个目录、上万个截图在游戏线程上删会卡一下编辑器。上一遍还没清完就不重复开。 */
	static void PruneRunsInBackground(const FString& InRoot, const FString& InHistoryFile, int32 InMaxRuns);

	/** 一遍最多删这么多个，剩下的下一次 run 结束再删。 */
	static constexpr int32 MaxRemovePerPass = 200;
};

/**
 * 超过字数上限的返回写成的文件（`<产物根>/responses/`）。
 */
class GAMETEST_API GameTestResponseFiles
{
public:
	/**
	 * 写一份，返回文件路径；写不了返回空串。
	 * InFixedName 不为空：写 `<InFixedName>.json`，每次覆盖——作业快照这类反复读的，一次等待就会读几十遍，后一份盖掉前一份就够了。
	 * 为空：写 `<InLabel>-<时间>.json`，并只留最近 InMaxFiles 份。
	 */
	static FString Save(const FString& InDir, const FString& InText, const FString& InLabel, const FString& InFixedName, int32 InMaxFiles);

	/** 只留最近 InMaxFiles 份（≤ 0 不清理），返回删了几个。只认自己起的名字，用户放进来的文件不动。 */
	static int32 Prune(const FString& InDir, int32 InMaxFiles);
};
