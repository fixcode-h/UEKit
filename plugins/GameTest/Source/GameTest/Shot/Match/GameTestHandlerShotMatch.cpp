// Copyright Epic Games, Inc. All Rights Reserved.

// shot.match（2.13.0，设计稿 M2）：截游戏视口（或一个控件），和本机基线比，差异超过容差就失败。

#include "Core/GameTestAction.h"
#include "Core/GameTestClock.h"
#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestJson.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Observe/GameTestWidgetNode.h"
#include "Shot/GameTestShot.h"
#include "Shot/Match/GameTestBaseline.h"
#include "Shot/Match/GameTestImageDiff.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "Misc/Paths.h"

namespace GameTestShotMatchImpl
{
	/** 没写 tolerance 时的差异比例上限、没写 waitMs 时最多等多久对上（界面动画收尾）。 */
	constexpr double GShotMatchDefaultTolerance = 0.02;
	constexpr int32 GShotMatchDefaultWaitMs = 1000;
	constexpr int32 GShotMatchMaxWaitMs = 30000;
	/** 重试间隔：截图要重绘一遍窗口，不每帧截。 */
	constexpr double GShotMatchRetrySeconds = 0.25;

	/** 一次比的结果。bHard = 再等也没用（参数错、没有游戏、尺寸不一样），直接失败。 */
	struct FAttempt
	{
		bool bPassed = false;
		bool bHard = false;
		bool bCreated = false;
		FString Message;
		TArray<FColor> Current;
		FIntPoint Size = FIntPoint::ZeroValue;
		FString BaselinePath;
		TArray<FColor> Baseline;
		FGameTestImageDiffResult Diff;
		bool bCompared = false;
		TArray<FString> IgnoreMissing;
	};

	struct FOptions
	{
		FString Name;
		double Tolerance = GShotMatchDefaultTolerance;
		bool bUpdate = false;
		TArray<TSharedPtr<FJsonValue>> Ignore;
	};

	FString Percent(double InRatio)
	{
		return FString::Printf(TEXT("%.1f%%"), InRatio * 100.0);
	}

