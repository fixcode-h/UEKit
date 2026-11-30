// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Overlay/GameTestRunOverlay.h"
#include "Core/GameTestRunner.h"
#include "Observe/Overlay/GameTestClickMark.h"

#include "Brushes/SlateColorBrush.h"
#include "Components/Widget.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Fonts/FontMeasure.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateLayoutTransform.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/CoreStyle.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SViewport.h"

namespace GameTestRunOverlayImpl
{
	/** 最后一步之后还留多久：run 结束时不会「啪」地消失，让人来得及看最后一眼。 */
	constexpr double BoxLingerSeconds = 2.5;
	/** 点击标记留多久（波纹本身 0.7 秒扩散完，十字圈再留一会儿）。 */
	constexpr double ClickLingerSeconds = 1.5;
	constexpr double RippleSeconds = 0.7;
	/** 最后这段时间里淡出。 */
	constexpr double FadeSeconds = 0.6;
	/** 盖在游戏自己的 UMG 之上（UMG 的 zOrder 通常是个位数）；面板的 gt.highlight 是 1001，在它上面。 */
	constexpr int32 OverlayZOrder = 1000;
	/** 规则太长时截断：标签只是给人对一眼，完整的在报告里。 */
	constexpr int32 MaxRuleChars = 90;
	/** 横幅第二行（步骤说明）最多多少字。 */
	constexpr int32 MaxDetailChars = 100;

	const FLinearColor RunningColor(1.0f, 0.78f, 0.22f, 1.0f);
	const FLinearColor SuccessColor(0.35f, 1.0f, 0.45f, 1.0f);
	const FLinearColor FailureColor(1.0f, 0.35f, 0.35f, 1.0f);
	const FLinearColor ClickColor(0.25f, 0.82f, 1.0f, 1.0f);
	const FLinearColor CodeClickColor(0.78f, 0.55f, 1.0f, 1.0f);
	const FLinearColor LabelBackColor(0.03f, 0.04f, 0.06f, 0.8f);
	const FLinearColor LabelTextColor(0.95f, 0.96f, 0.98f, 1.0f);
	const FLinearColor LabelDimColor(0.72f, 0.76f, 0.82f, 1.0f);

	/** 截证据图时 > 0：覆盖层不画。 */
	int32 GRunOverlayHideDepth = 0;

	/** 要画的东西。和覆盖层共享所有权：视口可能比持有者活得久（PIE 停了没来得及摘），再画时读的仍是活着的数据。 */
	struct FPaint
	{
		double Now = 0.0;

		bool bBox = false;
		/** 正在画的是执行器的第几个 touch：成败只跟着这一个走。 */
		int64 TouchSerial = 0;
		/** 控件还活着时每帧按它此刻的几何画（列表滚动、动画也跟得住）；没了按碰的时候记下的矩形。 */
		TWeakObjectPtr<UWidget> Widget;
		/** 碰的时候的矩形，屏幕绝对坐标。 */
		FVector2D BoxMin = FVector2D::ZeroVector;
		FVector2D BoxMax = FVector2D::ZeroVector;
		bool bBoxHasRect = false;
		FGameTestTouch::EState State = FGameTestTouch::EState::Running;
		FString StepText;
		FString WidgetText;
		FString RuleText;
		double BoxUntil = 0.0;

		/** 视口中上方的「正在执行」横幅。 */
		bool bBanner = false;
		FString BannerRun;
		FString BannerStep;
		FString BannerDetail;
		FGameTestTouch::EState BannerState = FGameTestTouch::EState::Running;
		double BannerUntil = 0.0;

		bool bClick = false;
		/** 屏幕绝对坐标。 */
		FVector2D Click = FVector2D::ZeroVector;
		GameTestClickMark::EKind Kind = GameTestClickMark::EKind::Virtual;
		double ClickAt = 0.0;
		double ClickUntil = 0.0;
	};

	float FadeAlpha(double InUntil, double InNow)
	{
		return static_cast<float>(FMath::Clamp((InUntil - InNow) / FadeSeconds, 0.0, 1.0));
	}

	FLinearColor WithAlpha(const FLinearColor& InColor, float InAlpha)
	{
		FLinearColor Out = InColor;
		Out.A *= InAlpha;
		return Out;
	}

	const FSlateBrush* WhiteBrush()
	{
		static const FSlateColorBrush Brush(FLinearColor::White);
		return &Brush;
	}

