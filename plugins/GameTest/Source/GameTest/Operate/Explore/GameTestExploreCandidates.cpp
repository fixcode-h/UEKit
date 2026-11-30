// Copyright Epic Games, Inc. All Rights Reserved.

// explore 的候选：此刻真人能点到的控件（可见、可用、没被挡住），去掉黑名单里的。

#include "Operate/Explore/GameTestExplore.h"

#include "Observe/GameTestHitTest.h"
#include "Observe/GameTestSlate.h"
#include "Observe/Ref/GameTestRefFor.h"
#include "Observe/Ref/GameTestScreenWalk.h"
#include "Operate/GameTestOps.h"

#include "Blueprint/UserWidget.h"
#include "Components/Widget.h"
#include "Engine/World.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/SWidget.h"

namespace
{
	/** 一次最多收这么多个候选：整屏几百个按钮时挑的范围已经够大，再多只是白走命中测试。 */
	constexpr int32 GExploreMaxCandidates = 300;

	/** Slate 链上每一层都可见、可用：父面板 Collapsed 或禁用时子按钮点了也没反应，不算能点。 */
	bool IsExploreReachable(const TSharedPtr<SWidget>& InSlate)
	{
		for (TSharedPtr<SWidget> Current = InSlate; Current.IsValid(); Current = Current->GetParentWidget())
		{
			if (!Current->GetVisibility().IsVisible() || !Current->IsEnabled())
			{
				return false;
			}
		}
		return true;
	}

	bool IsExploreDenied(const FString& InHaystack, const TArray<FString>& InDeny)
	{
		for (const FString& Word : InDeny)
		{
			if (InHaystack.Contains(Word, ESearchCase::IgnoreCase))
			{
				return true;
			}
		}
		return false;
	}

	/** 这一个控件能不能当候选；能的话填 OutCandidate，命中黑名单时 bOutDenied = true。 */
	bool TryMakeExploreCandidate(UWidget& InWidget, const TArray<FString>& InDeny, FGameTestExploreCandidate& OutCandidate, bool& bOutDenied)
	{
		bOutDenied = false;
		FString Ignored;
		if (!GameTestOps::IsClickable(&InWidget, Ignored))
		{
			return false;
		}
		const TSharedPtr<SWidget> Slate = InWidget.GetCachedWidget();
		if (!Slate.IsValid() || !IsExploreReachable(Slate))
		{
			return false;
		}
		const FGeometry& Geometry = Slate->GetCachedGeometry();
		const FVector2D Size = FVector2D(Geometry.GetLocalSize());
		if (Size.X < 1.0 || Size.Y < 1.0)
		{
			return false;
		}

		// 先比黑名单再做命中测试：黑名单便宜，命中测试要查 hittest grid
		const FString Text = GameTestSlate::CollectText(Slate, 60);
		const UUserWidget* Owner = GameTestRefFor::OwnerOf(&InWidget);
		const FString OwnerName = Owner != nullptr ? Owner->GetClass()->GetName() : FString();
		if (IsExploreDenied(InWidget.GetName() + TEXT(" ") + Text + TEXT(" ") + OwnerName, InDeny))
		{
			bOutDenied = true;
			return false;
		}

		// 中心点被别的界面挡住（弹窗下面的按钮）真人点不到，乱点也不点
		GameTestHitTest::FResult Hit;
		FString HitError;
		if (!GameTestHitTest::ProbeSlate(Slate.ToSharedRef(), FVector2D(0.5, 0.5), Hit, HitError) || !Hit.bTargetHit)
		{
			return false;
		}

		OutCandidate.Widget = &InWidget;
		OutCandidate.Screen = FVector2D(Geometry.LocalToAbsolute(Size * 0.5));
		OutCandidate.Label = InWidget.GetName();
		if (!Text.IsEmpty())
		{
			OutCandidate.Label += FString::Printf(TEXT("「%s」"), *Text.Left(30));
		}
		if (!OwnerName.IsEmpty())
		{
			OutCandidate.Label += FString::Printf(TEXT(" · %s"), *OwnerName);
		}
		return true;
	}

	/** 没给 in：这个世界里加进视口的顶层界面（嵌套的、条目里的由 Walk 往下走到）。 */
	void CollectExploreRoots(UWorld& InWorld, TArray<UWidget*>& OutRoots)
	{
		for (TObjectIterator<UUserWidget> It; It; ++It)
		{
			UUserWidget* Widget = *It;
			if (IsValid(Widget) && !Widget->IsTemplate() && Widget->GetWorld() == &InWorld && Widget->IsInViewport())
			{
				OutRoots.Add(Widget);
			}
		}
	}
}

namespace GameTestExploreCandidates
{
	void Collect(UWorld& InWorld, UWidget* InScope, const FGameTestExploreOptions& InOptions, TArray<FGameTestExploreCandidate>& OutCandidates, int32& OutDenied)
	{
		OutCandidates.Reset();
		OutDenied = 0;
		TArray<UWidget*> Roots;
		if (InScope != nullptr)
		{
			Roots.Add(InScope);
		}
		else
		{
			CollectExploreRoots(InWorld, Roots);
		}

		TSet<const UWidget*> Seen;
		for (UWidget* Root : Roots)
		{
			GameTestScreenWalk::Walk(Root, [&](const FGameTestScreenVisit& InVisit)
			{
				UWidget* Widget = InVisit.Widget;
				if (Widget == nullptr || Seen.Contains(Widget))
				{
					return true;
				}
				Seen.Add(Widget);
				FGameTestExploreCandidate Candidate;
				bool bDenied = false;
				if (TryMakeExploreCandidate(*Widget, InOptions.Deny, Candidate, bDenied))
				{
					OutCandidates.Add(MoveTemp(Candidate));
				}
				else if (bDenied)
				{
					++OutDenied;
				}
				return OutCandidates.Num() < GExploreMaxCandidates;
			});
		}
	}

	FString Signature(const TArray<FGameTestExploreCandidate>& InCandidates)
	{
		TArray<FString> Keys;
		Keys.Reserve(InCandidates.Num());
		for (const FGameTestExploreCandidate& Candidate : InCandidates)
		{
			if (const UWidget* Widget = Candidate.Widget.Get())
			{
				Keys.Add(Widget->GetPathName());
			}
		}
		Keys.Sort();
		return FString::Join(Keys, TEXT("|"));
	}
}
