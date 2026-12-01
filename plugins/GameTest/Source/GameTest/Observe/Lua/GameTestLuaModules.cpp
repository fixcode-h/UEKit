// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Lua/GameTestLuaModules.h"

#include "Observe/Lua/GameTestLuaBridge.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace GameTestLuaModulesLocal
{
	/** package.loaded 一页最多 1000 项（UELink lua.get 的上限）；最多翻 5 页，大项目也够找相近的名字。 */
	constexpr int32 GPageSize = 1000;
	constexpr int32 GMaxPages = 5;

	/** 比较用：小写、斜杠换点、去掉开头的点。 */
	FString Normalize(const FString& InName)
	{
		FString Out = InName.TrimStartAndEnd().ToLower().Replace(TEXT("/"), TEXT("."));
		while (Out.StartsWith(TEXT(".")))
		{
			Out.RightChopInline(1);
		}
		return Out;
	}

	TArray<FString> Segments(const FString& InNormalized)
	{
		TArray<FString> Parts;
		InNormalized.ParseIntoArray(Parts, TEXT("."), true);
		return Parts;
	}

	/** 分数越小越像；返回 INDEX_NONE 表示不沾边（一段都对不上）。 */
	int32 Score(const TArray<FString>& InWanted, const FString& InCandidate)
	{
		const TArray<FString> Have = Segments(Normalize(InCandidate));
		if (Have.Num() == 0 || InWanted.Num() == 0)
		{
			return INDEX_NONE;
		}
		int32 Missing = 0;
		for (const FString& Part : InWanted)
		{
			if (!Have.Contains(Part))
			{
				++Missing;
			}
		}
		const bool bSameLast = Have.Last() == InWanted.Last();
		const bool bLastInside = !bSameLast && (Have.Last().Contains(InWanted.Last()) || InWanted.Last().Contains(Have.Last()));
		if (Missing == InWanted.Num() && !bLastInside)
		{
			return INDEX_NONE;
		}
		return (bSameLast ? 0 : bLastInside ? 50 : 100) + Missing * 10 + FMath::Abs(Have.Num() - InWanted.Num());
	}
}

TArray<FString> GameTestLuaModules::Variants(const FString& InModule)
{
	TArray<FString> Out;
	const FString Text = InModule.TrimStartAndEnd();
	if (Text.IsEmpty())
	{
		return Out;
	}
	Out.Add(Text);
	FString Bare = Text.Replace(TEXT("/"), TEXT("."));
	while (Bare.StartsWith(TEXT(".")))
	{
		Bare.RightChopInline(1);
	}
	const FString Slashed = Bare.Replace(TEXT("."), TEXT("/"));
	Out.AddUnique(Bare);
	Out.AddUnique(TEXT("/") + Slashed);
	Out.AddUnique(Slashed);
	return Out;
}

bool GameTestLuaModules::Resolve(UWorld* InWorld, const FString& InModule, FString& OutKey, bool& bOutLoaded, FString& OutError)
{
	OutKey.Reset();
	bOutLoaded = false;
	for (const FString& Variant : Variants(InModule))
	{
		FGameTestLuaValue Value;
		const TArray<TSharedPtr<FJsonValue>> Keys = {
			MakeShared<FJsonValueString>(TEXT("package")), MakeShared<FJsonValueString>(TEXT("loaded")), MakeShared<FJsonValueString>(Variant) };
		if (!GameTestLuaBridge::Read(InWorld, nullptr, Keys, Value, OutError))
		{
			return false;
		}
		if (!Value.IsNil())
		{
			OutKey = Variant;
			bOutLoaded = true;
			return true;
		}
	}
	return true;
}

TArray<FString> GameTestLuaModules::Similar(UWorld* InWorld, const FString& InModule, int32 InMax)
{
	using namespace GameTestLuaModulesLocal;
	TArray<FString> Out;
	const TArray<FString> Wanted = Segments(Normalize(InModule));
	if (Wanted.Num() == 0 || !GameTestLuaBridge::IsAvailable())
	{
		return Out;
	}
	TArray<TPair<int32, FString>> Scored;
	for (int32 Page = 0; Page < GMaxPages; ++Page)
	{
		FGameTestLuaValue Loaded;
		FString Error;
		const TArray<TSharedPtr<FJsonValue>> Keys = { MakeShared<FJsonValueString>(TEXT("package")), MakeShared<FJsonValueString>(TEXT("loaded")) };
		if (!GameTestLuaBridge::ReadPage(InWorld, Keys, Page * GPageSize, GPageSize, Loaded, Error))
		{
			break;
		}
		for (const TSharedPtr<FJsonValue>& Entry : Loaded.Fields)
		{
			const TSharedPtr<FJsonObject> Field = Entry.IsValid() ? Entry->AsObject() : nullptr;
			FString Key;
			if (Field.IsValid() && Field->TryGetStringField(TEXT("k"), Key))
			{
				const int32 S = Score(Wanted, Key);
				if (S != INDEX_NONE)
				{
					Scored.Add(TPair<int32, FString>(S, Key));
				}
			}
		}
		if (!Loaded.bMore)
		{
			break;
		}
	}
	Scored.StableSort([](const TPair<int32, FString>& A, const TPair<int32, FString>& B) { return A.Key < B.Key; });
	for (int32 Index = 0; Index < Scored.Num() && Out.Num() < InMax; ++Index)
	{
		Out.AddUnique(Scored[Index].Value);
	}
	return Out;
}

FString GameTestLuaModules::NotLoadedMessage(UWorld* InWorld, const FString& InModule)
{
	const TArray<FString> Tried = Variants(InModule);
	FString Message = FString::Printf(TEXT("Lua 模块 %s 没有加载（package.loaded 里没有；试过 %s）"), *InModule, *FString::Join(Tried, TEXT("、")));
	const TArray<FString> Near = Similar(InWorld, InModule);
	if (Near.Num() > 0)
	{
		Message += FString::Printf(TEXT("。已加载的模块里最像的：%s"), *FString::Join(Near, TEXT("、")));
	}
	Message += TEXT("。模块名照 package.loaded 的键写；确实还没 require 就等游戏加载它之后再用（GameTest 读值不主动加载）");
	return Message;
}