	FVector2D MeasureText(const FString& InText, const FSlateFontInfo& InFont)
	{
		if (!FSlateApplication::IsInitialized() || FSlateApplication::Get().GetRenderer() == nullptr)
		{
			return FVector2D(InText.Len() * 7.0, 14.0);
		}
		const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		return FVector2D(Measure->Measure(InText, InFont));
	}

	/** 画一个空心圆（折线近似）。 */
	void DrawCircle(FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FPaintGeometry& InPaintGeometry, const FVector2D& InCenter, double InRadius, const FLinearColor& InColor, float InThickness)
	{
		constexpr int32 Segments = 28;
		TArray<FVector2D> Points;
		Points.Reserve(Segments + 1);
		for (int32 Index = 0; Index <= Segments; ++Index)
		{
			const double Angle = 2.0 * PI * Index / Segments;
			Points.Add(InCenter + FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * InRadius);
		}
		FSlateDrawElement::MakeLines(OutDrawElements, InLayerId, InPaintGeometry, Points, ESlateDrawEffect::None, InColor, /*bAntialias=*/true, InThickness);
	}

	/** 标签里的一行字。 */
	struct FLabelLine
	{
		FString Text;
		FSlateFontInfo Font;
		FLinearColor Color;
	};

	/** 标签块：深色底 + 左边一条状态色，一行一行往下写。 */
	void DrawLabel(FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FGeometry& InGeometry, const TArray<FLabelLine>& InLines, const FVector2D& InAt, const FLinearColor& InAccent, float InAlpha)
	{
		constexpr double PadX = 8.0;
		constexpr double PadY = 4.0;
		constexpr double Accent = 3.0;
		double Width = 0.0;
		double Height = 0.0;
		TArray<FVector2D> Sizes;
		for (const FLabelLine& Line : InLines)
		{
			const FVector2D Size = MeasureText(Line.Text, Line.Font);
			Sizes.Add(Size);
			Width = FMath::Max(Width, Size.X);
			Height += Size.Y;
		}
		const FVector2D BoxSize(Width + PadX * 2.0 + Accent, Height + PadY * 2.0);
		FSlateDrawElement::MakeBox(OutDrawElements, InLayerId, InGeometry.ToPaintGeometry(BoxSize, FSlateLayoutTransform(InAt)), WhiteBrush(), ESlateDrawEffect::None, WithAlpha(LabelBackColor, InAlpha));
		FSlateDrawElement::MakeBox(OutDrawElements, InLayerId + 1, InGeometry.ToPaintGeometry(FVector2D(Accent, BoxSize.Y), FSlateLayoutTransform(InAt)), WhiteBrush(), ESlateDrawEffect::None, WithAlpha(InAccent, InAlpha));
		double Y = InAt.Y + PadY;
		for (int32 Index = 0; Index < InLines.Num(); ++Index)
		{
			const FVector2D TextAt(InAt.X + Accent + PadX, Y);
			FSlateDrawElement::MakeText(OutDrawElements, InLayerId + 1, InGeometry.ToPaintGeometry(Sizes[Index], FSlateLayoutTransform(TextAt)), InLines[Index].Text, InLines[Index].Font, ESlateDrawEffect::None, WithAlpha(InLines[Index].Color, InAlpha));
			Y += Sizes[Index].Y;
		}
	}

	/** 标签块的大小（先量出来才能决定放框上面还是下面）。 */
	FVector2D LabelSize(const TArray<FLabelLine>& InLines)
	{
		double Width = 0.0;
		double Height = 0.0;
		for (const FLabelLine& Line : InLines)
		{
			const FVector2D Size = MeasureText(Line.Text, Line.Font);
			Width = FMath::Max(Width, Size.X);
			Height += Size.Y;
		}
		return FVector2D(Width + 8.0 * 2.0 + 3.0, Height + 4.0 * 2.0);
	}

