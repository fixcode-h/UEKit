// Copyright Epic Games, Inc. All Rights Reserved.

// 深度检查：Lua 函数在不在（2.10.0）。碰杯那次 Lua 接口名写错（GetFunctionalNPCInstance）跑起来才知道，
// 这里在 validate 时就查：表达式里的 @luaMod.<模块>.Fn( / :Fn(，lua 节点代码里 local X = require("m") 之后的 X.Fn( / X:Fn(。
// 只看名字在不在、不执行；游戏没开或模块还没 require 时查不了，不报。

#include "Core/Flow/Deep/GameTestDeepCheck.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Internationalization/Regex.h"
#include "Observe/Lua/GameTestLuaBridge.h"

namespace GameTestDeepLua
{
	struct FLuaCall
	{
		/** 模块里的路径（模块名之后、函数名之前的几段），表达式里模块名和路径分不开，由 Check 按已加载的最长前缀拆。 */
		TArray<FString> Path;
		FString Fn;
		/** lua 节点里 require 出来的模块名（已知时 Path 就是表内路径）。 */
		FString Module;
	};

	void FromExpr(const FString& InText, TArray<FLuaCall>& OutCalls)
	{
		const FRegexPattern Pattern(TEXT("@luaMod\\.([A-Za-z_][A-Za-z0-9_\\.]*)[\\.:]([A-Za-z_][A-Za-z0-9_]*)\\("));
		FRegexMatcher Matcher(Pattern, InText);
		while (Matcher.FindNext())
		{
			FLuaCall& Call = OutCalls.AddDefaulted_GetRef();
			Matcher.GetCaptureGroup(1).ParseIntoArray(Call.Path, TEXT("."));
			Call.Fn = Matcher.GetCaptureGroup(2);
		}
	}

	void FromCode(const FString& InCode, TArray<FLuaCall>& OutCalls)
	{
		TMap<FString, FString> Aliases;
		const FRegexPattern Require(TEXT("local\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*=\\s*require\\s*\\(?\\s*[\"']([^\"']+)[\"']"));
		FRegexMatcher RequireMatcher(Require, InCode);
		while (RequireMatcher.FindNext())
		{
			Aliases.Add(RequireMatcher.GetCaptureGroup(1), RequireMatcher.GetCaptureGroup(2));
		}
		if (Aliases.Num() == 0)
		{
			return;
		}
		const FRegexPattern Use(TEXT("([A-Za-z_][A-Za-z0-9_]*)[\\.:]([A-Za-z_][A-Za-z0-9_]*)\\s*\\("));
		FRegexMatcher UseMatcher(Use, InCode);
		while (UseMatcher.FindNext())
		{
			if (const FString* Module = Aliases.Find(UseMatcher.GetCaptureGroup(1)))
			{
				FLuaCall& Call = OutCalls.AddDefaulted_GetRef();
				Call.Module = *Module;
				Call.Fn = UseMatcher.GetCaptureGroup(2);
			}
		}
	}

	/** 表里像这个名字的函数（大小写不同、包含关系），最多 3 个。 */
	FString Suggest(const FGameTestLuaValue& InTable, const FString& InFn)
	{
		TArray<FString> Near;
		for (const TSharedPtr<FJsonValue>& Field : InTable.Fields)
		{
			const TSharedPtr<FJsonObject> Item = Field.IsValid() ? Field->AsObject() : nullptr;
			FString Key;
			FString Type;
			if (!Item.IsValid() || !Item->TryGetStringField(TEXT("k"), Key) || !Item->TryGetStringField(TEXT("t"), Type) || Type != TEXT("function"))
			{
				continue;
			}
			if (Key.Contains(InFn, ESearchCase::IgnoreCase) || InFn.Contains(Key, ESearchCase::IgnoreCase) || Key.Left(6).Equals(InFn.Left(6), ESearchCase::IgnoreCase))
			{
				Near.Add(Key);
			}
			if (Near.Num() >= 3)
			{
				break;
			}
		}
		return Near.Num() > 0 ? FString::Printf(TEXT("，是不是 %s"), *FString::Join(Near, TEXT(" / "))) : FString();
	}

