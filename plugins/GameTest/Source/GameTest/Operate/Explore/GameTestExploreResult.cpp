// Copyright Epic Games, Inc. All Rights Reserved.

// explore 的收尾：结果对象（返回要短，完整记录写文件只回路径）、复现步骤、一句话结论。

#include "Operate/Explore/GameTestExploreState.h"

#include "Core/GameTestJson.h"
#include "Shot/GameTestShot.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace
{
	/** 返回里最多列最近几下（完整的在文件里）。 */
	constexpr int32 GExploreTrailInResult = 12;

	/** 复现步骤最多几下：太长的序列不叫复现，后面的截掉并在 note 里说。 */
	constexpr int32 GExploreMaxReproMoves = 40;

	TSharedRef<FJsonObject> ExploreProblemJson(const FGameTestExploreProblem& InProblem)
	{
		const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("kind"), InProblem.Kind);
		Json->SetStringField(TEXT("message"), InProblem.Message);
		Json->SetNumberField(TEXT("atClick"), InProblem.AtClick);
		return Json;
	}

	TSharedRef<FJsonObject> ExploreMoveJson(const FGameTestExploreMove& InMove)
	{
		const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetNumberField(TEXT("n"), InMove.Click);
		if (InMove.bBack)
		{
			Json->SetBoolField(TEXT("back"), true);
		}
		Json->SetStringField(TEXT("label"), InMove.Label);
		if (InMove.Target.IsValid())
		{
			Json->SetObjectField(TEXT("target"), InMove.Target);
		}
		return Json;
	}
}

