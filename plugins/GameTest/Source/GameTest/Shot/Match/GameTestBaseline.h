// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FJsonObject;

/**
 * 比图的基线（2.13.0 `shot.match`）：存本机 `Saved/<输出目录>/baselines/<脚本>/<名字>@<宽>x<高>@<语言>.png`，
 * **不进版本管理**（用户 2026-11-30 定：各人一份，分辨率、语言不同的分开存）。旁边的 `<同名>.log.jsonl` 记最近几次比的结果，
 * 面板「最近几次差异」读它，不用翻每次的报告。
 */
class GAMETEST_API GameTestBaseline
{
public:
	/** 最近几次差异最多留几条。 */
	static constexpr int32 MaxLogLines = 30;

	/** 基线根目录（绝对路径）。 */
	static FString GetRootDir();

	/** 当前界面语言（`zh-Hans`、`en`），进文件名。 */
	static FString CurrentLanguage();

	/**
	 * 基线文件的绝对路径：脚本相对场景根的路径去掉扩展名（临时步骤用 `_steps`），名字和语言里不能进文件名的字符换成 `_`。
	 */
	static FString MakePath(const FString& InScript, const FString& InName, const FIntPoint& InSize, const FString& InLanguage);

	/** 读 PNG 成 BGRA 像素；文件不存在或读不了返回 false。 */
	static bool LoadPng(const FString& InPath, TArray<FColor>& OutPixels, FIntPoint& OutSize, FString& OutError);

	/** 存 PNG（会建目录）。 */
	static bool SavePng(const FString& InPath, const TArray<FColor>& InPixels, const FIntPoint& InSize, FString& OutError);

	/** 往基线旁边的日志追加一条（只留最近 MaxLogLines 条）；写不了不算失败。 */
	static void AppendLog(const FString& InBaselinePath, const TSharedRef<FJsonObject>& InEntry);
};
