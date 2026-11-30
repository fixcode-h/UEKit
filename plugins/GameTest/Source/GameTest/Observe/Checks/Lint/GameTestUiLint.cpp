// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Core/Script/GameTestBuiltins.h"
#include "Observe/GameTestSlate.h"
#include "Observe/GameTestWidgetNode.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#include "Components/Button.h"
#include "Components/CheckBox.h"
#include "Components/ComboBoxString.h"
#include "Components/Image.h"
#include "Components/RichTextBlock.h"
#include "Components/TextBlock.h"
#include "Components/Widget.h"
#include "Widgets/SWidget.h"
#include "Widgets/SWindow.h"

double FGameTestLintRect::OverlapFraction(const FGameTestLintRect& InOther) const
{
	const double Width = FMath::Min(Max.X, InOther.Max.X) - FMath::Max(Min.X, InOther.Min.X);
	const double Height = FMath::Min(Max.Y, InOther.Max.Y) - FMath::Max(Min.Y, InOther.Min.Y);
	const double Smaller = FMath::Min(Area(), InOther.Area());
	if (Width <= 0.0 || Height <= 0.0 || Smaller <= 0.0)
	{
		return 0.0;
	}
	return Width * Height / Smaller;
}

double FGameTestLintRect::OutsideBy(const FGameTestLintRect& InBounds) const
{
	return FMath::Max(FMath::Max(InBounds.Min.X - Min.X, Max.X - InBounds.Max.X), FMath::Max(FMath::Max(InBounds.Min.Y - Min.Y, Max.Y - InBounds.Max.Y), 0.0));
}

TGameTestRegistry<IGameTestUiLintRule>& FGameTestUiLintRules::Get()
{
	static TGameTestRegistry<IGameTestUiLintRule> Registry;
	GameTestBuiltins::EnsureRegistered();
	return Registry;
}

namespace GameTestUiLintImpl
{
	void Flatten(const TSharedPtr<FGameTestWidgetNode>& InNode, const FString& InScreen, FGameTestLintContext& OutContext)
	{
		if (!InNode.IsValid())
		{
			return;
		}
		UWidget* Widget = InNode->Widget.Get();
		const bool bText = Widget != nullptr && (Widget->IsA<UTextBlock>() || Widget->IsA<URichTextBlock>());
		const bool bClickable = Widget != nullptr && (Widget->IsA<UButton>() || Widget->IsA<UCheckBox>() || Widget->IsA<UComboBoxString>());
		const bool bImage = Widget != nullptr && Widget->IsA<UImage>();
		if ((bText || bClickable || bImage) && InNode->bHasGeometry && InNode->Size.X >= 1.0 && InNode->Size.Y >= 1.0 && GameTestUiLint::IsShown(*Widget))
		{
			FGameTestLintNode& Out = OutContext.Nodes.AddDefaulted_GetRef();
			Out.Node = InNode;
			Out.Widget = Widget;
			Out.Screen = InScreen;
			Out.Rect.Min = InNode->Position;
			Out.Rect.Max = InNode->Position + InNode->Size;
			Out.bText = bText;
			Out.bClickable = bClickable;
			Out.bEnabled = InNode->bEnabled;
		}
		for (const TSharedPtr<FGameTestWidgetNode>& Child : InNode->Children)
		{
			Flatten(Child, InScreen, OutContext);
		}
	}
}

void GameTestUiLint::Collect(const TArray<TSharedPtr<FGameTestWidgetNode>>& InRoots, FGameTestLintContext& OutContext)
{
	OutContext = FGameTestLintContext();
	for (const TSharedPtr<FGameTestWidgetNode>& Root : InRoots)
	{
		if (Root.IsValid())
		{
			GameTestUiLintImpl::Flatten(Root, Root->ClassName, OutContext);
		}
	}
	const TSharedPtr<SWidget> Viewport = GameTestSlate::GetGameViewportWidget();
	if (Viewport.IsValid())
	{
		const FGeometry& Geometry = Viewport->GetCachedGeometry();
		OutContext.Viewport.Min = FVector2D(Geometry.GetAbsolutePosition());
		OutContext.Viewport.Max = OutContext.Viewport.Min + FVector2D(Geometry.GetAbsoluteSize());
		OutContext.bHasViewport = OutContext.Viewport.Area() > 1.0;
	}
}

bool GameTestUiLint::Run(const TArray<TSharedPtr<FGameTestWidgetNode>>& InRoots, const TArray<FString>& InRules, const TArray<FString>& InIgnore, TArray<FGameTestLintIssue>& OutIssues, TArray<FString>& OutRuleNames, int32& OutChecked, FString& OutError)
{
	OutIssues.Reset();
	OutRuleNames.Reset();
	OutChecked = 0;
	TArray<FString> Known;
	for (const TSharedRef<IGameTestUiLintRule>& Rule : FGameTestUiLintRules::Get().GetAll())
	{
		Known.Add(Rule->GetKey().ToString());
	}
	for (const FString& Name : InRules)
	{
		if (!Known.Contains(Name))
		{
			OutError = FString::Printf(TEXT("ui.lint 不认识规则 %s（可用：%s）"), *Name, *FString::Join(Known, TEXT(" / ")));
			return false;
		}
	}
	FGameTestLintContext Lint;
	Collect(InRoots, Lint);
	OutChecked = Lint.Nodes.Num();
	for (const TSharedRef<IGameTestUiLintRule>& Rule : FGameTestUiLintRules::Get().GetAll())
	{
		if (InRules.Num() > 0 ? InRules.Contains(Rule->GetKey().ToString()) : Rule->IsDefault())
		{
			OutRuleNames.Add(Rule->GetKey().ToString());
			Rule->Check(Lint, OutIssues);
		}
	}
	if (InIgnore.Num() > 0)
	{
		OutIssues.RemoveAll([&InIgnore](const FGameTestLintIssue& InIssue)
		{
			return InIgnore.ContainsByPredicate([&InIssue](const FString& InWord) { return InIssue.Widget.Contains(InWord) || InIssue.Screen.Contains(InWord) || InIssue.Class.Contains(InWord); });
		});
	}
	return true;
}

