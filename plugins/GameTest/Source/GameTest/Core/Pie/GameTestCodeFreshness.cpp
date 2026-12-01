// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Pie/GameTestCodeFreshness.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestRunConfig.h"
#include "Core/Pie/GameTestPie.h"
#include "GameTestCompat.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/Paths.h"

namespace GameTestCodeFreshnessImpl
{
	/** 这次 run 开始时源码比产物新的说明；空 = 不旧（或没配）。只在游戏线程读写。 */
	FString GRunStaleWhat;

	/** 源码比产物新多少才算没编译（秒）：同一次编译里源码、产物的时间可能差一两秒。 */
	constexpr double StaleToleranceSeconds = 2.0;

	/** 读一个目录数组字段：每项是非空字符串、相对项目根、不带 `..`。 */
	bool ReadDirs(const FJsonObject& InJson, const TCHAR* InField, TArray<FString>& OutDirs, FString& OutError)
	{
		OutDirs.Reset();
		if (!InJson.HasField(InField))
		{
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* Items = GameTestJson::TryGetArray(InJson, InField);
		if (Items == nullptr)
		{
			OutError = FString::Printf(TEXT("%s 要写目录数组（相对项目根，如 [\"Content/ScriptBytecode\"]）"), InField);
			return false;
		}
		if (Items->Num() > GameTestCodeFreshness::MaxDirs)
		{
			OutError = FString::Printf(TEXT("%s 最多写 %d 个目录"), InField, GameTestCodeFreshness::MaxDirs);
			return false;
		}
		for (int32 Index = 0; Index < Items->Num(); ++Index)
		{
			FString Dir;
			if (!(*Items)[Index].IsValid() || !(*Items)[Index]->TryGetString(Dir) || Dir.TrimStartAndEnd().IsEmpty())
			{
				OutError = FString::Printf(TEXT("%s 第 %d 项要写目录（相对项目根的字符串）"), InField, Index + 1);
				return false;
			}
			Dir = Dir.TrimStartAndEnd().Replace(TEXT("\\"), TEXT("/"));
			if (Dir.Contains(TEXT("..")) || FPaths::IsDrive(Dir) || Dir.StartsWith(TEXT("/")) || Dir.Contains(TEXT(":")))
			{
				OutError = FString::Printf(TEXT("%s 第 %d 项 %s 要写相对项目根的目录（不带 ..、不写盘符）"), InField, Index + 1, *Dir);
				return false;
			}
			OutDirs.Add(Dir);
		}
		return true;
	}

	void WriteDirs(const TCHAR* InField, const TArray<FString>& InDirs, FJsonObject& OutJson)
	{
		if (InDirs.Num() == 0)
		{
			return;
		}
		TArray<TSharedPtr<FJsonValue>> Items;
		for (const FString& Dir : InDirs)
		{
			Items.Add(MakeShared<FJsonValueString>(Dir));
		}
		OutJson.SetArrayField(InField, Items);
	}

	/** 扫目录时记下最新的文件；超过上限就停（返回 false 让平台层不再往下走）。 */
	class FNewestVisitor final : public IPlatformFile::FDirectoryStatVisitor
	{
	public:
		explicit FNewestVisitor(FGameTestNewestFile& InOutResult) : Result(InOutResult) {}

		virtual bool Visit(const TCHAR* InFilenameOrDirectory, const FFileStatData& InStatData) override
		{
			if (InStatData.bIsDirectory)
			{
				return true;
			}
			if (Result.Files >= GameTestCodeFreshness::MaxScanFiles)
			{
				Result.bTruncated = true;
				return false;
			}
			++Result.Files;
			if (InStatData.ModificationTime > Result.AtUtc)
			{
				Result.AtUtc = InStatData.ModificationTime;
				Result.File = InFilenameOrDirectory;
			}
			return true;
		}

	private:
		FGameTestNewestFile& Result;
	};

	FString ToProjectRelative(const FString& InAbsolute)
	{
		FString Relative = InAbsolute;
		const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
		if (!FPaths::MakePathRelativeTo(Relative, *Root) || Relative.StartsWith(TEXT("..")))
		{
			Relative = InAbsolute;
		}
		return Relative.Replace(TEXT("\\"), TEXT("/"));
	}

	FString Clock(const FDateTime& InUtc)
	{
		return InUtc.ToString(TEXT("%H:%M:%S"));
	}
}

bool GameTestCodeFreshness::ParseConfig(const FJsonObject& InJson, TArray<FString>& OutCodeDirs, TArray<FString>& OutSourceDirs, FString& OutError)
{
	if (!GameTestCodeFreshnessImpl::ReadDirs(InJson, TEXT("codeDirs"), OutCodeDirs, OutError)
		|| !GameTestCodeFreshnessImpl::ReadDirs(InJson, TEXT("sourceDirs"), OutSourceDirs, OutError))
	{
		return false;
	}
	if (OutSourceDirs.Num() > 0 && OutCodeDirs.Num() == 0)
	{
		OutError = TEXT("写了 sourceDirs 就要写 codeDirs：源码新不新是和游戏读的产物（如 Content/ScriptBytecode）比的");
		return false;
	}
	return true;
}

void GameTestCodeFreshness::WriteConfig(const TArray<FString>& InCodeDirs, const TArray<FString>& InSourceDirs, FJsonObject& OutJson)
{
	GameTestCodeFreshnessImpl::WriteDirs(TEXT("codeDirs"), InCodeDirs, OutJson);
	GameTestCodeFreshnessImpl::WriteDirs(TEXT("sourceDirs"), InSourceDirs, OutJson);
}

FGameTestNewestFile GameTestCodeFreshness::ScanNewest(const TArray<FString>& InProjectRelativeDirs)
{
	FGameTestNewestFile Result;
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	GameTestCodeFreshnessImpl::FNewestVisitor Visitor(Result);
	for (const FString& Dir : InProjectRelativeDirs)
	{
		const FString Absolute = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), Dir));
		if (!PlatformFile.DirectoryExists(*Absolute))
		{
			continue;
		}
		PlatformFile.IterateDirectoryStatRecursively(*Absolute, Visitor);
		if (Result.bTruncated)
		{
			break;
		}
	}
	if (!Result.File.IsEmpty())
	{
		Result.File = GameTestCodeFreshnessImpl::ToProjectRelative(Result.File);
	}
	return Result;
}

