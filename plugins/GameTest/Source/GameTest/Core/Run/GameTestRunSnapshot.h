// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FJsonObject;

/**
 * run 的脚本快照（2.15.0，O14 ①）：开跑时把这次跑的场景、被 call 的子脚本、运行配置原样拷进 run 目录的 `scenario/`，
 * 报告的 `snapshot` 记每个文件的哈希。
 *
 * 为什么要：场景常放在版本管理外（ProjectDoc 不是 git、不进 P4），没有历史版本；评审要核对「重构没降低严格度」、
 * 失败要对照「跑的是哪一版」时，以前只能翻旧报告拼。拷的是开跑那一刻盘上的文件，跑的过程中 Agent 再改也不影响它。
 * 只在从场景文件跑时拷（临时步骤没有文件）；单个文件超过 1 MB、总数超过 64 个的跳过并在 `skipped` 里记下。
 */
class GAMETEST_API GameTestRunSnapshot
{
public:
	/**
	 * InScenarioRoot：场景根（绝对路径）；InScenario：场景相对场景根的路径；InCalled：被 call 的子脚本（相对场景根）；
	 * InRunDir：这次 run 的产物目录（绝对路径，不存在会建）。返回 `{dir（快照目录，相对项目根）, files: [{path, sha1, bytes}], skipped?}`；
	 * 场景不在场景根下（自测脚本、临时步骤）或一个都没拷成时返回空。
	 */
	static TSharedPtr<FJsonObject> Save(const FString& InScenarioRoot, const FString& InScenario, const TArray<FString>& InCalled, const FString& InRunDir);

	/** 快照目录名（run 目录下）。 */
	static const TCHAR* DirName();

	static constexpr int32 MaxFiles = 64;
	static constexpr int64 MaxFileBytes = 1024 * 1024;
};
