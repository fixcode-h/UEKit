// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FGameTestDiagSink;
class FGameTestFlowContext;
class FJsonObject;
class UObject;

/**
 * 按路径取 Lua 对象（2.15.0，X7）：引用写 `{"lua": "@luaG._SP.ModuleManager.CurrentModule:GetSubModule('ClinkGlasses')"}`。
 *
 * 不按类找（框架自己 new 的类实例，元表常不在 package.loaded，`lua:模块` 认不出），直接沿游戏里本来就有的链取门面：
 * 路径和条件、`obj` 字段同一套写法（`.字段`、`[下标]`、`.Fn(参数)`、`:Fn(参数)`），取到的纯 Lua 表包成替身对象
 * （UGameTestLuaTable），之后 obj.call、obj.find saveAs、条件里 `$cg:Debug_GetState().State` 都按对象走。
 * 每次用到时现取（和 objects 里的来源字符串 "@pawn" 一样），obj.find 存进变量的是这次运行内的引用。
 */
namespace GameTestRefLua
{
	/** 是不是 `{lua: …}` 写法（有 lua 字段、没有 class）。 */
	GAMETEST_API bool Is(const FJsonObject& InJson);

	/** 路径 → 来源文字：`@` 开头原样，否则当全局变量路径补 `@luaG.`（`_SP.X` = `@luaG._SP.X`）。 */
	GAMETEST_API FString SourceText(const FString& InPath);

	/** 取对象。取不到、取到的不是对象（nil、数字、纯数据表）时返回空并写原因和办法。 */
	GAMETEST_API UObject* Resolve(const FString& InSourceText, FGameTestFlowContext& InContext, FString& OutError);

	/** 写法检查：lua 要是非空字符串、只能有 lua 一个字段、路径能解析、起点是 @luaG / @luaMod。 */
	GAMETEST_API void Check(const FJsonObject& InJson, FGameTestDiagSink& InSink);
}