	TSharedRef<FJsonValueArray> RectJson(const FIntRect& InRect)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		Values.Add(MakeShared<FJsonValueNumber>(InRect.Min.X));
		Values.Add(MakeShared<FJsonValueNumber>(InRect.Min.Y));
		Values.Add(MakeShared<FJsonValueNumber>(InRect.Width()));
		Values.Add(MakeShared<FJsonValueNumber>(InRect.Height()));
		return MakeShared<FJsonValueArray>(Values);
	}

	/** 控件快照的位置 → 截图里的像素矩形。 */
	FIntRect NodeRect(const FGameTestWidgetNode& InNode, const FVector2D& InOrigin, float InScale)
	{
		const FVector2D Min = (InNode.Position - InOrigin) * InScale;
		const FVector2D Max = (InNode.Position + InNode.Size - InOrigin) * InScale;
		return FIntRect(FMath::FloorToInt32(Min.X), FMath::FloorToInt32(Min.Y), FMath::CeilToInt32(Max.X), FMath::CeilToInt32(Max.Y));
	}

	/** ignore 的一项：{rect: [x, y, w, h]}（比较区域里的像素）或对象引用（控件所在的矩形）。 */
	void ResolveIgnore(FGameTestStepContext& InContext, const TSharedPtr<FJsonValue>& InItem, const FVector2D& InOrigin, float InScale, const FIntPoint& InCropMin, TArray<FIntRect>& OutRects, TArray<FString>& OutMissing)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!InItem.IsValid() || !InItem->TryGetObject(Object) || Object == nullptr || !Object->IsValid())
		{
			return;
		}
		const TArray<TSharedPtr<FJsonValue>>* Rect = nullptr;
		if ((*Object)->TryGetArrayField(TEXT("rect"), Rect) && Rect != nullptr && Rect->Num() == 4)
		{
			int32 Numbers[4] = { 0, 0, 0, 0 };
			for (int32 Index = 0; Index < 4; ++Index)
			{
				double Number = 0.0;
				if ((*Rect)[Index].IsValid() && (*Rect)[Index]->TryGetNumber(Number))
				{
					Numbers[Index] = FMath::RoundToInt32(Number);
				}
			}
			OutRects.Add(FIntRect(Numbers[0], Numbers[1], Numbers[0] + Numbers[2], Numbers[1] + Numbers[3]));
			return;
		}
		// 对象引用：借 TargetText 把它转成和 target 同一种内部写法，再走同一个解析
		const TSharedRef<FJsonObject> Holder = MakeShared<FJsonObject>();
		Holder->SetField(TEXT("target"), InItem);
		FString Target;
		FString Error;
		TSharedPtr<FGameTestWidgetNode> Node;
		if (!GameTestHandlers::TargetText(*Holder, TEXT("target"), Target, Error) || Target.IsEmpty()
			|| !GameTestHandlers::TryResolveTarget(Target, InContext.Handles, Node, Error) || !Node.IsValid() || !Node->bHasGeometry)
		{
			OutMissing.Add(Target.IsEmpty() ? GameTestJson::ToCompactString(*Object) : GameTestHandlers::DescribeTarget(Target));
			return;
		}
		const FIntRect Full = NodeRect(*Node, InOrigin, InScale);
		OutRects.Add(FIntRect(Full.Min - InCropMin, Full.Max - InCropMin));
	}

	/** 截一张、和基线比一次。 */
	void Attempt(FGameTestStepContext& InContext, const FOptions& InOptions, FAttempt& OutAttempt)
	{
		OutAttempt = FAttempt();
		TArray<FColor> Pixels;
		FIntPoint ShotSize = FIntPoint::ZeroValue;
		FVector2D Origin = FVector2D::ZeroVector;
		float Scale = 1.0f;
		if (!GameTestShot::CapturePixels(InContext.World, Pixels, ShotSize, Origin, Scale, OutAttempt.Message))
		{
			OutAttempt.bHard = InContext.World == nullptr;
			return;
		}

		// 比哪里：给 target 就裁出那个控件，否则整个游戏视口
		FIntRect Crop(0, 0, ShotSize.X, ShotSize.Y);
		if (!InContext.Step->Target.IsEmpty())
		{
			TSharedPtr<FGameTestWidgetNode> Node;
			FString Error;
			if (!GameTestHandlers::TryResolveStepTarget(InContext, Node, Error) || !Node.IsValid())
			{
				OutAttempt.Message = Error;
				return;
			}
			if (!Node->bHasGeometry || Node->Size.X < 1.0 || Node->Size.Y < 1.0)
			{
				OutAttempt.Message = TEXT("控件还没有大小（没显示出来或还在布局），截不出来");
				return;
			}
			Crop = NodeRect(*Node, Origin, Scale);
		}
		if (!GameTestImageDiff::Crop(Pixels, ShotSize, Crop, OutAttempt.Current, OutAttempt.Size))
		{
			OutAttempt.Message = TEXT("控件不在游戏视口里，截不出来");
			return;
		}

		// 基线按整个视口的分辨率和界面语言分文件：换分辨率、换语言各用各的；控件自己变了大小才算「不一样」
		const FString Script = InContext.Flow != nullptr ? InContext.Flow->GetScope().Script : FString();
		OutAttempt.BaselinePath = GameTestBaseline::MakePath(Script, InOptions.Name, ShotSize, GameTestBaseline::CurrentLanguage());

		if (InOptions.bUpdate || !FPaths::FileExists(OutAttempt.BaselinePath))
		{
			FString Error;
			if (!GameTestBaseline::SavePng(OutAttempt.BaselinePath, OutAttempt.Current, OutAttempt.Size, Error))
			{
				OutAttempt.Message = Error;
				OutAttempt.bHard = true;
				return;
			}
			OutAttempt.bCreated = true;
			OutAttempt.bPassed = true;
			OutAttempt.Message = InOptions.bUpdate ? FString::Printf(TEXT("update=true：这次的画面存成了新基线 %s"), *GameTestShot::ToProjectRelative(OutAttempt.BaselinePath))
				: FString::Printf(TEXT("还没有基线，这次的画面存成了基线（不算失败，下次开始比）：%s"), *GameTestShot::ToProjectRelative(OutAttempt.BaselinePath));
			return;
		}

		FIntPoint BaselineSize = FIntPoint::ZeroValue;
		FString Error;
		if (!GameTestBaseline::LoadPng(OutAttempt.BaselinePath, OutAttempt.Baseline, BaselineSize, Error))
		{
			OutAttempt.Message = Error;
			OutAttempt.bHard = true;
			return;
		}
		if (BaselineSize != OutAttempt.Size)
		{
			OutAttempt.Message = FString::Printf(TEXT("比的区域大小变了：这次 %dx%d，基线 %dx%d（控件大小变了就是界面变了；确认是新样子就在面板里设为基线，或这一步加 update: true 跑一次）"),
				OutAttempt.Size.X, OutAttempt.Size.Y, BaselineSize.X, BaselineSize.Y);
			return;
		}

		FGameTestImageDiffOptions DiffOptions;
		for (const TSharedPtr<FJsonValue>& Item : InOptions.Ignore)
		{
			ResolveIgnore(InContext, Item, Origin, Scale, Crop.Min, DiffOptions.Ignore, OutAttempt.IgnoreMissing);
		}
		if (!GameTestImageDiff::Compare(OutAttempt.Current, OutAttempt.Baseline, OutAttempt.Size, DiffOptions, OutAttempt.Diff, Error))
		{
			OutAttempt.Message = Error;
			OutAttempt.bHard = true;
			return;
		}
		OutAttempt.bCompared = true;
		OutAttempt.bPassed = OutAttempt.Diff.Ratio <= InOptions.Tolerance;
		if (OutAttempt.bPassed)
		{
			OutAttempt.Message = FString::Printf(TEXT("和基线一致（差异 %s ≤ %s）"), *Percent(OutAttempt.Diff.Ratio), *Percent(InOptions.Tolerance));
			return;
		}
		const FIntRect Largest = OutAttempt.Diff.Regions.Num() > 0 ? OutAttempt.Diff.Regions[0] : FIntRect();
		OutAttempt.Message = FString::Printf(TEXT("和基线不一样：差异 %s > %s，%d 处（最大一处在 x=%d y=%d，%dx%d）；看差异图，确认是新样子就在面板里设为基线"),
			*Percent(OutAttempt.Diff.Ratio), *Percent(InOptions.Tolerance), OutAttempt.Diff.Regions.Num(), Largest.Min.X, Largest.Min.Y, Largest.Width(), Largest.Height());
	}

	/** 最后一次的结果落盘（这次的画面、差异图、基线副本）并写进 payload 和基线旁的日志。 */
	void Finish(FGameTestStepContext& InContext, const FOptions& InOptions, const FAttempt& InAttempt)
	{
		FJsonObject& Payload = *InContext.Payload;
		Payload.SetStringField(TEXT("baselineName"), InOptions.Name);
		Payload.SetNumberField(TEXT("tolerance"), InOptions.Tolerance);
		Payload.SetStringField(TEXT("lang"), GameTestBaseline::CurrentLanguage());
		if (InAttempt.BaselinePath.IsEmpty() || InAttempt.Current.Num() == 0)
		{
			return;
		}
		Payload.SetStringField(TEXT("baseline"), GameTestShot::ToProjectRelative(InAttempt.BaselinePath));
		TArray<TSharedPtr<FJsonValue>> Size;
		Size.Add(MakeShared<FJsonValueNumber>(InAttempt.Size.X));
		Size.Add(MakeShared<FJsonValueNumber>(InAttempt.Size.Y));
		Payload.SetArrayField(TEXT("size"), Size);

		const FString Prefix = FPaths::Combine(InContext.OutputDir, FString::Printf(TEXT("%02d-%s"), InContext.Step->Index, *FPaths::MakeValidFileName(InOptions.Name, TEXT('_'))));
		FString Error;
		const FString CurrentPath = Prefix + TEXT("-current.png");
		if (GameTestBaseline::SavePng(CurrentPath, InAttempt.Current, InAttempt.Size, Error))
		{
			Payload.SetStringField(TEXT("current"), GameTestShot::ToProjectRelative(CurrentPath));
		}
		if (InAttempt.bCreated)
		{
			Payload.SetBoolField(InOptions.bUpdate ? TEXT("updated") : TEXT("created"), true);
			if (!InOptions.bUpdate)
			{
				Payload.SetStringField(TEXT("warning"), TEXT("没有基线，这次存成了基线"));
			}
		}
		if (InAttempt.bCompared)
		{
			Payload.SetNumberField(TEXT("ratio"), FMath::RoundToDouble(InAttempt.Diff.Ratio * 10000.0) / 10000.0);
			Payload.SetNumberField(TEXT("blocks"), InAttempt.Diff.Blocks);
			Payload.SetNumberField(TEXT("diffBlocks"), InAttempt.Diff.DiffBlocks);
			TArray<TSharedPtr<FJsonValue>> Regions;
			for (const FIntRect& Region : InAttempt.Diff.Regions)
			{
				Regions.Add(RectJson(Region));
			}
			if (Regions.Num() > 0)
			{
				Payload.SetArrayField(TEXT("regions"), Regions);
			}
			// 有差异才存差异图和基线副本：基线之后可能被换掉，报告里要看的是「当时和哪张比的」
			if (InAttempt.Diff.DiffBlocks > 0)
			{
				const FString DiffPath = Prefix + TEXT("-diff.png");
				if (GameTestBaseline::SavePng(DiffPath, InAttempt.Diff.Heatmap, InAttempt.Size, Error))
				{
					Payload.SetStringField(TEXT("diff"), GameTestShot::ToProjectRelative(DiffPath));
				}
				const FString BaselineCopy = Prefix + TEXT("-baseline.png");
				if (GameTestBaseline::SavePng(BaselineCopy, InAttempt.Baseline, InAttempt.Size, Error))
				{
					Payload.SetStringField(TEXT("baselineCopy"), GameTestShot::ToProjectRelative(BaselineCopy));
				}
			}
		}
		if (InAttempt.IgnoreMissing.Num() > 0)
		{
			TArray<TSharedPtr<FJsonValue>> Missing;
			for (const FString& Text : InAttempt.IgnoreMissing)
			{
				Missing.Add(MakeShared<FJsonValueString>(Text));
			}
			Payload.SetArrayField(TEXT("ignoreMissing"), Missing);
		}

		const TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetStringField(TEXT("at"), FDateTime::UtcNow().ToIso8601());
		Entry->SetBoolField(TEXT("ok"), InAttempt.bPassed);
		if (InAttempt.bCreated)
		{
			Entry->SetBoolField(TEXT("created"), true);
		}
		if (InAttempt.bCompared)
		{
			Entry->SetNumberField(TEXT("ratio"), FMath::RoundToDouble(InAttempt.Diff.Ratio * 10000.0) / 10000.0);
		}
		FString CurrentRel;
		if (Payload.TryGetStringField(TEXT("current"), CurrentRel))
		{
			Entry->SetStringField(TEXT("current"), CurrentRel);
		}
		FString DiffRel;
		if (Payload.TryGetStringField(TEXT("diff"), DiffRel))
		{
			Entry->SetStringField(TEXT("diff"), DiffRel);
		}
		GameTestBaseline::AppendLog(InAttempt.BaselinePath, Entry);
	}

	bool ReadOptions(const FJsonObject& InParams, FOptions& OutOptions, FString& OutError)
	{
		if (!GameTestJson::TryGetString(InParams, TEXT("baseline"), OutOptions.Name) || OutOptions.Name.TrimStartAndEnd().IsEmpty())
		{
			OutError = TEXT("shot.match 要写 baseline（基线名，同一份脚本里不重复，如 \"bag-main\"）");
			return false;
		}
		OutOptions.Name.TrimStartAndEndInline();
		if (InParams.HasField(TEXT("tolerance")))
		{
			if (!GameTestJson::TryGetNumber(InParams, TEXT("tolerance"), OutOptions.Tolerance) || OutOptions.Tolerance < 0.0 || OutOptions.Tolerance > 1.0)
			{
				OutError = TEXT("tolerance 是差异块的比例上限，写 0–1 之间的数（默认 0.02 = 2%）");
				return false;
			}
		}
		GameTestJson::TryGetBool(InParams, TEXT("update"), OutOptions.bUpdate);
		if (InParams.HasField(TEXT("ignore")))
		{
			const TArray<TSharedPtr<FJsonValue>>* Ignore = GameTestJson::TryGetArray(InParams, TEXT("ignore"));
			if (Ignore == nullptr)
			{
				OutError = TEXT("ignore 要写数组：每项是对象引用（这个控件所在的地方不比）或 {\"rect\": [x, y, 宽, 高]}（比较区域里的像素）");
				return false;
			}
			OutOptions.Ignore = *Ignore;
		}
		return true;
	}

	EGameTestStepStatus HandleShotMatch(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		const TSharedRef<FOptions> Options = MakeShared<FOptions>();
		FString Error;
		if (!ReadOptions(Params, *Options, Error))
		{
			InContext.Message = Error;
			return GameTestHandlers::StepFailed;
		}
		int32 WaitMs = GShotMatchDefaultWaitMs;
		if (GameTestJson::TryGetInt(Params, TEXT("waitMs"), WaitMs))
		{
			WaitMs = FMath::Clamp(WaitMs, 0, GShotMatchMaxWaitMs);
		}

		const TSharedRef<FAttempt> Last = MakeShared<FAttempt>();
		Attempt(InContext, *Options, *Last);
		if (Last->bPassed || Last->bHard || WaitMs == 0)
		{
			Finish(InContext, *Options, *Last);
			InContext.Message = Last->Message;
			return Last->bPassed ? GameTestHandlers::StepSucceeded : GameTestHandlers::StepFailed;
		}

		// 动画、淡入还没收尾时先不判：隔一会儿再截，waitMs 内对上就算过，到点按最后一次的结果判。
		// 执行器的步骤上下文是临时的，跨帧只能带走值和共享的 payload：每次重试照原样搭一个上下文
		const double Deadline = GameTestClock::Now() + WaitMs / 1000.0;
		const TSharedRef<double> NextTry = MakeShared<double>(GameTestClock::Now() + GShotMatchRetrySeconds);
		const TSharedRef<FGameTestStep> Step = MakeShared<FGameTestStep>(*InContext.Step);
		const TWeakObjectPtr<UWorld> World = InContext.World;
		FGameTestFlowContext* Flow = InContext.Flow;
		TMap<FString, TWeakObjectPtr<UWidget>>* Handles = InContext.Handles;
		const FString OutputDir = InContext.OutputDir;
		const TSharedPtr<FJsonObject> Payload = InContext.Payload;
		InContext.PendingProgress = MakeShared<FString>(Last->Message);
		InContext.PendingFailure = MakeShared<FString>();
		const TSharedPtr<FString> Progress = InContext.PendingProgress;
		const TSharedPtr<FString> Failure = InContext.PendingFailure;
		InContext.PendingPredicate = [Options, Last, Deadline, NextTry, Step, World, Flow, Handles, OutputDir, Payload, Progress, Failure](double InNow)
		{
			const double Now = GameTestClock::Now();
			if (Now < *NextTry)
			{
				return false;
			}
			*NextTry = Now + GShotMatchRetrySeconds;
			FGameTestStepContext Retry;
			Retry.Step = &Step.Get();
			Retry.World = World.Get();
			Retry.Flow = Flow;
			Retry.Handles = Handles;
			Retry.OutputDir = OutputDir;
			Retry.Payload = Payload.IsValid() ? Payload : MakeShared<FJsonObject>();
			Attempt(Retry, *Options, *Last);
			*Progress = Last->Message;
			if (Last->bPassed)
			{
				Finish(Retry, *Options, *Last);
				Retry.Payload->SetStringField(TEXT("result"), Last->Message);
				return true;
			}
			if (Last->bHard || Now >= Deadline)
			{
				Finish(Retry, *Options, *Last);
				*Failure = Last->Message;
				return true;
			}
			return false;
		};
		InContext.Message = FString::Printf(TEXT("等画面和基线对上（最多 %d ms）"), WaitMs);
		return GameTestHandlers::StepPending;
	}
}

namespace GameTestBuiltin
{
	void RegisterActionsShotMatch()
	{
		GameTestActions::Register({ TEXT("shot.match"), TEXT("baseline,tolerance,ignore,waitMs,update"), false, false,
			TEXT("比图断言：截游戏视口（给 target 就只截那个控件）和本机基线比，差异块比例超过 tolerance（默认 0.02）就失败。基线存 Saved/GameTest/baselines/<脚本>/<baseline>@<分辨率>@<语言>.png，不进版本管理；还没有基线时这次的画面存成基线、记警告不算失败，update=true 强制换基线。按 8x8 块比亮度和色差，抗锯齿和压缩噪声不算差异；ignore 是不比的区域（对象引用或 {rect:[x,y,w,h]}）。waitMs（默认 1000）内反复截，对上就过。payload 有 ratio、regions、current / diff / baselineCopy 图"),
			&GameTestShotMatchImpl::HandleShotMatch });
	}
}
