// Copyright Epic Games, Inc. All Rights Reserved.

#include "Record/GameTestRecordToolbar.h"
#include "Core/GameTestClock.h"

#include "Core/GameTestWorld.h"
#include "Record/GameTestRecorder.h"
#include "Float/GameTestFloatStyle.h"
#include "Float/GameTestFloatWindow.h"
#include "GameTest.h"

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Dom/JsonObject.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/GenericApplication.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

namespace GameTestRecordToolbarDetail
{
	using namespace GameTestFloatStyle;

	const FLinearColor RecordColor(0.90f, 0.12f, 0.10f, 1.0f);
	const FLinearColor MoveColor(0.16f, 0.48f, 0.95f, 1.0f);

	/** 默认位置离视口底边的距离（Slate 单位，按视口的 DPI 缩放）：留出游戏底部常见的技能栏、聊天框边缘，又不至于飘到画面中间。 */
	constexpr double BottomGap = 56.0;

	/** 录制红点（录移动时变蓝）：慢慢明暗呼吸，一眼看出还在录。 */
	TSharedRef<SWidget> MakeRecordDot(TSharedRef<FGameTestRecordToolbar::FState> InState)
	{
		return MakeDot([InState]()
		{
			const FLinearColor Base = InState->bMoving ? MoveColor : RecordColor;
			// 1.6 秒一个来回，亮度在 55%–100% 之间：动得看得见，又不至于晃眼。
			const float Pulse = 0.775f + 0.225f * FMath::Sin(float(GameTestClock::Now()) * 3.9f);
			return Base.CopyWithNewOpacity(Pulse);
		});
	}

	/** 按钮：点了走录制器的同一个入口（和快捷键、面板按钮一样），出错显示在工具栏的提示行。快捷键用暗色小字跟在后面。 */
	TSharedRef<SWidget> MakeRecordButton(const FString& InLabel, const FString& InKeys, TSharedRef<FGameTestRecordToolbar::FState> InState, TFunction<void()> InOnClick)
	{
		return MakeButton([InLabel]() { return InLabel; }, InKeys, [InState]() { return InState->bHotkeys; }, MoveTemp(InOnClick), ButtonStyle(), TextColor);
	}

	void RunQuick(const TCHAR* InPhase)
	{
		FString Error;
		FGameTestRecorder::Get().Quick(InPhase, 0.0, Error);
	}
}

FGameTestRecordToolbar::FGameTestRecordToolbar()
	: Window(MakeShared<FGameTestFloatWindow>(FGameTestFloatWindow::FOptions{ TEXT("GameTest 录制"), FGameTestFloatWindow::EAnchor::InsideBottom, GameTestRecordToolbarDetail::BottomGap, FMargin(8.0f, 4.0f, 4.0f, 4.0f), /*bRememberPlace=*/false }))
{
}

void FGameTestRecordToolbar::Sync(const FState& InState)
{
	*State = InState;
	const TWeakPtr<FGameTestRecordToolbar> WeakSelf = AsShared();
	Window->Sync([WeakSelf]() -> TSharedRef<SWidget>
	{
		const TSharedPtr<FGameTestRecordToolbar> This = WeakSelf.Pin();
		return This.IsValid() ? This->Build() : SNullWidget::NullWidget;
	});
}

void FGameTestRecordToolbar::Hide()
{
	Window->Hide();
}

bool FGameTestRecordToolbar::Contains(const FVector2D& InScreenPosition) const
{
	return Window->Contains(InScreenPosition);
}

TSharedRef<SWidget> FGameTestRecordToolbar::Build()
{
	using namespace GameTestRecordToolbarDetail;
	const TSharedRef<FState> StateRef = State;

	auto IdleVisible = [StateRef]() { return StateRef->bMoving ? EVisibility::Collapsed : EVisibility::SelfHitTestInvisible; };
	auto MovingVisible = [StateRef]() { return StateRef->bMoving ? EVisibility::SelfHitTestInvisible : EVisibility::Collapsed; };

	const TSharedRef<SWidget> Idle = SNew(SHorizontalBox)
		.Visibility_Lambda(IdleVisible)
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("录移动"), TEXT("Alt+1"), StateRef, [] { RunQuick(TEXT("start")); }) ]
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("记下位置"), TEXT("Alt+2"), StateRef, [] { RunQuick(TEXT("here")); }) ]
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("在这附近"), TEXT("Alt+3"), StateRef, [] { RunQuick(TEXT("near")); }) ]
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("断言"), TEXT("Alt+4"), StateRef, [] { RunQuick(TEXT("pick")); }) ]
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("等到"), TEXT("Alt+6"), StateRef, [] { RunQuick(TEXT("wait")); }) ]
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("分支"), TEXT("Alt+7"), StateRef, [] { RunQuick(TEXT("branch")); }) ]
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("检查点"), TEXT("Alt+5"), StateRef, [] { FString Error; FGameTestRecorder::Get().Mark(FString(), false, Error); }) ]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6.0f, 0.0f)
		[ MakeSeparator() ]
		+ SHorizontalBox::Slot().AutoWidth()
		[ MakeButton([]() { return FString(TEXT("停止")); }, FString(), nullptr, []
			{
				TSharedPtr<FJsonObject> Result;
				FString Error;
				FGameTestRecorder::Get().Stop(/*bInSave=*/true, Result, Error);
			}, StopButtonStyle(), StopLabelColor) ];

	const TSharedRef<SWidget> Moving = SNew(SHorizontalBox)
		.Visibility_Lambda(MovingVisible)
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("结束移动"), TEXT("Alt+1"), StateRef, [] { RunQuick(TEXT("end")); }) ]
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[ MakeRecordButton(TEXT("放弃"), TEXT("Alt+0"), StateRef, [] { RunQuick(TEXT("cancel")); }) ];

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 10.0f, 0.0f)
			[
				MakeGrip()
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 7.0f, 0.0f)
			[
				MakeRecordDot(StateRef)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text_Lambda([StateRef]() { return FText::FromString(StateRef->Status); })
				.Font(Font(9, /*bInBold=*/true))
				.ColorAndOpacity(TextColor)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6.0f, 0.0f)
			[
				MakeSeparator()
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center) [ Idle ]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center) [ Moving ]
		]
		// 提示行：只在有提示时出现，和上面的状态文字左对齐（让过把手和红点）。
		+ SVerticalBox::Slot().AutoHeight().Padding(33.0f, 0.0f, 4.0f, 3.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef]()
			{
				return FText::FromString(StateRef->bPickArmed ? StateRef->PickHint : StateRef->Notice);
			})
			.Font(Font(8))
			.ColorAndOpacity(NoticeColor)
			.Visibility_Lambda([StateRef]()
			{
				return (StateRef->bPickArmed || !StateRef->Notice.IsEmpty()) ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
			})
		];
}