TSharedRef<FJsonObject> GameTestUiLint::IssueToJson(const FGameTestLintIssue& InIssue)
{
	const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("rule"), InIssue.Rule.ToString());
	Json->SetStringField(TEXT("screen"), InIssue.Screen);
	Json->SetStringField(TEXT("widget"), InIssue.Widget);
	Json->SetStringField(TEXT("class"), InIssue.Class);
	Json->SetStringField(TEXT("message"), InIssue.Message);
	TArray<TSharedPtr<FJsonValue>> Rect;
	Rect.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(InIssue.Rect.Min.X)));
	Rect.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(InIssue.Rect.Min.Y)));
	Rect.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(InIssue.Rect.Max.X - InIssue.Rect.Min.X)));
	Rect.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(InIssue.Rect.Max.Y - InIssue.Rect.Min.Y)));
	Json->SetArrayField(TEXT("rect"), Rect);
	return Json;
}

FGameTestLintIssue GameTestUiLint::MakeIssue(FName InRule, const FGameTestLintNode& InNode, const FString& InMessage)
{
	FGameTestLintIssue Issue;
	Issue.Rule = InRule;
	Issue.Screen = InNode.Screen;
	Issue.Widget = InNode.Node.IsValid() ? InNode.Node->Path : FString();
	Issue.Class = InNode.Node.IsValid() ? InNode.Node->ClassName : FString();
	Issue.Message = InMessage;
	Issue.Rect = InNode.Rect;
	return Issue;
}

FString GameTestUiLint::NameOf(const FGameTestLintNode& InNode)
{
	return InNode.Node.IsValid() ? InNode.Node->Name : FString(TEXT("?"));
}

bool GameTestUiLint::IsShown(const UWidget& InWidget)
{
	TSharedPtr<SWidget> Current = InWidget.GetCachedWidget();
	if (!Current.IsValid() || Current->GetCachedGeometry().GetLocalSize().X < 1.0f)
	{
		return false;
	}
	const FGeometry& Own = Current->GetCachedGeometry();
	const FVector2D Center = FVector2D(Own.GetAbsolutePosition()) + FVector2D(Own.GetAbsoluteSize()) * 0.5;
	// 自己和 Slate 父链（跨子界面、跨视口）都要可见：父面板 Collapsed 时子控件自己的可见性还是 Visible。
	// 父链里会裁剪的（滚动框、列表）把中心裁到外面的也不算在屏上：滚出去的条目还是 Visible，但人看不到
	for (int32 Guard = 0; Current.IsValid() && Guard < 256; ++Guard)
	{
		if (!Current->GetVisibility().IsVisible())
		{
			return false;
		}
		if (Current->Advanced_IsWindow())
		{
			return true;
		}
		if (Guard > 0 && Current->GetClipping() != EWidgetClipping::Inherit)
		{
			const FGeometry& Clip = Current->GetCachedGeometry();
			const FVector2D Min = FVector2D(Clip.GetAbsolutePosition());
			const FVector2D Max = Min + FVector2D(Clip.GetAbsoluteSize());
			if (Center.X < Min.X || Center.Y < Min.Y || Center.X > Max.X || Center.Y > Max.Y)
			{
				return false;
			}
		}
		Current = Current->GetParentWidget();
	}
	return true;
}

bool GameTestUiLint::LooksLikeLocKey(const FString& InText)
{
	const FString Text = InText.TrimStartAndEnd();
	if (Text.Len() < 3 || Text.Contains(TEXT(" ")))
	{
		return false;
	}
	if (Text.StartsWith(TEXT("#")))
	{
		return true;
	}
	for (const TCHAR Char : Text)
	{
		if (!FChar::IsAlnum(Char) && Char != TEXT('_') && Char != TEXT('.'))
		{
			// 中文、标点、百分号和单位混排（「x3」「100%」）都是正常文字
			return false;
		}
	}
	// 按 _ 和 . 切段：至少两段，每段字母开头、不少于两个字符——UI_BAG_TITLE、Bag.Title、item_name 是键；
	// 版本号 v1.2、等级 Lv.10 有一段是数字开头，不算
	TArray<FString> Parts;
	Text.Replace(TEXT("."), TEXT("_")).ParseIntoArray(Parts, TEXT("_"), /*CullEmpty=*/false);
	if (Parts.Num() < 2)
	{
		return false;
	}
	for (const FString& Part : Parts)
	{
		if (Part.Len() < 2 || !FChar::IsAlpha(Part[0]))
		{
			return false;
		}
	}
	return true;
}
