// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Overlay/GameTestRunWindow.h"

#include "Core/Flow/GameTestFlow.h"
#include "Float/GameTestFloatStyle.h"
#include "Float/GameTestFloatWindow.h"
#include "GameTestSubsystem.h"

#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

namespace GameTestRunWindowImpl
{
	using namespace GameTestFloatStyle;

	const FLinearColor DetailColor(0.72f, 0.74f, 0.78f, 1.0f);

	/** 默认停在视口顶边上方多远（Slate 单位）。 */
	constexpr double TopGap = 6.0;
	/** 说明行超过这么宽就换行（Slate 单位，再乘放大倍数）：太宽的窗口挡住编辑器别的地方。 */
	constexpr float WrapWidth = 560.0f;

	/** 还在跑的那个 run 的执行器；跑完、没在跑时是 nullptr。 */
	FGameTestFlow* ActiveFlow()
	{
		UGameTestSubsystem* Subsystem = UGameTestSubsystem::Get();
		FGameTestFlow* Flow = Subsystem != nullptr ? Subsystem->GetFlow() : nullptr;
		return Flow != nullptr && !Flow->IsFinished() ? Flow : nullptr;
	}

	int32 Scaled(int32 InSize, float InScale)
	{
		return FMath::Max(1, FMath::RoundToInt(float(InSize) * FMath::Clamp(InScale, 0.5f, 3.0f)));
	}
}

FGameTestRunWindow::FGameTestRunWindow()
	: Window(MakeShared<FGameTestFloatWindow>(FGameTestFloatWindow::FOptions{ TEXT("GameTest 运行"), FGameTestFloatWindow::EAnchor::AboveTop, GameTestRunWindowImpl::TopGap, FMargin(8.0f, 6.0f, 8.0f, 8.0f), /*bRememberPlace=*/true }))
{
}

void FGameTestRunWindow::Sync(const FState& InState)
{
	*State = InState;
	const TWeakPtr<FGameTestRunWindow> WeakSelf = AsShared();
	Window->Sync([WeakSelf]() -> TSharedRef<SWidget>
	{
		const TSharedPtr<FGameTestRunWindow> This = WeakSelf.Pin();
		return This.IsValid() ? This->Build() : SNullWidget::NullWidget;
	});
}

void FGameTestRunWindow::Hide()
{
	Window->Hide();
}

TSharedRef<SWidget> FGameTestRunWindow::Build()
{
	using namespace GameTestRunWindowImpl;
	const TSharedRef<FState> StateRef = State;

	auto ResultColor = [StateRef]()
	{
		return StateRef->Result == FGameTestTouch::EState::Succeeded ? SuccessColor
			: StateRef->Result == FGameTestTouch::EState::Failed ? FailureColor : RunningColor;
	};

	// 快捷按钮：和面板调试按钮同一个入口。跑完了（窗口还留着淡出的那 2.5 秒）按钮变灰。
	const TSharedRef<SWidget> Buttons = SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[
			MakeButton([]()
			{
				const FGameTestFlow* Flow = ActiveFlow();
				return FString(Flow != nullptr && Flow->IsPaused() ? TEXT("继续") : TEXT("暂停"));
			}, FString(), nullptr, []()
			{
				if (FGameTestFlow* Flow = ActiveFlow())
				{
					if (Flow->IsPaused())
					{
						Flow->Resume();
					}
					else
					{
						Flow->Pause();
					}
				}
			}, ButtonStyle(), TextColor, []() { return ActiveFlow() != nullptr; })
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(1.0f, 0.0f)
		[
			// 单步只在暂停时能点：做完下一步再停住
			MakeButton([]() { return FString(TEXT("单步")); }, FString(), nullptr, []()
			{
				if (FGameTestFlow* Flow = ActiveFlow())
				{
					Flow->Step(/*bInto=*/false);
				}
			}, ButtonStyle(), TextColor, []()
			{
				const FGameTestFlow* Flow = ActiveFlow();
				return Flow != nullptr && Flow->IsPaused();
			})
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6.0f, 0.0f)
		[
			MakeSeparator()
		]
		+ SHorizontalBox::Slot().AutoWidth()
		[
			MakeButton([]() { return FString(TEXT("停止")); }, FString(), nullptr, []()
			{
				if (UGameTestSubsystem* Subsystem = UGameTestSubsystem::Get())
				{
					Subsystem->CancelCurrentRun();
				}
			}, StopButtonStyle(), StopLabelColor, []() { return ActiveFlow() != nullptr; })
		];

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
				MakeDot(ResultColor)
			]
			+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.0f, 0.0f, 12.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text_Lambda([StateRef]()
				{
					const bool bPaused = ActiveFlow() != nullptr && ActiveFlow()->IsPaused();
					const FString Name = StateRef->RunName.IsEmpty() ? FString(TEXT("GameTest")) : FString::Printf(TEXT("GameTest · %s"), *StateRef->RunName);
					return FText::FromString(bPaused ? Name + TEXT("（已暂停）") : Name);
				})
				.Font_Lambda([StateRef]() { return Font(Scaled(10, StateRef->Scale)); })
				.ColorAndOpacity(DetailColor)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				Buttons
			]
		]
		// 当前步骤：最大最醒目的一行，和上面的场景名左对齐（让过把手和状态灯）
		+ SVerticalBox::Slot().AutoHeight().Padding(27.0f, 4.0f, 4.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef]() { return FText::FromString(StateRef->StepText); })
			.Font_Lambda([StateRef]() { return Font(Scaled(15, StateRef->Scale), /*bInBold=*/true); })
			.ColorAndOpacity(TextColor)
			.WrapTextAt_Lambda([StateRef]() { return WrapWidth * FMath::Clamp(StateRef->Scale, 0.5f, 3.0f); })
		]
		// 步骤说明（note，没写时是找控件的规则）：只在有时出现
		+ SVerticalBox::Slot().AutoHeight().Padding(27.0f, 3.0f, 4.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef]() { return FText::FromString(StateRef->Detail); })
			.Font_Lambda([StateRef]() { return Font(Scaled(11, StateRef->Scale)); })
			.ColorAndOpacity(DetailColor)
			.WrapTextAt_Lambda([StateRef]() { return WrapWidth * FMath::Clamp(StateRef->Scale, 0.5f, 3.0f); })
			.Visibility_Lambda([StateRef]() { return StateRef->Detail.IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
		];
}
