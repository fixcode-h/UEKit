// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Overlay/GameTestRunWindow.h"

#include "Core/Flow/GameTestFlow.h"
#include "Core/GameTestClock.h"
#include "Float/GameTestFloatStyle.h"
#include "Float/GameTestFloatWindow.h"
#include "GameTestSubsystem.h"

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Rendering/DrawElements.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

namespace GameTestRunWindowImpl
{
	using namespace GameTestFloatStyle;

	const FLinearColor DetailColor(0.66f, 0.67f, 0.71f, 1.0f);
	const FLinearColor FaintColor(0.40f, 0.41f, 0.44f, 1.0f);
	const FLinearColor LineColor(1.0f, 1.0f, 1.0f, 0.09f);
	const FLinearColor ChipIdleColor(1.0f, 1.0f, 1.0f, 0.06f);
	const FLinearColor TrackColor(1.0f, 1.0f, 1.0f, 0.08f);

	/** 默认停在视口顶边上方多远（Slate 单位）。 */
	constexpr double TopGap = 6.0;
	/** 窗口宽度（Slate 单位，再乘放大倍数）：效果图 A 是 500，太宽会挡住编辑器别的地方。 */
	constexpr float WindowWidth = 500.0f;
	/** 标签里的目标规则最多显示多少字，完整的在面板运行记录里。 */
	constexpr int32 MaxTagChars = 36;

	const TCHAR* const PhaseNames[3] = { TEXT("预备"), TEXT("开始"), TEXT("结束") };

	/** 还在跑的那个 run 的执行器；跑完、没在跑时是 nullptr。 */
	FGameTestFlow* ActiveFlow()
	{
		UGameTestSubsystem* Subsystem = UGameTestSubsystem::Get();
		FGameTestFlow* Flow = Subsystem != nullptr ? Subsystem->GetFlow() : nullptr;
		return Flow != nullptr && !Flow->IsFinished() ? Flow : nullptr;
	}

	float ClampScale(float InScale)
	{
		return FMath::Clamp(InScale, 0.5f, 3.0f);
	}

	int32 Scaled(int32 InSize, float InScale)
	{
		return FMath::Max(1, FMath::RoundToInt(float(InSize) * ClampScale(InScale)));
	}

	/** 圆角底（标签、状态胶囊、等待框）：白色，用 BorderBackgroundColor 上色。 */
	const FSlateBrush* RoundBrush()
	{
		static const FSlateRoundedBoxBrush Brush(FLinearColor::White, 5.0f);
		return &Brush;
	}

	/** 运行窗此刻的状态：决定状态胶囊的字和颜色、进度条当前段的颜色。 */
	enum class EStatus : uint8 { Running, Paused, FailPaused, Passed, Failed };

	EStatus StatusOf(const FGameTestStepBanner& InBanner)
	{
		const FGameTestFlow* Flow = ActiveFlow();
		if (Flow == nullptr)
		{
			// 跑完了还留 2.5 秒：按最后一步的成败
			return InBanner.State == FGameTestTouch::EState::Failed ? EStatus::Failed : EStatus::Passed;
		}
		if (Flow->IsPaused())
		{
			FString FailKey;
			FString FailMessage;
			return Flow->GetPendingFailure(FailKey, FailMessage) ? EStatus::FailPaused : EStatus::Paused;
		}
		return InBanner.State == FGameTestTouch::EState::Failed ? EStatus::Failed : EStatus::Running;
	}

	FLinearColor StatusColor(EStatus InStatus)
	{
		switch (InStatus)
		{
		case EStatus::Paused: return DetailColor;
		case EStatus::FailPaused:
		case EStatus::Failed: return FailureColor;
		case EStatus::Passed: return SuccessColor;
		default: return RunningColor;
		}
	}

	FString StatusText(EStatus InStatus)
	{
		switch (InStatus)
		{
		case EStatus::Paused: return TEXT("已暂停");
		case EStatus::FailPaused: return TEXT("失败，已暂停");
		case EStatus::Failed: return TEXT("失败");
		case EStatus::Passed: return TEXT("通过");
		default: return TEXT("正在执行");
		}
	}

	FString FormatClock(double InSeconds)
	{
		const int32 Total = FMath::Max(0, FMath::FloorToInt(InSeconds));
		return FString::Printf(TEXT("%02d:%02d"), Total / 60, Total % 60);
	}

