// Copyright Epic Games, Inc. All Rights Reserved.

#include "Shot/Match/GameTestBaseline.h"

#include "Shot/GameTestShot.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace GameTestBaselineImpl
{
	/** 文件名里不能有的字符（含 @：它是名字、尺寸、语言之间的分隔）换成 _。 */
	FString SafePart(const FString& InText)
	{
		FString Out = FPaths::MakeValidFileName(InText.TrimStartAndEnd(), TEXT('_'));
		Out.ReplaceInline(TEXT("@"), TEXT("_"));
		return Out.IsEmpty() ? FString(TEXT("_")) : Out;
	}
}

FString GameTestBaseline::GetRootDir()
{
	return FPaths::Combine(GameTestShot::GetOutputRootDir(), TEXT("baselines"));
}

FString GameTestBaseline::CurrentLanguage()
{
	const FCultureRef Language = FInternationalization::Get().GetCurrentLanguage();
	const FString Name = Language->GetName();
	return Name.IsEmpty() ? FString(TEXT("default")) : Name;
}

FString GameTestBaseline::MakePath(const FString& InScript, const FString& InName, const FIntPoint& InSize, const FString& InLanguage)
{
	// 脚本路径按目录保留（smoke/bag/use-item），每一段单独清理：不让 .. 之类的段把基线写到别处
	FString Script = FPaths::GetBaseFilename(InScript, /*bRemovePath=*/false);
	TArray<FString> Parts;
	Script.ParseIntoArray(Parts, TEXT("/"), /*CullEmpty=*/true);
	FString Dir = GetRootDir();
	if (Parts.Num() == 0)
	{
		Dir = FPaths::Combine(Dir, TEXT("_steps"));
	}
	for (const FString& Part : Parts)
	{
		Dir = FPaths::Combine(Dir, Part == TEXT("..") || Part == TEXT(".") ? FString(TEXT("_")) : GameTestBaselineImpl::SafePart(Part));
	}
	const FString File = FString::Printf(TEXT("%s@%dx%d@%s.png"), *GameTestBaselineImpl::SafePart(InName), InSize.X, InSize.Y, *GameTestBaselineImpl::SafePart(InLanguage));
	return FPaths::Combine(Dir, File);
}

bool GameTestBaseline::LoadPng(const FString& InPath, TArray<FColor>& OutPixels, FIntPoint& OutSize, FString& OutError)
{
	OutPixels.Reset();
	OutSize = FIntPoint::ZeroValue;
	if (!FPaths::FileExists(InPath))
	{
		OutError = FString::Printf(TEXT("没有基线：%s"), *GameTestShot::ToProjectRelative(InPath));
		return false;
	}
	FImage Image;
	if (!FImageUtils::LoadImage(*InPath, Image))
	{
		OutError = FString::Printf(TEXT("基线读不了（不是 PNG 或文件坏了）：%s"), *GameTestShot::ToProjectRelative(InPath));
		return false;
	}
	FImage Converted;
	Image.CopyTo(Converted, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
	const int64 Count = static_cast<int64>(Converted.SizeX) * Converted.SizeY;
	const TArrayView64<FColor> View = Converted.AsBGRA8();
	if (Count <= 0 || View.Num() < Count)
	{
		OutError = FString::Printf(TEXT("基线是空图：%s"), *GameTestShot::ToProjectRelative(InPath));
		return false;
	}
	OutSize = FIntPoint(Converted.SizeX, Converted.SizeY);
	OutPixels.Append(View.GetData(), static_cast<int32>(Count));
	return true;
}

bool GameTestBaseline::SavePng(const FString& InPath, const TArray<FColor>& InPixels, const FIntPoint& InSize, FString& OutError)
{
	if (InSize.X <= 0 || InSize.Y <= 0 || InPixels.Num() < InSize.X * InSize.Y)
	{
		OutError = TEXT("图是空的，没存");
		return false;
	}
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(InPath), /*Tree=*/true);
	const FImageView Image(InPixels.GetData(), InSize.X, InSize.Y);
	if (!FImageUtils::SaveImageByExtension(*InPath, Image))
	{
		OutError = FString::Printf(TEXT("写 PNG 失败：%s"), *GameTestShot::ToProjectRelative(InPath));
		return false;
	}
	return true;
}

void GameTestBaseline::AppendLog(const FString& InBaselinePath, const TSharedRef<FJsonObject>& InEntry)
{
	// 不叫 LogPath：引擎有同名日志类别（EngineLogs.h），会报 C4459
	const FString BaselineLogPath = FPaths::ChangeExtension(InBaselinePath, TEXT("log.jsonl"));
	TArray<FString> Lines;
	FFileHelper::LoadFileToStringArray(Lines, *BaselineLogPath);
	FString Line;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Line);
	if (!FJsonSerializer::Serialize(InEntry, Writer))
	{
		return;
	}
	Lines.Add(Line);
	if (Lines.Num() > MaxLogLines)
	{
		Lines.RemoveAt(0, Lines.Num() - MaxLogLines);
	}
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(BaselineLogPath), /*Tree=*/true);
	FFileHelper::SaveStringArrayToFile(Lines, *BaselineLogPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}