	/**
	 * 画的那一层。所有坐标都是屏幕绝对坐标（控件的 GetAbsolutePosition、鼠标事件的屏幕位置同一套），
	 * 画之前过一遍 `AbsoluteToLocal`：它同时消掉窗口平移和 DPI 缩放，和面板的 gt.highlight、条目预览一样。
	 */
	class SGameTestRunOverlay : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SGameTestRunOverlay) {}
			SLATE_ARGUMENT(TSharedPtr<FPaint>, Paint)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Paint = InArgs._Paint;
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			// 尺寸由外层 SOverlay 铺满决定，本层只负责画。
			return FVector2D::ZeroVector;
		}

		virtual int32 OnPaint(const FPaintArgs& InArgs, const FGeometry& InAllottedGeometry, const FSlateRect& InMyCullingRect, FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FWidgetStyle& InWidgetStyle, const bool bInParentEnabled) const override
		{
			const FPaint* Data = Paint.Get();
			if (Data == nullptr || GRunOverlayHideDepth > 0)
			{
				return InLayerId;
			}
			if (Data->bBox)
			{
				PaintBox(*Data, InAllottedGeometry, OutDrawElements, InLayerId);
			}
			if (Data->bBanner)
			{
				PaintBanner(*Data, InAllottedGeometry, OutDrawElements, InLayerId + 6);
			}
			if (Data->bClick)
			{
				PaintClick(*Data, InAllottedGeometry, OutDrawElements, InLayerId + 3);
			}
			return InLayerId + 9;
		}

	private:
		/** 视口中上方：这次 run 的名字（小字）、当前是第几步（粗体）、步骤说明或规则（小字）。左边一条颜色：做着黄、成功绿、失败红。 */
		static void PaintBanner(const FPaint& InData, const FGeometry& InGeometry, FSlateWindowElementList& OutDrawElements, int32 InLayerId)
		{
			const float Alpha = FadeAlpha(InData.BannerUntil, InData.Now);
			const FLinearColor Color = InData.BannerState == FGameTestTouch::EState::Succeeded ? SuccessColor
				: InData.BannerState == FGameTestTouch::EState::Failed ? FailureColor : RunningColor;
			TArray<FLabelLine> Lines;
			Lines.Add({ InData.BannerRun.IsEmpty() ? FString(TEXT("GameTest")) : FString::Printf(TEXT("GameTest · %s"), *InData.BannerRun), FCoreStyle::GetDefaultFontStyle(TEXT("Regular"), 8), LabelDimColor });
			Lines.Add({ InData.BannerStep, FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 12), LabelTextColor });
			if (!InData.BannerDetail.IsEmpty())
			{
				Lines.Add({ InData.BannerDetail, FCoreStyle::GetDefaultFontStyle(TEXT("Regular"), 9), LabelDimColor });
			}
			const FVector2D Size = LabelSize(Lines);
			const FVector2D Local = FVector2D(InGeometry.GetLocalSize());
			const FVector2D At(FMath::Max(0.0, (Local.X - Size.X) * 0.5), 12.0);
			DrawLabel(OutDrawElements, InLayerId, InGeometry, Lines, At, Color, Alpha);
		}

		static void PaintBox(const FPaint& InData, const FGeometry& InGeometry, FSlateWindowElementList& OutDrawElements, int32 InLayerId)
		{
			FVector2D AbsMin = InData.BoxMin;
			FVector2D AbsMax = InData.BoxMax;
			bool bHasRect = InData.bBoxHasRect;
			const UWidget* Widget = InData.Widget.Get();
			if (Widget != nullptr && Widget->GetCachedWidget().IsValid())
			{
				const FGeometry& Cached = Widget->GetCachedGeometry();
				AbsMin = FVector2D(Cached.GetAbsolutePosition());
				AbsMax = AbsMin + FVector2D(Cached.GetAbsoluteSize());
				bHasRect = AbsMax.X - AbsMin.X >= 1.0 && AbsMax.Y - AbsMin.Y >= 1.0;
			}
			if (!bHasRect)
			{
				return;
			}

			const float Alpha = FadeAlpha(InData.BoxUntil, InData.Now);
			const FLinearColor Color = InData.State == FGameTestTouch::EState::Succeeded ? SuccessColor
				: InData.State == FGameTestTouch::EState::Failed ? FailureColor : RunningColor;
			const FVector2D Min = FVector2D(InGeometry.AbsoluteToLocal(AbsMin));
			const FVector2D Max = FVector2D(InGeometry.AbsoluteToLocal(AbsMax));

			// 框里铺一层很淡的底色：小控件只描边时不好找
			FSlateDrawElement::MakeBox(OutDrawElements, InLayerId, InGeometry.ToPaintGeometry(Max - Min, FSlateLayoutTransform(Min)), WhiteBrush(), ESlateDrawEffect::None, WithAlpha(Color, 0.12f * Alpha));
			const TArray<FVector2D> Outline = { FVector2D(Min.X, Min.Y), FVector2D(Max.X, Min.Y), FVector2D(Max.X, Max.Y), FVector2D(Min.X, Max.Y), FVector2D(Min.X, Min.Y) };
			FSlateDrawElement::MakeLines(OutDrawElements, InLayerId, InGeometry.ToPaintGeometry(), Outline, ESlateDrawEffect::None, WithAlpha(Color, Alpha), /*bAntialias=*/true, /*Thickness=*/2.5f);

			TArray<FLabelLine> Lines;
			Lines.Add({ InData.StepText, FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 10), LabelTextColor });
			if (!InData.WidgetText.IsEmpty())
			{
				Lines.Add({ InData.WidgetText, FCoreStyle::GetDefaultFontStyle(TEXT("Regular"), 9), LabelTextColor });
			}
			if (!InData.RuleText.IsEmpty())
			{
				Lines.Add({ InData.RuleText, FCoreStyle::GetDefaultFontStyle(TEXT("Regular"), 9), LabelDimColor });
			}
			// 默认放在框的正上方；上面放不下放下面，左右不出视口
			const FVector2D Size = LabelSize(Lines);
			const FVector2D Local = FVector2D(InGeometry.GetLocalSize());
			FVector2D At(Min.X, Min.Y - Size.Y - 3.0);
			if (At.Y < 0.0)
			{
				At.Y = Max.Y + 3.0;
			}
			At.Y = FMath::Clamp(At.Y, 0.0, FMath::Max(0.0, Local.Y - Size.Y));
			At.X = FMath::Clamp(At.X, 0.0, FMath::Max(0.0, Local.X - Size.X));
			DrawLabel(OutDrawElements, InLayerId + 1, InGeometry, Lines, At, Color, Alpha);
		}

		static void PaintClick(const FPaint& InData, const FGeometry& InGeometry, FSlateWindowElementList& OutDrawElements, int32 InLayerId)
		{
			const float Alpha = FadeAlpha(InData.ClickUntil, InData.Now);
			const FLinearColor Color = InData.Kind == GameTestClickMark::EKind::Code ? CodeClickColor : ClickColor;
			const FVector2D Center = FVector2D(InGeometry.AbsoluteToLocal(InData.Click));
			const FPaintGeometry Whole = InGeometry.ToPaintGeometry();

			// 十字圈：圈 + 四条短线 + 中心点，准星一样指着点下去的位置
			DrawCircle(OutDrawElements, InLayerId, Whole, Center, 9.0, WithAlpha(Color, Alpha), 2.0f);
			const FVector2D Arms[4][2] = {
				{ FVector2D(-15.0, 0.0), FVector2D(-5.0, 0.0) }, { FVector2D(5.0, 0.0), FVector2D(15.0, 0.0) },
				{ FVector2D(0.0, -15.0), FVector2D(0.0, -5.0) }, { FVector2D(0.0, 5.0), FVector2D(0.0, 15.0) },
			};
			for (const FVector2D (&Arm)[2] : Arms)
			{
				const TArray<FVector2D> Line = { Center + Arm[0], Center + Arm[1] };
				FSlateDrawElement::MakeLines(OutDrawElements, InLayerId, Whole, Line, ESlateDrawEffect::None, WithAlpha(Color, Alpha), true, 2.0f);
			}
			FSlateDrawElement::MakeBox(OutDrawElements, InLayerId, InGeometry.ToPaintGeometry(FVector2D(4.0, 4.0), FSlateLayoutTransform(Center - FVector2D(2.0, 2.0))), WhiteBrush(), ESlateDrawEffect::None, WithAlpha(Color, Alpha));

			// 波纹：点下去那一刻往外扩一圈，一眼看到「刚点了这里」
			const double Ripple = (InData.Now - InData.ClickAt) / RippleSeconds;
			if (Ripple >= 0.0 && Ripple < 1.0)
			{
				DrawCircle(OutDrawElements, InLayerId, Whole, Center, 9.0 + 28.0 * Ripple, WithAlpha(Color, static_cast<float>(1.0 - Ripple) * Alpha), 2.5f);
			}

			TArray<FLabelLine> Lines;
			Lines.Add({ GameTestClickMark::KindText(InData.Kind), FCoreStyle::GetDefaultFontStyle(TEXT("Regular"), 8), LabelTextColor });
			DrawLabel(OutDrawElements, InLayerId + 1, InGeometry, Lines, Center + FVector2D(14.0, 10.0), Color, Alpha);
		}

		TSharedPtr<FPaint> Paint;
	};

	/** WBP 的类名去掉 _C，给人看。 */
	FString FriendlyClassName(const UObject& InObject)
	{
		FString Name = InObject.GetClass()->GetName();
		Name.RemoveFromEnd(TEXT("_C"));
		return Name;
	}

	/** 点在不在游戏视口里：编辑器动作也会发虚拟点击，点在别的窗口上的不往游戏画面上画。 */
	bool IsInViewport(UGameViewportClient& InViewport, const FVector2D& InScreen)
	{
		const TSharedPtr<SViewport> Widget = InViewport.GetGameViewportWidget();
		if (!Widget.IsValid())
		{
			return false;
		}
		const FGeometry& Geometry = Widget->GetCachedGeometry();
		const FVector2D Min = FVector2D(Geometry.GetAbsolutePosition());
		const FVector2D Max = Min + FVector2D(Geometry.GetAbsoluteSize());
		return InScreen.X >= Min.X && InScreen.Y >= Min.Y && InScreen.X <= Max.X && InScreen.Y <= Max.Y;
	}
}