namespace GameTestExploreResult
{
	TArray<TSharedPtr<FJsonValue>> ToSteps(const TArray<FGameTestExploreMove>& InMoves, const FGameTestExploreOptions& InOptions)
	{
		TArray<TSharedPtr<FJsonValue>> Steps;
		const int32 Count = FMath::Min(InMoves.Num(), GExploreMaxReproMoves);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const FGameTestExploreMove& Move = InMoves[Index];
			const TSharedRef<FJsonObject> Step = MakeShared<FJsonObject>();
			if (Move.bBack)
			{
				Step->SetStringField(TEXT("action"), TEXT("key"));
				Step->SetStringField(TEXT("key"), InOptions.BackKey);
				Step->SetStringField(TEXT("title"), TEXT("按返回键"));
			}
			else if (Move.Target.IsValid())
			{
				Step->SetStringField(TEXT("action"), TEXT("click"));
				Step->SetObjectField(TEXT("target"), Move.Target);
				Step->SetStringField(TEXT("title"), FString::Printf(TEXT("乱点第 %d 下"), Move.Click));
				Step->SetStringField(TEXT("note"), Move.Label);
			}
			else
			{
				// 写不出引用的控件（运行时生成、没名字）：留一步标记，人或 Agent 照说明补
				Step->SetStringField(TEXT("action"), TEXT("mark"));
				Step->SetStringField(TEXT("title"), FString::Printf(TEXT("乱点第 %d 下（写不出引用）"), Move.Click));
				Step->SetStringField(TEXT("text"), FString::Printf(TEXT("这里点了 %s，GameTest 写不出它的引用：在画面上选对象补一个点击"), *Move.Label));
			}
			Steps.Add(MakeShared<FJsonValueObject>(Step));
			if (!Move.bBack && InOptions.IntervalMs > 0)
			{
				const TSharedRef<FJsonObject> Wait = MakeShared<FJsonObject>();
				Wait->SetStringField(TEXT("action"), TEXT("wait"));
				Wait->SetStringField(TEXT("until"), TEXT("seconds"));
				Wait->SetNumberField(TEXT("seconds"), InOptions.IntervalMs / 1000.0);
				Steps.Add(MakeShared<FJsonValueObject>(Wait));
			}
		}
		return Steps;
	}

	FString Summary(const FGameTestExploreState& InState)
	{
		const FString Head = FString::Printf(TEXT("乱点 %d 下（点到 %d 个不同的控件，按了 %d 次返回键，%.1f 秒）"),
			InState.Clicks, InState.ClickCounts.Num(), InState.Backs, InState.ActiveSeconds);
		if (InState.Problems.Num() == 0)
		{
			const TCHAR* Why = InState.EndedBy == TEXT("scopeClosed") ? TEXT("，界面被关掉后结束（要接着点，把关掉它的按钮加进 deny）")
				: InState.EndedBy == TEXT("noCandidates") ? TEXT("，没有能点的控件了")
				: TEXT("");
			return Head + TEXT("，没发现问题") + Why;
		}
		return FString::Printf(TEXT("%s，发现 %d 个问题；第一个（第 %d 下之后）：%s"), *Head, InState.Problems.Num(),
			InState.Problems[0].AtClick, *InState.Problems[0].Message);
	}

	TSharedRef<FJsonObject> Build(const FGameTestExploreState& InState, const FString& InFile)
	{
		const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetNumberField(TEXT("seed"), InState.Options.Seed);
		Json->SetNumberField(TEXT("clicks"), InState.Clicks);
		Json->SetNumberField(TEXT("distinct"), InState.ClickCounts.Num());
		Json->SetNumberField(TEXT("backs"), InState.Backs);
		Json->SetNumberField(TEXT("seconds"), FMath::RoundToDouble(InState.ActiveSeconds * 10.0) / 10.0);
		Json->SetNumberField(TEXT("startCandidates"), InState.BaseCandidates);
		if (InState.Denied > 0)
		{
			Json->SetNumberField(TEXT("denied"), InState.Denied);
		}
		Json->SetStringField(TEXT("endedBy"), InState.EndedBy);

		TArray<TSharedPtr<FJsonValue>> Problems;
		for (const FGameTestExploreProblem& Problem : InState.Problems)
		{
			Problems.Add(MakeShared<FJsonValueObject>(ExploreProblemJson(Problem)));
		}
		Json->SetArrayField(TEXT("problems"), Problems);

		if (InState.Problems.Num() > 0)
		{
			const TSharedRef<FJsonObject> Repro = MakeShared<FJsonObject>();
			Repro->SetNumberField(TEXT("moves"), InState.Repro.Num());
			if (InState.Repro.Num() > GExploreMaxReproMoves)
			{
				Repro->SetStringField(TEXT("note"), FString::Printf(TEXT("复现序列有 %d 下，只写了前 %d 下"), InState.Repro.Num(), GExploreMaxReproMoves));
			}
			Repro->SetArrayField(TEXT("steps"), ToSteps(InState.Repro, InState.Options));
			Json->SetObjectField(TEXT("repro"), Repro);
		}

		TArray<TSharedPtr<FJsonValue>> Trail;
		const int32 From = FMath::Max(0, InState.Moves.Num() - GExploreTrailInResult);
		for (int32 Index = From; Index < InState.Moves.Num(); ++Index)
		{
			Trail.Add(MakeShared<FJsonValueObject>(ExploreMoveJson(InState.Moves[Index])));
		}
		Json->SetArrayField(TEXT("trail"), Trail);

		TArray<TSharedPtr<FJsonValue>> Watches;
		for (const FName Name : GameTestExploreWatches::GetNames())
		{
			Watches.Add(MakeShared<FJsonValueString>(Name.ToString()));
		}
		Json->SetArrayField(TEXT("watches"), Watches);
		if (!InFile.IsEmpty())
		{
			Json->SetStringField(TEXT("file"), InFile);
		}
		return Json;
	}

	FString WriteFull(const FGameTestExploreState& InState, const FString& InOutputDir, const FString& InStepKey)
	{
		if (InOutputDir.IsEmpty())
		{
			return FString();
		}
		const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetNumberField(TEXT("seed"), InState.Options.Seed);
		Json->SetStringField(TEXT("endedBy"), InState.EndedBy);
		TArray<TSharedPtr<FJsonValue>> Moves;
		for (const FGameTestExploreMove& Move : InState.Moves)
		{
			Moves.Add(MakeShared<FJsonValueObject>(ExploreMoveJson(Move)));
		}
		Json->SetArrayField(TEXT("moves"), Moves);
		TArray<TSharedPtr<FJsonValue>> Problems;
		for (const FGameTestExploreProblem& Problem : InState.Problems)
		{
			Problems.Add(MakeShared<FJsonValueObject>(ExploreProblemJson(Problem)));
		}
		Json->SetArrayField(TEXT("problems"), Problems);

		FString SafeKey = InStepKey;
		for (TCHAR& Char : SafeKey)
		{
			if (!FChar::IsAlnum(Char) && Char != TEXT('-') && Char != TEXT('_'))
			{
				Char = TEXT('_');
			}
		}
		const FString Path = FPaths::Combine(InOutputDir, FString::Printf(TEXT("explore-%s.json"), *SafeKey));
		IFileManager::Get().MakeDirectory(*InOutputDir, /*Tree=*/true);
		if (!FFileHelper::SaveStringToFile(GameTestJson::ToPrettyString(Json), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			return FString();
		}
		return GameTestShot::ToProjectRelative(Path);
	}
}
