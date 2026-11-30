// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * 插件自带的自测场景（设计稿 P5，2.13.0）：放在插件目录 `SelfTest/` 下，跟着插件装进项目，不写进项目的场景根。
 * 场景路径写成 `@selftest/<文件>`，`gt.run` 单跑、`gt.run selftest=true` 一次全跑都按这个前缀找到插件目录；
 * 历史和报告也按这个名字记，不和项目自己的场景混。靶子是 GameTestTests 模块里的 C++ 界面 `GameTestSelfTestScreen`。
 */
namespace GameTestSelfTests
{
	/** 场景路径的前缀。 */
	GAMETEST_API const TCHAR* Prefix();

	/** 插件目录下的 `SelfTest/`（绝对路径）；找不到插件时为空。 */
	GAMETEST_API FString Dir();

	/** `@selftest/x.json` → 绝对路径；不是这个前缀返回 false。 */
	GAMETEST_API bool Resolve(const FString& InPath, FString& OutAbsolutePath);

	/** 全部自测场景（`@selftest/<文件>`，按文件名排；子目录 `common/` 里给 call 的不算）。 */
	GAMETEST_API TArray<FString> List();
}