struct FGameTestRunOverlay::FHolder
{
	/** 加进视口的那一层：外层 SOverlay 负责铺满，内层只画。 */
	TSharedPtr<SWidget> Overlay;
	/** 加在哪个视口上：摘的时候只从这个视口摘，视口换了（新的 PIE）不会摘错。 */
	TWeakObjectPtr<UGameViewportClient> Viewport;
	TSharedRef<GameTestRunOverlayImpl::FPaint> Paint = MakeShared<GameTestRunOverlayImpl::FPaint>();
};

FGameTestRunOverlay::FGameTestRunOverlay()
{
	// 之前的点击（上一次 run、录制……）已经过去了，不在新的覆盖层上补画
	SeenClickSerial = GameTestClickMark::Last().Serial;
}

FGameTestRunOverlay::~FGameTestRunOverlay()
{
	Clear();
}

FGameTestRunOverlay::FHideScope::FHideScope()
{
	++GameTestRunOverlayImpl::GRunOverlayHideDepth;
}

FGameTestRunOverlay::FHideScope::~FHideScope()
{
	--GameTestRunOverlayImpl::GRunOverlayHideDepth;
}

void FGameTestRunOverlay::SetEnabled(bool bInEnabled)
{
	bEnabled = bInEnabled;
	if (!bEnabled)
	{
		Clear();
	}
}

