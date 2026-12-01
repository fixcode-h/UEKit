// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Ref/GameTestRefLua.h"

#include "Core/Expr/GameTestExpr.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Observe/Sources/GameTestPathText.h"

#include "Dom/JsonObject.h"
#include "GameTestCompat.h"

bool GameTestRefLua::Is(const FJsonObject& InJson)
{
	return InJson.HasField(TEXT("lua")) && !InJson.HasField(TEXT("class"));
}

FString GameTestRefLua::SourceText(const FString& InPath)
{
	const FString Text = InPath.TrimStartAndEnd();
	if (Text.IsEmpty() || Text.StartsWith(TEXT("@")))
	{
		return Text;
	}
	return TEXT("@luaG.") + Text;
}

UObject* GameTestRefLua::Resolve(const FString& InSourceText, FGameTestFlowContext& InContext, FString& OutError)
{
	const FGameTestValue Value = GameTestPathText::ResolveSourceText(InSourceText, InContext);
	if (UObject* Object = Value.GetObject())
	{
		return Object;
	}
	if (Value.IsUnresolved())
	{
		OutError = FString::Printf(TEXT("按路径取 Lua 对象 %s 取不到：%s"), *InSourceText, *Value.GetString());
	}
	else if (Value.Type == EGameTestValueType::Null)
	{
		OutError = FString::Printf(TEXT("按路径取 Lua 对象 %s 得到的是 nil：对象还没创建（模块没进、玩法没开始），先等它出现再取"), *InSourceText);
	}
	else
	{
		// 纯数据表（没元表、没函数）按值给，不当对象；UELink 2.26 之前所有 Lua 表都按值给
		OutError = FString::Printf(TEXT("按路径取 Lua 对象 %s 得到的是 %s，不是对象：要取的是带函数或元表的 Lua 对象（UELink 2.26.0 起才认得出，旧版先升级 UELink）；只读数据用 @luaG 路径写在条件、取值里"),
			*InSourceText, *Value.TypeName());
	}
	return nullptr;
}

void GameTestRefLua::Check(const FJsonObject& InJson, FGameTestDiagSink& InSink)
{
	for (const auto& Pair : InJson.Values)
	{
		if (GAMETEST_JSON_KEY(Pair.Key) != TEXT("lua"))
		{
			InSink.Error(TEXT("unknown_field"), FString::Printf(TEXT("按路径取 Lua 对象只写 lua 一个字段，%s 不认（要按类找就写 {\"class\": \"lua:模块\", \"ident\": […]}）"), *GAMETEST_JSON_KEY(Pair.Key)));
		}
	}
	FString Path;
	if (!InJson.TryGetStringField(TEXT("lua"), Path) || Path.TrimStartAndEnd().IsEmpty())
	{
		InSink.Error(TEXT("bad_type"), TEXT("lua 要写 Lua 路径字符串，例：\"@luaG._SP.ModuleManager.CurrentModule:GetSubModule('ClinkGlasses')\""));
		return;
	}
	const FString Source = SourceText(Path);
	if (!Source.StartsWith(TEXT("@luaG.")) && !Source.StartsWith(TEXT("@luaMod.")))
	{
		InSink.Error(TEXT("bad_type"), FString::Printf(TEXT("lua 的路径 %s 要从 @luaG（全局变量）或 @luaMod（已加载模块）开始"), *Path.Left(80)));
		return;
	}
	FString Error;
	if (!GameTestExprCache::Get(Source, Error).IsValid())
	{
		InSink.Error(TEXT("expr_syntax"), FString::Printf(TEXT("lua 的路径 %s 写不对：%s"), *Path.Left(80), *Error));
	}
}