	FString FormatSeconds(double InSeconds)
	{
		return InSeconds < 10.0 ? FString::Printf(TEXT("%.1f s"), InSeconds) : FString::Printf(TEXT("%.0f s"), InSeconds);
	}

	/** 「第 10 / 21 步 · 开始段 · 第 2 轮」：只数顶层（块算一步），和面板运行页的进度一个口径。 */
	FString StepNumberText(const FGameTestStepBanner& InBanner)
	{
		int32 Done = 0;
		int32 Total = 0;
		for (int32 PhaseIndex = 0; PhaseIndex < 3; ++PhaseIndex)
		{
			Done += InBanner.PhaseDone[PhaseIndex];
			Total += InBanner.PhaseTotal[PhaseIndex];
		}
		FString Text = Total > 0 ? FString::Printf(TEXT("第 %d / %d 步"), FMath::Min(Done + 1, Total), Total) : InBanner.StepLabel;
		Text += FString::Printf(TEXT(" · %s段"), PhaseNames[FMath::Clamp(InBanner.Phase, 0, 2)]);
		if (InBanner.Iter >= 0)
		{
			Text += FString::Printf(TEXT(" · 循环第 %d 轮"), InBanner.Iter + 1);
		}
		return Text;
	}

	/** 一段进度：占多宽（权重）、填了多少（0–1）、填充色。 */
	struct FBarSegment
	{
		float Weight = 1.0f;
		float Fill = 0.0f;
		FLinearColor Color = FLinearColor::White;
	};