void FGameTestRunOverlay::Clear()
{
	if (Holder.IsValid())
	{
		// 只从当初加上去的那个视口摘；它已经没了（PIE 停了）就不用摘，层跟着视口一起释放。
		if (UGameViewportClient* Viewport = Holder->Viewport.Get())
		{
			if (Holder->Overlay.IsValid())
			{
				Viewport->RemoveViewportWidgetContent(Holder->Overlay.ToSharedRef());
			}
		}
		// 先把画的数据清掉：万一层还挂在别处，也不再画。
		Holder->Paint->bBox = false;
		Holder->Paint->bClick = false;
		Holder->Paint->bBanner = false;
	}
	Holder.Reset();
}

void FGameTestRunOverlay::Tick(const FGameTestTouch& InTouch, const FGameTestStepBanner& InBanner, bool bInRunBusy, double InNowSeconds)
{
	using namespace GameTestRunOverlayImpl;

	const GameTestClickMark::FMark& Click = GameTestClickMark::Last();
	const bool bNewTouch = InTouch.Serial > 0 && InTouch.Serial != SeenTouchSerial && InTouch.Widget.IsValid();
	const bool bNewClick = Click.Serial > 0 && Click.Serial != SeenClickSerial;
	const bool bNewBanner = InBanner.Serial > 0 && InBanner.Serial != SeenBannerSerial && bInRunBusy;
	// 关着时也记下看过了：再打开时不补画之前的
	SeenTouchSerial = InTouch.Serial;
	SeenClickSerial = Click.Serial;
	SeenBannerSerial = InBanner.Serial;

	UGameViewportClient* Viewport = GEngine != nullptr ? GEngine->GameViewport : nullptr;
	if (!bEnabled || Viewport == nullptr)
	{
		// 没有游戏视口（编辑器没起 PIE、命令行、无头）：没什么可画的，静默跳过——这层是给人眼看的，不该让任何一步因此失败。
		Clear();
		return;
	}
	if (Holder.IsValid() && Holder->Viewport.Get() != Viewport)
	{
		// 视口换了（PIE 停了又起）：旧层跟着旧视口走，这里重建。
		Clear();
	}

	const bool bClickHere = bNewClick && IsInViewport(*Viewport, Click.Screen);
	if (!Holder.IsValid() && (bNewTouch || bClickHere || bNewBanner))
	{
		Holder = MakeUnique<FHolder>();
		// HitTestInvisible：画的东西不能挡住游戏自己的输入。
		Holder->Overlay = SNew(SOverlay)
			.Visibility(EVisibility::HitTestInvisible)
			+ SOverlay::Slot()
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			[
				SNew(SGameTestRunOverlay).Paint(Holder->Paint)
			];
		Viewport->AddViewportWidgetContent(Holder->Overlay.ToSharedRef(), OverlayZOrder);
		Holder->Viewport = Viewport;
	}
	if (!Holder.IsValid())
	{
		return;
	}

	FPaint& Paint = *Holder->Paint;
	Paint.Now = InNowSeconds;
	if (bNewTouch)
	{
		UWidget* Widget = InTouch.Widget.Get();
		Paint.bBox = true;
		Paint.TouchSerial = InTouch.Serial;
		Paint.Widget = InTouch.Widget;
		Paint.BoxMin = InTouch.Min;
		Paint.BoxMax = InTouch.Max;
		Paint.bBoxHasRect = InTouch.bHasRect;
		Paint.StepText = InTouch.StepText;
		Paint.WidgetText = Widget != nullptr ? FString::Printf(TEXT("%s（%s）"), *Widget->GetName(), *FriendlyClassName(*Widget)) : FString();
		Paint.RuleText = InTouch.Rule.IsEmpty() ? FString() : FString::Printf(TEXT("规则：%s"), *InTouch.Rule.Left(MaxRuleChars));
		if (InTouch.Rule.Len() > MaxRuleChars)
		{
			Paint.RuleText += TEXT("…");
		}
		Paint.BoxUntil = InNowSeconds + BoxLingerSeconds;
	}
	if (Paint.bBox && InTouch.Serial == Paint.TouchSerial)
	{
		// 成败跟着执行器走：做着是黄、做完变绿或红
		Paint.State = InTouch.State;
		if (InTouch.State == FGameTestTouch::EState::Running && bInRunBusy)
		{
			// 这一步还在等（界面没出来、按住没松）：框一直留着，不在等的中途淡掉
			Paint.BoxUntil = FMath::Max(Paint.BoxUntil, InNowSeconds + BoxLingerSeconds);
		}
	}
	if (bNewBanner)
	{
		Paint.bBanner = true;
		Paint.BannerRun = InBanner.RunName;
		Paint.BannerStep = InBanner.StepText;
		Paint.BannerDetail = InBanner.Detail.Left(MaxDetailChars).Replace(TEXT("\n"), TEXT(" "));
		if (InBanner.Detail.Len() > MaxDetailChars)
		{
			Paint.BannerDetail += TEXT("…");
		}
	}
	if (Paint.bBanner)
	{
		// 成败跟着执行器走；run 还在跑就一直显示（步骤之间的间隔里也留着上一步），跑完再留 2.5 秒淡出
		Paint.BannerState = InBanner.State;
		if (bInRunBusy)
		{
			Paint.BannerUntil = InNowSeconds + BoxLingerSeconds;
		}
	}
	if (bClickHere)
	{
		Paint.bClick = true;
		Paint.Click = Click.Screen;
		Paint.Kind = Click.Kind;
		Paint.ClickAt = InNowSeconds;
		Paint.ClickUntil = InNowSeconds + ClickLingerSeconds;
	}

	if (Paint.bBox && InNowSeconds > Paint.BoxUntil)
	{
		Paint.bBox = false;
	}
	if (Paint.bClick && InNowSeconds > Paint.ClickUntil)
	{
		Paint.bClick = false;
	}
	if (Paint.bBanner && InNowSeconds > Paint.BannerUntil)
	{
		Paint.bBanner = false;
	}
	if (!Paint.bBox && !Paint.bClick && !Paint.bBanner)
	{
		// 都画完了就摘掉：覆盖层只在「还有东西可看」的时候存在。
		Clear();
		return;
	}
	if (Holder->Overlay.IsValid())
	{
		// 控件可能在动、波纹在扩散：每帧重画。
		Holder->Overlay->Invalidate(EInvalidateWidgetReason::Paint);
	}
}
