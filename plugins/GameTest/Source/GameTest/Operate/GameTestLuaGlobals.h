// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FGameTestDiagSink;
class FJsonObject;

/** Lua 代码里一处改游戏全局表的写法：`_SP.__CGT = {}` → Root `_SP`、Table `[_SP]`、Key `__CGT`。 */
struct GAMETEST_API FGameTestLuaGlobalWrite
{
	/** 整条路径（`_SP.__CGT.CGFoo`），报给人看。 */
	FString Path;
	/** 被写的那张表的路径段（不含最后一段）：运行时按它比对前后的键。 */
	TArray<FString> Table;
	/** 在代码第几行（从 1 起）。 */
	int32 Line = 0;
};

/**
 * Lua 节点改游戏全局表的提示（2.15.0，O9）。
 *
 * 节点代码在沙箱里跑（环境表的 __index 指向 _G）：`X = 1` 只写进环境表，但 `X.Y = 1` 先从 _G 读到 X 再改它的字段，
 * 改的是游戏的全局表（碰杯测试里 Agent 往 `_SP` 注入了一组辅助函数）。不禁止（调试开关确实要改），但要让人知道：
 * 写法检查静态找出这类写法给 warning；运行时外壳比对这几张表前后的键，改了的记进 payload.globalsTouched。
 * 只认 `名字.字段… =` / `名字["字段"]… =` 这种直接写法；经局部变量间接改（local t = _SP; t.x = 1）认不出。
 */
namespace GameTestLuaGlobals
{
	/** 节点代码（`code` 是字符串或一行一个元素的数组）。 */
	GAMETEST_API FString CodeOf(const FJsonObject& InParams);

	/** 静态找改全局表的写法。InLocals：外层给的变量名（args 的键），它们不是全局。 */
	GAMETEST_API TArray<FGameTestLuaGlobalWrite> Scan(const FString& InCode, const TArray<FString>& InLocals);

	/** 写法检查：`lua` 步骤每处改全局表给一条 warning（lua_global_write）。 */
	GAMETEST_API void Validate(const FJsonObject& InParams, FGameTestDiagSink& InSink);
}
