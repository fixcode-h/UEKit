// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Run/GameTestRunFiles.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace GameTestRunFilesImpl
{
	/** 目录名里的一段：换掉不认的字符、限长。Windows 整条路径默认只能 260 字，下面还有 failures/、截图要放。 */
	FString CleanPart(const FString& InText, int32 InMaxChars)
	{
		const FString Valid = FPaths::MakeValidFileName(InText.TrimStartAndEnd(), TEXT('_')).Left(InMaxChars);
		FString Clean;
		for (const TCHAR Char : Valid)
		{
			// 换行、制表这些控制字符 Windows 也不认，引擎的函数没说会不会换，这里再挡一遍
			Clean.AppendChar(Char < 32 ? TEXT('_') : Char);
		}
		// 截断正好落在一个表情这类双字符中间时去掉前半个：留着的话写进 JSON 会变成问号，按 outputDir 就找不到这个目录
		if (!Clean.IsEmpty() && Clean[Clean.Len() - 1] >= 0xD800 && Clean[Clean.Len() - 1] <= 0xDBFF)
		{
			Clean = Clean.LeftChop(1);
		}
		return Clean;
	}
}

FString GameTestRunFiles::MakeDirName(const FString& InName, const FString& InRow, const FDateTime& InNowUtc, int32 InSequence)
{
	FString Stem = GameTestRunFilesImpl::CleanPart(InName, MaxNameChars);
	if (Stem.IsEmpty())
	{
		Stem = TEXT("run");
	}
	const FString Row = GameTestRunFilesImpl::CleanPart(InRow, MaxRowChars);
	if (!Row.IsEmpty())
	{
		Stem += TEXT("-") + Row;
	}
	return FString::Printf(TEXT("%s-%s-%d"), *Stem, *InNowUtc.ToString(TEXT("%Y%m%d-%H%M%S")), InSequence);
}

FString GameTestRunFiles::MakeDir(const FString& InRoot, const FString& InName, const FString& InRow, const FDateTime& InNowUtc, int32 InSequence)
{
	const FString Base = FPaths::Combine(InRoot, MakeDirName(InName, InRow, InNowUtc, InSequence));
	FString Dir = Base;
	for (int32 Suffix = 2; IFileManager::Get().DirectoryExists(*Dir) && Suffix < 100; ++Suffix)
	{
		Dir = FString::Printf(TEXT("%s-%d"), *Base, Suffix);
	}
	return Dir;
}

bool GameTestRunFiles::WriteReport(const FGameTestReport& InReport, const FString& InDir, FString& OutError)
{
	OutError.Reset();
	if (!IFileManager::Get().MakeDirectory(*InDir, /*Tree=*/true) && !IFileManager::Get().DirectoryExists(*InDir))
	{
		OutError = FString::Printf(TEXT("报告没存下来：产物目录建不出来（%s）。看看磁盘是不是满了、目录是不是只读、路径是不是太长"), *InDir);
		return false;
	}
	const FString Path = FPaths::Combine(InDir, TEXT("report.json"));
	if (!FFileHelper::SaveStringToFile(GameTestJson::ToPrettyString(InReport.ToJson()), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("报告没存下来：文件写不进去（%s）。看看磁盘是不是满了、目录是不是只读、文件是不是被别的程序占着"), *Path);
		return false;
	}
	return true;
}