bool GameTestCodeFreshness::AreCodeDirsNewerThanPie(FString& OutWhat)
{
	OutWhat.Reset();
	FDateTime PieStarted;
	if (!GameTestPieState::GetPieStartedAt(PieStarted))
	{
		return false;
	}
	FGameTestRunConfig Config;
	FString ConfigError;
	if (!GameTestRunConfig::Load(Config, ConfigError) || Config.CodeDirs.Num() == 0)
	{
		return false;
	}
	const FGameTestNewestFile Newest = ScanNewest(Config.CodeDirs);
	if (Newest.AtUtc.GetTicks() <= 0 || Newest.AtUtc <= PieStarted)
	{
		return false;
	}
	OutWhat = FString::Printf(TEXT("%s %s（UTC）比这次 PIE（%s）新"), *Newest.File,
		*GameTestCodeFreshnessImpl::Clock(Newest.AtUtc), *GameTestCodeFreshnessImpl::Clock(PieStarted));
	return true;
}

bool GameTestCodeFreshness::CheckAtRunStart(const TArray<FString>& InCodeDirs, const TArray<FString>& InSourceDirs, FString& OutWhat)
{
	OutWhat.Reset();
	GameTestCodeFreshnessImpl::GRunStaleWhat.Reset();
	if (InCodeDirs.Num() == 0 || InSourceDirs.Num() == 0)
	{
		return false;
	}
	const FGameTestNewestFile Source = ScanNewest(InSourceDirs);
	const FGameTestNewestFile Code = ScanNewest(InCodeDirs);
	if (Source.AtUtc.GetTicks() <= 0)
	{
		return false;
	}
	// 产物目录是空的（还没编译过）也算旧：游戏读不到新代码
	const double Behind = Code.AtUtc.GetTicks() > 0 ? (Source.AtUtc - Code.AtUtc).GetTotalSeconds() : TNumericLimits<double>::Max();
	if (Behind <= GameTestCodeFreshnessImpl::StaleToleranceSeconds)
	{
		return false;
	}
	OutWhat = Code.AtUtc.GetTicks() > 0
		? FString::Printf(TEXT("源码 %s 改于 %s（UTC），比产物（%s，%s）新 %d 秒：游戏跑的可能还是旧代码，先编译 Lua"),
			*Source.File, *GameTestCodeFreshnessImpl::Clock(Source.AtUtc), *Code.File, *GameTestCodeFreshnessImpl::Clock(Code.AtUtc), static_cast<int32>(FMath::RoundToDouble(Behind)))
		: FString::Printf(TEXT("源码 %s 改于 %s（UTC），codeDirs 里还没有产物：先编译 Lua"), *Source.File, *GameTestCodeFreshnessImpl::Clock(Source.AtUtc));
	GameTestCodeFreshnessImpl::GRunStaleWhat = OutWhat;
	return true;
}

bool GameTestCodeFreshness::GetRunStale(FString& OutWhat)
{
	OutWhat = GameTestCodeFreshnessImpl::GRunStaleWhat;
	return !OutWhat.IsEmpty();
}

void GameTestCodeFreshness::ClearRunStale()
{
	GameTestCodeFreshnessImpl::GRunStaleWhat.Reset();
}
