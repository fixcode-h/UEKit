// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Ref/GameTestClassFilter.h"

#include "Observe/Lua/GameTestLuaModules.h"
#include "Observe/Lua/GameTestLuaObjects.h"
#include "Observe/Sources/GameTestObjectRoots.h"

#include "UObject/Object.h"

bool FGameTestClassFilter::ParseLua(const FString& InClass, FString& OutModule)
{
	const FString Trimmed = InClass.TrimStartAndEnd();
	if (!Trimmed.StartsWith(TEXT("lua:"), ESearchCase::IgnoreCase))
	{
		return false;
	}
	OutModule = Trimmed.Mid(4).TrimStartAndEnd();
	return true;
}

bool FGameTestClassFilter::Build(const FString& InClass, UWorld* InWorld, FString& OutError, FName& OutCode)
{
	Class = InClass;
	LuaModule.Reset();
	LuaPaths.Reset();
	LuaTables.Reset();
	LuaRefs.Reset();
	LuaEmptyWhy.Reset();
	FString Module;
	if (!ParseLua(InClass, Module))
	{
		return true;
	}
	if (Module.IsEmpty())
	{
		OutError = TEXT("class 写了 lua: 但没写模块名（例：lua:UI.ShopPanel）");
		OutCode = TEXT("lua_class_missing");
		return false;
	}
	LuaModule = Module;

	TArray<FString> TargetChain;
	bool bLoaded = false;
	if (!GameTestLuaObjects::ModuleChain(InWorld, Module, TargetChain, bLoaded, OutError))
	{
		OutCode = TEXT("lua_class_missing");
		return false;
	}
	// 写的是 a.b.c、package.loaded 的键是 /a/b/c 时（2.15.0）：之后按实际的键比，别的对象的模块名才对得上
	if (bLoaded && TargetChain.Num() > 0)
	{
		Module = TargetChain[0];
		LuaModule = Module;
	}
	// 纯 Lua 实例（2.2.0）：Lua 框架自己 new 的表，UnLua 的对象表里没有；Lua 设置配了类名字段时模块没加载也能按字段认
	FString TableError;
	FGameTestLuaScan Scan;
	if (!GameTestLuaObjects::ListTables(InWorld, Module, LuaTables, TableError, &Scan))
	{
		LuaTables.Reset();
	}
	for (const FGameTestLuaInstance& Table : LuaTables)
	{
		LuaRefs.Add(Table.Ref);
	}
	if (!bLoaded && LuaTables.Num() > 0)
	{
		return true;
	}
	if (!bLoaded)
	{
		OutError = GameTestLuaModules::NotLoadedMessage(InWorld, Module);
		OutCode = TEXT("lua_class_missing");
		return false;
	}

	TArray<FGameTestLuaObject> Objects;
	if (!GameTestLuaObjects::List(InWorld, FString(), Objects, OutError))
	{
		OutCode = TEXT("lua_class_missing");
		return false;
	}
	// 同一个模块的对象往往很多：每个模块的链只问一次
	TMap<FString, bool> ModuleHits;
	ModuleHits.Add(Module, true);
	for (const FGameTestLuaObject& Object : Objects)
	{
		if (Object.Module.IsEmpty())
		{
			continue;
		}
		const bool* Known = ModuleHits.Find(Object.Module);
		bool bHit = Known != nullptr && *Known;
		if (Known == nullptr)
		{
			TArray<FString> Chain;
			bool bChainLoaded = false;
			FString ChainError;
			bHit = GameTestLuaObjects::ModuleChain(InWorld, Object.Module, Chain, bChainLoaded, ChainError) && Chain.Contains(Module);
			ModuleHits.Add(Object.Module, bHit);
		}
		if (bHit)
		{
			LuaPaths.Add(Object.Path);
		}
	}
	if (LuaPaths.Num() == 0 && LuaTables.Num() == 0)
	{
		LuaEmptyWhy = EmptyWhy(Module, Scan, TableError);
	}
	return true;
}

FString FGameTestClassFilter::EmptyWhy(const FString& InModule, const FGameTestLuaScan& InScan, const FString& InTableError)
{
	// 模块加载了但一个实例都没有：多半是框架自己 new 的类（元表不在 package.loaded、也没配类名字段），说清楚原因和两条出路
	FString Why = FString::Printf(TEXT("模块 %s 已加载，但没找到它的实例：UnLua 绑的对象里没有"), *InModule);
	if (!InTableError.IsEmpty())
	{
		Why += FString::Printf(TEXT("，找纯 Lua 实例出错（%s）"), *InTableError);
	}
	else if (!InScan.bSupported)
	{
		Why += TEXT("，UELink 太旧不会找纯 Lua 实例（2.20 起才有）");
	}
	else
	{
		Why += FString::Printf(TEXT("，走堆找纯 Lua 实例也没有（看了 %d 项%s）"), InScan.Visited, InScan.bTruncated ? TEXT("，到上限截断了") : TEXT(""));
	}
	Why += TEXT("。框架自己 new 的对象如果元表不在 package.loaded 就认不出：在 UE 插件「权限与设置 → Lua」配类名字段（如 SubModulePath），")
		TEXT("或者不按类找、直接按路径取：{\"lua\": \"@luaG.模块管理器:GetSubModule('名字')\"}");
	return Why;
}

bool FGameTestClassFilter::Matches(const UObject* InObject) const
{
	if (InObject == nullptr)
	{
		return false;
	}
	if (IsLua())
	{
		if (const UGameTestLuaTable* Table = Cast<UGameTestLuaTable>(InObject))
		{
			return LuaRefs.Contains(Table->Info.Ref);
		}
		return LuaPaths.Contains(InObject->GetPathName());
	}
	return GameTestObjectRoots::ClassMatches(InObject->GetClass(), Class);
}
