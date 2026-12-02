// Copyright Epic Games, Inc. All Rights Reserved.

#include "Editor/GameTestEditorMap.h"

#include "AgentPanelBridge.h"

#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Engine/World.h"
#endif

namespace GameTestEditorMapDetail
{
	/** 包名对应的是不是一张存在的地图；不是时写 OutError。 */
	bool IsMapPackage(const FString& InPackage, FString& OutError)
	{
		FString File;
		if (!FPackageName::IsValidLongPackageName(InPackage) || !FPackageName::DoesPackageExist(InPackage, &File))
		{
			OutError = FString::Printf(TEXT("找不到地图 %s：包名要写成 /Game/... 的形式，或者只写地图名"), *InPackage);
			return false;
		}
		if (!File.EndsWith(FPackageName::GetMapPackageExtension()))
		{
			OutError = FString::Printf(TEXT("%s 不是地图（%s），测试地图要选 .umap"), *InPackage, *FPaths::GetCleanFilename(File));
			return false;
		}
		return true;
	}
}

bool GameTestEditorMap::Resolve(const FString& InMap, FString& OutPackage, FString& OutError)
{
#if WITH_EDITOR
	FString Map = InMap.TrimStartAndEnd();
	Map.ReplaceInline(TEXT("\\"), TEXT("/"));
	if (Map.IsEmpty())
	{
		OutError = TEXT("没写地图：写地图名、包名（/Game/Maps/...）或 .umap 文件路径");
		return false;
	}
	if (Map.EndsWith(FPackageName::GetMapPackageExtension()))
	{
		FString Long;
		Map = FPackageName::TryConvertFilenameToLongPackageName(Map, Long) ? Long : FPaths::GetBaseFilename(Map);
	}
	if (Map.StartsWith(TEXT("/")))
	{
		int32 Dot = INDEX_NONE;
		if (Map.FindChar(TEXT('.'), Dot))
		{
			Map.LeftInline(Dot);
		}
		OutPackage = Map;
		return GameTestEditorMapDetail::IsMapPackage(Map, OutError);
	}

	IAssetRegistry* Registry = IAssetRegistry::Get();
	if (Registry == nullptr)
	{
		OutError = FString::Printf(TEXT("资源注册表还没起来，找不到地图 %s：等编辑器就绪后再跑，或写全包名 /Game/..."), *Map);
		return false;
	}
	TArray<FAssetData> Worlds;
	Registry->GetAssetsByClass(UWorld::StaticClass()->GetClassPathName(), Worlds, false);
	const FString Tail = TEXT("/") + Map;
	TArray<FString> Hits;
	for (const FAssetData& Data : Worlds)
	{
		const FString Pkg = Data.PackageName.ToString();
		if (Pkg.EndsWith(Tail, ESearchCase::IgnoreCase))
		{
			Hits.AddUnique(Pkg);
		}
	}
	if (Hits.Num() == 0)
	{
		OutError = Registry->IsLoadingAssets()
			? FString::Printf(TEXT("资源注册表还在扫描，暂时没找到地图 %s：等编辑器就绪后再跑，或写全包名 /Game/..."), *Map)
			: FString::Printf(TEXT("项目里没有叫 %s 的地图：在脚本设置里重新选测试地图，或写全包名 /Game/..."), *Map);
		return false;
	}
	if (Hits.Num() > 1)
	{
		Hits.Sort();
		TArray<FString> Shown;
		for (int32 Index = 0; Index < Hits.Num() && Index < 10; ++Index)
		{
			Shown.Add(Hits[Index]);
		}
		OutError = FString::Printf(TEXT("有 %d 张地图叫 %s，测试地图要写全包名：%s"), Hits.Num(), *Map, *FString::Join(Shown, TEXT("、")));
		return false;
	}
	OutPackage = Hits[0];
	return GameTestEditorMapDetail::IsMapPackage(OutPackage, OutError);
#else
	(void)InMap;
	(void)OutPackage;
	OutError = TEXT("当前进程没有编辑器，不能在编辑器里找地图");
	return false;
#endif
}

bool GameTestEditorMap::CanOpen()
{
	return FAgentPanelBridge::Get().HasOp(TEXT("editor.map"));
}

bool GameTestEditorMap::BeginOpen(const FString& InMap, bool bInDiscard, TSharedPtr<FJsonObject>& OutResult, FString& OutError)
{
	TSharedPtr<FJsonObject> Args = MakeShared<FJsonObject>();
	Args->SetStringField(TEXT("action"), TEXT("open"));
	Args->SetStringField(TEXT("map"), InMap);
	Args->SetStringField(TEXT("unsaved"), bInDiscard ? TEXT("discard") : TEXT("error"));
	if (!FAgentPanelBridge::Get().CallOp(TEXT("editor.map"), Args, OutResult, OutError))
	{
		return false;
	}
	if (!OutResult.IsValid())
	{
		OutResult = MakeShared<FJsonObject>();
	}
	return true;
}

EGameTestMapOpen GameTestEditorMap::Poll(double& OutMs, FString& OutError)
{
	TSharedPtr<FJsonObject> Args = MakeShared<FJsonObject>();
	Args->SetStringField(TEXT("action"), TEXT("status"));
	TSharedPtr<FJsonObject> Now;
	FString StatusError;
	if (!FAgentPanelBridge::Get().CallOp(TEXT("editor.map"), Args, Now, StatusError))
	{
		OutError = StatusError;
		return EGameTestMapOpen::Failed;
	}
	if (!Now.IsValid())
	{
		return EGameTestMapOpen::Loading;
	}
	const TSharedPtr<FJsonObject>* Last = nullptr;
	if (!Now->TryGetObjectField(TEXT("last"), Last) || Last == nullptr || !Last->IsValid())
	{
		return EGameTestMapOpen::Loading;
	}
	bool bOk = false;
	if (!(*Last)->TryGetBoolField(TEXT("ok"), bOk))
	{
		// 还没加载完
		return EGameTestMapOpen::Loading;
	}
	(*Last)->TryGetNumberField(TEXT("ms"), OutMs);
	if (!bOk)
	{
		FString Package;
		(*Last)->TryGetStringField(TEXT("package"), Package);
		(*Last)->TryGetStringField(TEXT("error"), OutError);
		if (OutError.IsEmpty())
		{
			OutError = FString::Printf(TEXT("没打开 %s"), *Package);
		}
		return EGameTestMapOpen::Failed;
	}
	return EGameTestMapOpen::Done;
}