	TArray<TSharedPtr<FJsonValue>> Keys(const FString& InModule, const TArray<FString>& InPath)
	{
		TArray<TSharedPtr<FJsonValue>> Out = { MakeShared<FJsonValueString>(TEXT("package")), MakeShared<FJsonValueString>(TEXT("loaded")), MakeShared<FJsonValueString>(InModule) };
		for (const FString& Part : InPath)
		{
			Out.Add(MakeShared<FJsonValueString>(Part));
		}
		return Out;
	}

	void Check(const FLuaCall& InCall, FGameTestDeepEnv& InEnv)
	{
		UWorld* World = InEnv.Context.World;
		FString Module = InCall.Module;
		TArray<FString> Path = InCall.Path;
		if (Module.IsEmpty())
		{
			// 表达式：模块名本身带点，按已加载的最长前缀拆（和取值来源 @luaMod 同一个办法）
			for (int32 Take = Path.Num(); Take >= 1 && Module.IsEmpty(); --Take)
			{
				const FString Candidate = FString::Join(TArrayView<const FString>(Path.GetData(), Take), TEXT("."));
				bool bLoaded = false;
				FString Error;
				FString Key;
				if (GameTestLuaBridge::IsModuleLoaded(World, Candidate, bLoaded, Error, &Key) && bLoaded)
				{
					Module = Key;
					Path.RemoveAt(0, Take);
				}
			}
		}
		else
		{
			bool bLoaded = false;
			FString Error;
			FString Key;
			if (!GameTestLuaBridge::IsModuleLoaded(World, Module, bLoaded, Error, &Key) || !bLoaded)
			{
				Module.Reset();
			}
			else
			{
				Module = Key;
			}
		}
		if (Module.IsEmpty())
		{
			return;
		}
		++InEnv.Stats.Functions;
		FGameTestLuaValue Table;
		FString Error;
		if (!GameTestLuaBridge::Read(World, nullptr, Keys(Module, Path), Table, Error, /*bInFunctions=*/true))
		{
			InEnv.Sink.Error(TEXT("lua_fn_missing"), FString::Printf(TEXT("Lua 模块 %s 里取不到 %s：%s"), *Module, *FString::Join(Path, TEXT(".")), *Error));
			return;
		}
		TArray<FString> FnPath = Path;
		FnPath.Add(InCall.Fn);
		FGameTestLuaValue Fn;
		if (!GameTestLuaBridge::Read(World, nullptr, Keys(Module, FnPath), Fn, Error) || Fn.Type() != TEXT("function"))
		{
			InEnv.Sink.Error(TEXT("lua_fn_missing"), FString::Printf(TEXT("Lua 模块 %s 里没有函数 %s%s"), *Module, *FString::Join(FnPath, TEXT(".")), *Suggest(Table, InCall.Fn)));
		}
	}

	class FLuaCallCheck final : public IGameTestDeepCheck
	{
	public:
		virtual FName GetKey() const override { return TEXT("lua"); }

		virtual void CheckObject(const FJsonObject& InJson, FGameTestDeepEnv& InEnv) const override
		{
			if (!InEnv.bGameRunning || !GameTestLuaBridge::IsAvailable())
			{
				return;
			}
			TArray<FLuaCall> Calls;
			FString Action;
			InJson.TryGetStringField(TEXT("action"), Action);
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : InJson.Values)
			{
				FString Text;
				if (!Pair.Value.IsValid() || !Pair.Value->TryGetString(Text))
				{
					continue;
				}
				if (Action == TEXT("lua") && Pair.Key == TEXT("code"))
				{
					FromCode(Text, Calls);
				}
				else if (Text.Contains(TEXT("@luaMod.")))
				{
					FromExpr(Text, Calls);
				}
			}
			for (const FLuaCall& Call : Calls)
			{
				Check(Call, InEnv);
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterDeepCheckLua()
	{
		GameTestDeepChecks::Get().Register(MakeShared<GameTestDeepLua::FLuaCallCheck>());
	}
}
