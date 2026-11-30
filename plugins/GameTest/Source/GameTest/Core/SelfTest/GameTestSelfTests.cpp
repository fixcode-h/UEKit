// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/SelfTest/GameTestSelfTests.h"

#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"

namespace GameTestSelfTests
{
	const TCHAR* Prefix()
	{
		return TEXT("@selftest/");
	}

	FString Dir()
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("GameTest"));
		if (!Plugin.IsValid())
		{
			return FString();
		}
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(Plugin->GetBaseDir(), TEXT("SelfTest")));
	}

	bool Resolve(const FString& InPath, FString& OutAbsolutePath)
	{
		const FString Normalized = InPath.Replace(TEXT("\\"), TEXT("/"));
		if (!Normalized.StartsWith(Prefix()))
		{
			return false;
		}
		const FString Rest = Normalized.Mid(FCString::Strlen(Prefix()));
		// 只认插件目录里的文件：不许用 .. 跳出去读别处
		if (Rest.IsEmpty() || Rest.Contains(TEXT("..")))
		{
			OutAbsolutePath.Reset();
			return true;
		}
		const FString Root = Dir();
		OutAbsolutePath = Root.IsEmpty() ? FString() : FPaths::Combine(Root, Rest);
		return true;
	}

	TArray<FString> List()
	{
		TArray<FString> Out;
		const FString Root = Dir();
		if (Root.IsEmpty())
		{
			return Out;
		}
		TArray<FString> Files;
		IFileManager::Get().FindFiles(Files, *FPaths::Combine(Root, TEXT("*.json")), /*Files=*/true, /*Directories=*/false);
		Files.Sort();
		for (const FString& File : Files)
		{
			Out.Add(FString(Prefix()) + File);
		}
		return Out;
	}
}
