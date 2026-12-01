// Copyright Epic Games, Inc. All Rights Reserved.

#include "Float/GameTestFloatStyle.h"

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

// 底色约等于编辑器面板的 #1A1A1A，按钮平时透明、悬停才出底色，和编辑器工具栏按钮一个手感。
const FLinearColor GameTestFloatStyle::PanelColor(0.010f, 0.010f, 0.011f, 1.0f);
const FLinearColor GameTestFloatStyle::TextColor(0.86f, 0.86f, 0.88f, 1.0f);
const FLinearColor GameTestFloatStyle::DimColor(0.36f, 0.37f, 0.40f, 1.0f);
const FLinearColor GameTestFloatStyle::DangerColor(0.90f, 0.12f, 0.10f, 1.0f);
const FLinearColor GameTestFloatStyle::NoticeColor(0.95f, 0.58f, 0.13f, 1.0f);
const FLinearColor GameTestFloatStyle::RunningColor(1.0f, 0.78f, 0.22f, 1.0f);
const FLinearColor GameTestFloatStyle::SuccessColor(0.35f, 1.0f, 0.45f, 1.0f);
const FLinearColor GameTestFloatStyle::FailureColor(1.0f, 0.35f, 0.35f, 1.0f);
const FLinearColor GameTestFloatStyle::StopLabelColor(1.0f, 0.62f, 0.60f, 1.0f);

namespace GameTestFloatStyleImpl
{
	const FLinearColor OutlineColor(1.0f, 1.0f, 1.0f, 0.09f);
}

const FSlateBrush* GameTestFloatStyle::PanelBrush()
{
	static const FSlateRoundedBoxBrush Brush(PanelColor, 6.0f, GameTestFloatStyleImpl::OutlineColor, 1.0f);
	return &Brush;
}

const FButtonStyle& GameTestFloatStyle::ButtonStyle()
{
	static const FButtonStyle Style = []
	{
		FButtonStyle Out;
		Out.SetNormal(FSlateRoundedBoxBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.0f), 4.0f));
		Out.SetHovered(FSlateRoundedBoxBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.08f), 4.0f));
		Out.SetPressed(FSlateRoundedBoxBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.14f), 4.0f));
		Out.SetDisabled(FSlateRoundedBoxBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.0f), 4.0f));
		Out.SetNormalPadding(FMargin(8.0f, 0.0f));
		Out.SetPressedPadding(FMargin(8.0f, 1.0f, 8.0f, 0.0f));
		return Out;
	}();
	return Style;
}

const FButtonStyle& GameTestFloatStyle::StopButtonStyle()
{
	static const FButtonStyle Style = []
	{
		FButtonStyle Out = ButtonStyle();
		Out.SetNormal(FSlateRoundedBoxBrush(DangerColor.CopyWithNewOpacity(0.16f), 4.0f));
		Out.SetHovered(FSlateRoundedBoxBrush(DangerColor.CopyWithNewOpacity(0.28f), 4.0f));
		Out.SetPressed(FSlateRoundedBoxBrush(DangerColor.CopyWithNewOpacity(0.40f), 4.0f));
		return Out;
	}();
	return Style;
}

FSlateFontInfo GameTestFloatStyle::Font(int32 InSize, bool bInBold)
{
	return FCoreStyle::GetDefaultFontStyle(bInBold ? "Bold" : "Regular", InSize);
}

TSharedRef<SWidget> GameTestFloatStyle::MakeGrip()
{
	static const FSlateRoundedBoxBrush DotBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.30f), 1.5f);
	auto Dot = []()
	{
		return SNew(SBox).WidthOverride(3.0f).HeightOverride(3.0f) [ SNew(SBorder).BorderImage(&DotBrush).Padding(0.0f) ];
	};
	auto Column = [&Dot]()
	{
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight() [ Dot() ]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 2.0f) [ Dot() ]
			+ SVerticalBox::Slot().AutoHeight() [ Dot() ];
	};
	return SNew(SBox)
		.Visibility(EVisibility::HitTestInvisible)
		.HeightOverride(RowHeight)
		.VAlign(VAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth() [ Column() ]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2.0f, 0.0f, 0.0f, 0.0f) [ Column() ]
		];
}

TSharedRef<SWidget> GameTestFloatStyle::MakeSeparator()
{
	static const FSlateRoundedBoxBrush LineBrush(FLinearColor(1.0f, 1.0f, 1.0f, 0.10f), 0.0f);
	return SNew(SBox).WidthOverride(1.0f).HeightOverride(16.0f).Visibility(EVisibility::HitTestInvisible) [ SNew(SBorder).BorderImage(&LineBrush).Padding(0.0f) ];
}

TSharedRef<SWidget> GameTestFloatStyle::MakeDot(TFunction<FLinearColor()> InColor, float InSize)
{
	// 不用「●」字符：字体回退时大小和基线会跑
	static const FSlateRoundedBoxBrush CircleBrush(FLinearColor::White, 4.0f);
	return SNew(SBox)
		.WidthOverride(InSize)
		.HeightOverride(InSize)
		.Visibility(EVisibility::HitTestInvisible)
		[
			SNew(SBorder)
			.BorderImage(&CircleBrush)
			.Padding(0.0f)
			.BorderBackgroundColor_Lambda([InColor]() { return FSlateColor(InColor()); })
		];
}

TSharedRef<SWidget> GameTestFloatStyle::MakeButton(TFunction<FString()> InLabel, const FString& InKeys, TFunction<bool()> InShowKeys, TFunction<void()> InOnClick, const FButtonStyle& InStyle, const FLinearColor& InLabelColor, TFunction<bool()> InEnabled)
{
	return SNew(SBox)
		.HeightOverride(RowHeight)
		[
			SNew(SButton)
			.ButtonStyle(&InStyle)
			.IsFocusable(false)
			.IsEnabled_Lambda([InEnabled]() { return !InEnabled || InEnabled(); })
			.VAlign(VAlign_Center)
			.ToolTipText_Lambda([InLabel, InKeys]()
			{
				return InKeys.IsEmpty() ? FText::GetEmpty() : FText::FromString(FString::Printf(TEXT("%s（%s）"), *InLabel(), *InKeys));
			})
			.OnClicked_Lambda([InOnClick]()
			{
				InOnClick();
				return FReply::Handled();
			})
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(STextBlock).Text_Lambda([InLabel]() { return FText::FromString(InLabel()); }).Font(Font(9)).ColorAndOpacity(InLabelColor)
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(5.0f, 1.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(InKeys))
					.Font(Font(7))
					.ColorAndOpacity(DimColor)
					.Visibility_Lambda([InShowKeys, bHasKeys = !InKeys.IsEmpty()]() { return (bHasKeys && (!InShowKeys || InShowKeys())) ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
				]
			]
		];
}
