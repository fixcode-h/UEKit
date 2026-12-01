// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UWorld;

/**
 * Lua 模块名的写法（2.15.0，O6）：项目里 package.loaded 的键可能是 `a.b.c`，也可能是 `/a/b/c`（框架按路径 require），
 * 脚本、引用（`lua:模块`）、`@luaMod` 两种写哪种都认；真找不到时列出已加载模块里最像的几个，别只回一句「没有加载」。
 */
namespace GameTestLuaModules
{
	/** 一个模块名的几种写法（原文在第一个）：`a.b.c` ↔ `/a/b/c` ↔ `a/b/c`。 */
	GAMETEST_API TArray<FString> Variants(const FString& InModule);

	/**
	 * 按几种写法找 package.loaded 里的键。找到时 bOutLoaded = true、OutKey 是实际的键；都没有时 bOutLoaded = false。
	 * 读不了 Lua（没 UnLua、世界不对）时返回 false 并写原因。
	 */
	GAMETEST_API bool Resolve(UWorld* InWorld, const FString& InModule, FString& OutKey, bool& bOutLoaded, FString& OutError);

	/** 已加载模块里和 InModule 最像的几个（按段比：最后一段一样的最前）。读不了 Lua 时返回空。 */
	GAMETEST_API TArray<FString> Similar(UWorld* InWorld, const FString& InModule, int32 InMax = 5);

	/** 「没有加载」的完整说明：试过哪几种写法 + 最像的几个已加载模块 + 怎么办。 */
	GAMETEST_API FString NotLoadedMessage(UWorld* InWorld, const FString& InModule);
}