	/** 分段进度条：预备 / 开始 / 结束三段并排，每段一条浅底加填充；等待进度用同一个控件只放一段。 */
	class SGameTestRunBar : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SGameTestRunBar) : _Thickness(4.0f) {}
			SLATE_ATTRIBUTE(TArray<FBarSegment>, Segments)
			SLATE_ARGUMENT(float, Thickness)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Segments = InArgs._Segments;
			Thickness = InArgs._Thickness;
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			return FVector2D(10.0, Thickness);
		}

		virtual int32 OnPaint(const FPaintArgs& InArgs, const FGeometry& InAllottedGeometry, const FSlateRect& InMyCullingRect, FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FWidgetStyle& InWidgetStyle, const bool bInParentEnabled) const override
		{
			static const FSlateRoundedBoxBrush BarBrush(FLinearColor::White, 2.0f);
			const TArray<FBarSegment> Parts = Segments.Get();
			float WeightSum = 0.0f;
			for (const FBarSegment& Part : Parts)
			{
				WeightSum += FMath::Max(0.0f, Part.Weight);
			}
			if (WeightSum <= 0.0f)
			{
				return InLayerId;
			}
			constexpr double Gap = 3.0;
			const FVector2D Size = FVector2D(InAllottedGeometry.GetLocalSize());
			const double Usable = FMath::Max(0.0, Size.X - Gap * double(Parts.Num() - 1));
			double X = 0.0;
			for (const FBarSegment& Part : Parts)
			{
				const double Width = Usable * double(FMath::Max(0.0f, Part.Weight) / WeightSum);
				FSlateDrawElement::MakeBox(OutDrawElements, InLayerId, InAllottedGeometry.ToPaintGeometry(FVector2D(Width, Size.Y), FSlateLayoutTransform(FVector2D(X, 0.0))), &BarBrush, ESlateDrawEffect::None, TrackColor);
				const double Filled = Width * double(FMath::Clamp(Part.Fill, 0.0f, 1.0f));
				if (Filled >= 1.0)
				{
					FSlateDrawElement::MakeBox(OutDrawElements, InLayerId + 1, InAllottedGeometry.ToPaintGeometry(FVector2D(Filled, Size.Y), FSlateLayoutTransform(FVector2D(X, 0.0))), &BarBrush, ESlateDrawEffect::None, Part.Color);
				}
				X += Width + Gap;
			}
			return InLayerId + 2;
		}

	private:
		TAttribute<TArray<FBarSegment>> Segments;
		float Thickness = 4.0f;
	};

	/** 小标签（步骤 id、动作、目标）：浅底圆角、暗色字。 */
	TSharedRef<SWidget> MakeTag(TFunction<FString()> InText, TSharedRef<FGameTestRunWindow::FState> InState)
	{
		return SNew(SBorder)
			.BorderImage(RoundBrush())
			.BorderBackgroundColor(ChipIdleColor)
			.Padding(FMargin(6.0f, 1.0f))
			.Visibility_Lambda([InText]() { return InText().IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
			[
				SNew(STextBlock)
				.Text_Lambda([InText]() { return FText::FromString(InText()); })
				.Font_Lambda([InState]() { return Font(Scaled(8, InState->Scale)); })
				.ColorAndOpacity(DetailColor)
			];
	}

	/** 一条横线：标题栏、底栏和正文的分隔。 */
	TSharedRef<SWidget> MakeRule()
	{
		static const FSlateRoundedBoxBrush LineBrush(LineColor, 0.0f);
		return SNew(SBox).HeightOverride(1.0f).Visibility(EVisibility::HitTestInvisible) [ SNew(SBorder).BorderImage(&LineBrush).Padding(0.0f) ];
	}
}

FGameTestRunWindow::FGameTestRunWindow()
	: Window(MakeShared<FGameTestFloatWindow>(FGameTestFloatWindow::FOptions{ TEXT("GameTest 运行"), FGameTestFloatWindow::EAnchor::AboveTop, GameTestRunWindowImpl::TopGap, FMargin(0.0f), /*bRememberPlace=*/true }))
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

	auto FontOf = [StateRef](int32 InSize, bool bInBold)
	{
		return [StateRef, InSize, bInBold]() { return Font(Scaled(InSize, StateRef->Scale), bInBold); };
	};
	auto WrapOf = [StateRef](float InInset)
	{
		return [StateRef, InInset]() { return (WindowWidth - InInset) * ClampScale(StateRef->Scale); };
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

	// 状态胶囊：状态色的圆点 + 字，底是状态色的淡色
	const TSharedRef<SWidget> StatusChip = SNew(SBorder)
		.BorderImage(RoundBrush())
		.BorderBackgroundColor_Lambda([StateRef]() { return StatusColor(StatusOf(StateRef->Banner)).CopyWithNewOpacity(0.16f); })
		.Padding(FMargin(7.0f, 2.0f, 8.0f, 2.0f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 5.0f, 0.0f)
			[
				MakeDot([StateRef]() { return StatusColor(StatusOf(StateRef->Banner)); }, 7.0f)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text_Lambda([StateRef]() { return FText::FromString(StatusText(StatusOf(StateRef->Banner))); })
				.Font_Lambda(FontOf(9, true))
				.ColorAndOpacity_Lambda([StateRef]() { return FSlateColor(StatusColor(StatusOf(StateRef->Banner))); })
			]
		];

	// 三段进度：段宽按每段步数（空段也留一点宽，看得出有这一段），当前段做着黄、做完的绿，失败时当前段红
	auto PhaseSegments = [StateRef]()
	{
		const FGameTestStepBanner& Banner = StateRef->Banner;
		const EStatus Status = StatusOf(Banner);
		const bool bFailed = Status == EStatus::Failed || Status == EStatus::FailPaused;
		TArray<FBarSegment> Parts;
		for (int32 PhaseIndex = 0; PhaseIndex < 3; ++PhaseIndex)
		{
			FBarSegment Part;
			const int32 Total = Banner.PhaseTotal[PhaseIndex];
			Part.Weight = float(FMath::Max(1, Total));
			Part.Fill = Total > 0 ? float(Banner.PhaseDone[PhaseIndex]) / float(Total) : (PhaseIndex < Banner.Phase ? 1.0f : 0.0f);
			Part.Color = PhaseIndex != Banner.Phase ? SuccessColor : bFailed ? FailureColor : RunningColor;
			Parts.Add(Part);
		}
		return Parts;
	};

	TSharedRef<SHorizontalBox> PhaseLabels = SNew(SHorizontalBox);
	for (int32 PhaseIndex = 0; PhaseIndex < 3; ++PhaseIndex)
	{
		PhaseLabels->AddSlot().AutoWidth().Padding(0.0f, 0.0f, 14.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef, PhaseIndex]()
			{
				const FGameTestStepBanner& Banner = StateRef->Banner;
				return FText::FromString(FString::Printf(TEXT("%s %d/%d"), PhaseNames[PhaseIndex], Banner.PhaseDone[PhaseIndex], Banner.PhaseTotal[PhaseIndex]));
			})
			.Font_Lambda(FontOf(8, false))
			.ColorAndOpacity_Lambda([StateRef, PhaseIndex]() { return FSlateColor(StateRef->Banner.Phase == PhaseIndex ? DetailColor : FaintColor); })
		];
	}

	// 等待：在等界面出现或条件满足时，写清等什么、等了多久、上限多少
	auto WaitVisible = [StateRef]()
	{
		const FGameTestStepBanner& Banner = StateRef->Banner;
		const bool bShow = StatusOf(Banner) == EStatus::Running && (!Banner.Waiting.IsEmpty() || Banner.StepDeadline > 0.0);
		return bShow ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
	};
	auto WaitSegments = [StateRef]()
	{
		const FGameTestStepBanner& Banner = StateRef->Banner;
		FBarSegment Part;
		Part.Color = RunningColor;
		const double Span = Banner.StepDeadline - Banner.StepStartedAt;
		Part.Fill = Span > 0.0 ? float((GameTestClock::Now() - Banner.StepStartedAt) / Span) : 0.0f;
		return TArray<FBarSegment>{ Part };
	};

	const TSharedRef<SWidget> WaitBox = SNew(SBorder)
		.BorderImage(RoundBrush())
		.BorderBackgroundColor(ChipIdleColor)
		.Padding(FMargin(9.0f, 6.0f))
		.Visibility_Lambda(WaitVisible)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.0f, 0.0f, 10.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text_Lambda([StateRef]()
					{
						const FString& Waiting = StateRef->Banner.Waiting;
						return FText::FromString(FString::Printf(TEXT("等待：%s"), Waiting.IsEmpty() ? TEXT("这一步完成") : *Waiting));
					})
					.Font_Lambda(FontOf(9, false))
					.ColorAndOpacity(DetailColor)
					.WrapTextAt_Lambda(WrapOf(160.0f))
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text_Lambda([StateRef]()
					{
						const FGameTestStepBanner& Banner = StateRef->Banner;
						const FString Waited = FormatSeconds(GameTestClock::Now() - Banner.StepStartedAt);
						return FText::FromString(Banner.StepDeadline > 0.0 ? FString::Printf(TEXT("%s / 上限 %s"), *Waited, *FormatSeconds(Banner.StepDeadline - Banner.StepStartedAt)) : Waited);
					})
					.Font_Lambda(FontOf(9, false))
					.ColorAndOpacity(TextColor)
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 5.0f, 0.0f, 0.0f)
			[
				SNew(SBox)
				.Visibility_Lambda([StateRef]() { return StateRef->Banner.StepDeadline > 0.0 ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
				[
					SNew(SGameTestRunBar).Segments_Lambda(WaitSegments).Thickness(3.0f)
				]
			]
		];

	// 失败原因：红底框，跑完或失败暂停时都留着
	const TSharedRef<SWidget> FailureBox = SNew(SBorder)
		.BorderImage(RoundBrush())
		.BorderBackgroundColor(FailureColor.CopyWithNewOpacity(0.14f))
		.Padding(FMargin(9.0f, 6.0f))
		.Visibility_Lambda([StateRef]() { return StateRef->Banner.Failure.IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef]() { return FText::FromString(FString::Printf(TEXT("失败：%s"), *StateRef->Banner.Failure)); })
			.Font_Lambda(FontOf(9, false))
			.ColorAndOpacity(FailureColor)
			.WrapTextAt_Lambda(WrapOf(42.0f))
		];

	// 正文：进度、第几步、步骤名、标签、说明、等待、失败
	const TSharedRef<SWidget> Body = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SGameTestRunBar).Segments_Lambda(PhaseSegments).Thickness(4.0f)
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 5.0f, 0.0f, 0.0f)
		[
			PhaseLabels
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 10.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef]()
			{
				const FString Number = StepNumberText(StateRef->Banner);
				const EStatus Status = StatusOf(StateRef->Banner);
				// 暂停时执行器停在下一步之前，写清楚免得以为卡在这一步里
				return FText::FromString(Status == EStatus::Paused ? FString::Printf(TEXT("停在 %s 之前"), *Number) : Number);
			})
			.Font_Lambda(FontOf(9, false))
			.ColorAndOpacity(DetailColor)
		]
		// 当前步骤名称：整个窗里最大的字
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 3.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef]()
			{
				const FGameTestStepBanner& Banner = StateRef->Banner;
				return FText::FromString(Banner.Title.IsEmpty() ? Banner.StepText : Banner.Title);
			})
			.Font_Lambda(FontOf(17, true))
			.ColorAndOpacity(TextColor)
			.WrapTextAt_Lambda(WrapOf(24.0f))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 6.0f, 0.0f, 0.0f)
		[
			SNew(SWrapBox)
			.UseAllottedSize(true)
			.InnerSlotPadding(FVector2D(5.0f, 4.0f))
			+ SWrapBox::Slot()
			[
				MakeTag([StateRef]() { return StateRef->Banner.StepLabel; }, StateRef)
			]
			+ SWrapBox::Slot()
			[
				MakeTag([StateRef]() { return StateRef->Banner.Action; }, StateRef)
			]
			+ SWrapBox::Slot()
			[
				MakeTag([StateRef]()
				{
					const FString& Rule = StateRef->Banner.Rule;
					return Rule.Len() > MaxTagChars ? Rule.Left(MaxTagChars - 1) + TEXT("…") : Rule;
				}, StateRef)
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 6.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef]() { return FText::FromString(StateRef->Banner.Note); })
			.Font_Lambda(FontOf(10, false))
			.ColorAndOpacity(DetailColor)
			.WrapTextAt_Lambda(WrapOf(24.0f))
			.Visibility_Lambda([StateRef]() { return StateRef->Banner.Note.IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 8.0f, 0.0f, 0.0f)
		[
			WaitBox
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 8.0f, 0.0f, 0.0f)
		[
			FailureBox
		];

	// 底栏：上一步做完没有、用了多久，第一步时不显示
	const TSharedRef<SWidget> Footer = SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 6.0f, 0.0f)
		[
			MakeDot([StateRef]() { return StateRef->Banner.bPrevOk ? SuccessColor : FailureColor; }, 6.0f)
		]
		+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text_Lambda([StateRef]()
			{
				const FGameTestStepBanner& Banner = StateRef->Banner;
				return FText::FromString(FString::Printf(TEXT("上一步 %s · %s"), *Banner.PrevTitle, *FormatSeconds(Banner.PrevMs / 1000.0)));
			})
			.Font_Lambda(FontOf(8, false))
			.ColorAndOpacity(FaintColor)
		];
	auto FooterVisible = [StateRef]() { return StateRef->Banner.PrevMs >= 0.0 ? EVisibility::HitTestInvisible : EVisibility::Collapsed; };

	return SNew(SBox)
		.WidthOverride_Lambda([StateRef]() { return FOptionalSize(WindowWidth * ClampScale(StateRef->Scale)); })
		[
			SNew(SVerticalBox)
			// 标题栏：把手、状态、场景名、总用时、按钮
			+ SVerticalBox::Slot().AutoHeight().Padding(10.0f, 6.0f, 8.0f, 6.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					MakeGrip()
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					StatusChip
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text_Lambda([StateRef]() { return FText::FromString(StateRef->Banner.RunName.IsEmpty() ? FString(TEXT("GameTest")) : StateRef->Banner.RunName); })
					.Font_Lambda(FontOf(9, false))
					.ColorAndOpacity(DetailColor)
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text_Lambda([StateRef]()
					{
						// 跑完后停在最后一步完成的时刻，不再往上走
						const FGameTestStepBanner& Banner = StateRef->Banner;
						const double End = ActiveFlow() != nullptr ? GameTestClock::Now() : Banner.StepStartedAt + FMath::Max(0.0, Banner.PrevMs / 1000.0);
						return FText::FromString(Banner.RunStartedAt > 0.0 ? FString::Printf(TEXT("用时 %s"), *FormatClock(End - Banner.RunStartedAt)) : FString());
					})
					.Font_Lambda(FontOf(9, false))
					.ColorAndOpacity(FaintColor)
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					Buttons
				]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				MakeRule()
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(12.0f, 10.0f, 12.0f, 12.0f)
			[
				Body
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SBox).Visibility_Lambda(FooterVisible) [ MakeRule() ]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(12.0f, 6.0f, 12.0f, 7.0f)
			[
				SNew(SBox).Visibility_Lambda(FooterVisible) [ Footer ]
			]
		];
}
