// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Overlay/GameTestRunOverlay.h"
#include "Core/GameTestRunner.h"
#include "Observe/Overlay/GameTestClickMark.h"
#include "Float/GameTestFloatStyle.h"
#include "Observe/Overlay/GameTestRunWindow.h"
#include "Observe/Overlay/GameTestWidgetOutline.h"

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
	/** 横幅说明行先按字数粗截（免得量很长的字），再按横幅宽度精确截断。 */
	constexpr int32 MaxDetailChars = 200;
	/** 横幅最宽占视口多少：说明太长时在这个宽度上截断加「…」，不再被视口边缘裁掉。 */
	constexpr double BannerMaxWidthRatio = 0.9;

	// 成败色和运行窗共用一套
	using GameTestFloatStyle::RunningColor;
	using GameTestFloatStyle::SuccessColor;
	using GameTestFloatStyle::FailureColor;
	const FLinearColor ClickColor(0.25f, 0.82f, 1.0f, 1.0f);
	const FLinearColor CodeClickColor(0.78f, 0.55f, 1.0f, 1.0f);
	// 2.13.3：底色更不透明、次要文字更亮——游戏画面亮的时候原来的灰字看不清（用户反馈）
	const FLinearColor LabelBackColor(0.02f, 0.025f, 0.035f, 0.9f);
	const FLinearColor LabelTextColor(1.0f, 1.0f, 1.0f, 1.0f);
	const FLinearColor LabelDimColor(0.84f, 0.87f, 0.92f, 1.0f);

	/** 截证据图时 > 0：覆盖层不画。 */
	int32 GRunOverlayHideDepth = 0;

	/** 要画的东西。和覆盖层共享所有权：视口可能比持有者活得久（PIE 停了没来得及摘），再画时读的仍是活着的数据。 */
	struct FPaint
	{
		double Now = 0.0;
		/** 运行配置 overlayScale：标注整体放大倍数（字、边距、准星一起）。 */
		float UserScale = 1.0f;
		/** 步骤横幅在运行窗里显示（运行配置 stepWindow，默认）：视口里不再画横幅。 */
		bool bBannerInWindow = false;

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

	/**
	 * 本层坐标里 1 个单位要画多大。视口小（编辑器里的 PIE 视口）时 UMG 的 DPI 缩放会把这一层整体缩小，
	 * 字跟着变成几个像素看不清（用户 2026-12-01 反馈）：缩放小于 1 时抵消掉，保证至少按屏幕像素的原大画；
	 * 高 DPI 屏（缩放大于 1）照常跟着放大。再乘运行配置的 overlayScale。
	 */
	double DrawScale(const FGeometry& InGeometry, float InUserScale)
	{
		const double GeometryScale = FMath::Max(0.01, static_cast<double>(InGeometry.GetAccumulatedLayoutTransform().GetScale()));
		return FMath::Max(1.0, 1.0 / GeometryScale) * FMath::Clamp(static_cast<double>(InUserScale), 0.5, 3.0);
	}

	FSlateFontInfo OverlayFont(bool bInBold, double InSize, double InScale)
	{
		return FCoreStyle::GetDefaultFontStyle(bInBold ? TEXT("Bold") : TEXT("Regular"), static_cast<float>(InSize * InScale));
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

	/** 一行字放不下 InMaxWidth 时从尾部截掉、加「…」（二分找能放下的最长前缀）。 */
	FString FitText(const FString& InText, const FSlateFontInfo& InFont, double InMaxWidth)
	{
		if (InMaxWidth <= 0.0 || MeasureText(InText, InFont).X <= InMaxWidth)
		{
			return InText;
		}
		int32 Low = 0;
		int32 High = InText.Len();
		while (Low < High)
		{
			const int32 Mid = (Low + High + 1) / 2;
			if (MeasureText(InText.Left(Mid) + TEXT("…"), InFont).X <= InMaxWidth)
			{
				Low = Mid;
			}
			else
			{
				High = Mid - 1;
			}
		}
		return InText.Left(Low) + TEXT("…");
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
	void DrawLabel(FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FGeometry& InGeometry, const TArray<FLabelLine>& InLines, const FVector2D& InAt, const FLinearColor& InAccent, float InAlpha, double InScale)
	{
		const double PadX = 10.0 * InScale;
		const double PadY = 6.0 * InScale;
		const double Accent = 4.0 * InScale;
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
	FVector2D LabelSize(const TArray<FLabelLine>& InLines, double InScale)
	{
		double Width = 0.0;
		double Height = 0.0;
		for (const FLabelLine& Line : InLines)
		{
			const FVector2D Size = MeasureText(Line.Text, Line.Font);
			Width = FMath::Max(Width, Size.X);
			Height += Size.Y;
		}
		return FVector2D(Width + (10.0 * 2.0 + 4.0) * InScale, Height + 6.0 * 2.0 * InScale);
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
			if (Data->bBanner && !Data->bBannerInWindow)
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
			const double K = DrawScale(InGeometry, InData.UserScale);
			const FVector2D Local = FVector2D(InGeometry.GetLocalSize());
			// 字宽上限：横幅最宽占视口 90%，减掉左右边距和色条
			const double MaxText = Local.X * BannerMaxWidthRatio - (10.0 * 2.0 + 4.0) * K;
			TArray<FLabelLine> Lines;
			const FSlateFontInfo RunFont = OverlayFont(false, 11.0, K);
			const FSlateFontInfo StepFont = OverlayFont(true, 18.0, K);
			const FSlateFontInfo DetailFont = OverlayFont(false, 13.0, K);
			Lines.Add({ FitText(InData.BannerRun.IsEmpty() ? FString(TEXT("GameTest")) : FString::Printf(TEXT("GameTest · %s"), *InData.BannerRun), RunFont, MaxText), RunFont, LabelDimColor });
			Lines.Add({ FitText(InData.BannerStep, StepFont, MaxText), StepFont, LabelTextColor });
			if (!InData.BannerDetail.IsEmpty())
			{
				Lines.Add({ FitText(InData.BannerDetail, DetailFont, MaxText), DetailFont, LabelDimColor });
			}
			const FVector2D Size = LabelSize(Lines, K);
			const FVector2D At(FMath::Max(0.0, (Local.X - Size.X) * 0.5), 12.0 * K);
			DrawLabel(OutDrawElements, InLayerId, InGeometry, Lines, At, Color, Alpha, K);
		}

		static void PaintBox(const FPaint& InData, const FGeometry& InGeometry, FSlateWindowElementList& OutDrawElements, int32 InLayerId)
		{
			// 控件还在画就按它此刻的几何框（和面板控件树的描边 gt.highlight 同一套算法）；控件已经没了（点完关掉的弹窗）用记下的矩形
			FVector2D Min;
			FVector2D Max;
			if (!GameTestWidgetOutline::LocalRect(InData.Widget.Get(), InGeometry, Min, Max))
			{
				if (!InData.bBoxHasRect)
				{
					return;
				}
				GameTestWidgetOutline::AbsoluteToLocal(InGeometry, InData.BoxMin, InData.BoxMax, Min, Max);
			}

			const float Alpha = FadeAlpha(InData.BoxUntil, InData.Now);
			const double K = DrawScale(InGeometry, InData.UserScale);
			const FLinearColor Color = InData.State == FGameTestTouch::EState::Succeeded ? SuccessColor
				: InData.State == FGameTestTouch::EState::Failed ? FailureColor : RunningColor;

			// 框里铺一层很淡的底色：小控件只描边时不好找
			FSlateDrawElement::MakeBox(OutDrawElements, InLayerId, InGeometry.ToPaintGeometry(Max - Min, FSlateLayoutTransform(Min)), WhiteBrush(), ESlateDrawEffect::None, WithAlpha(Color, 0.12f * Alpha));
			GameTestWidgetOutline::Draw(OutDrawElements, InLayerId, InGeometry, Min, Max, WithAlpha(Color, Alpha), static_cast<float>(3.0 * K));

			TArray<FLabelLine> Lines;
			const FVector2D Local = FVector2D(InGeometry.GetLocalSize());
			const double MaxText = Local.X * BannerMaxWidthRatio - (10.0 * 2.0 + 4.0) * K;
			const FSlateFontInfo StepFont = OverlayFont(true, 13.0, K);
			const FSlateFontInfo InfoFont = OverlayFont(false, 12.0, K);
			Lines.Add({ FitText(InData.StepText, StepFont, MaxText), StepFont, LabelTextColor });
			if (!InData.WidgetText.IsEmpty())
			{
				Lines.Add({ FitText(InData.WidgetText, InfoFont, MaxText), InfoFont, LabelTextColor });
			}
			if (!InData.RuleText.IsEmpty())
			{
				Lines.Add({ FitText(InData.RuleText, InfoFont, MaxText), InfoFont, LabelDimColor });
			}
			// 默认放在框的正上方；上面放不下放下面，左右不出视口
			const FVector2D Size = LabelSize(Lines, K);
			FVector2D At(Min.X, Min.Y - Size.Y - 3.0 * K);
			if (At.Y < 0.0)
			{
				At.Y = Max.Y + 3.0 * K;
			}
			At.Y = FMath::Clamp(At.Y, 0.0, FMath::Max(0.0, Local.Y - Size.Y));
			At.X = FMath::Clamp(At.X, 0.0, FMath::Max(0.0, Local.X - Size.X));
			DrawLabel(OutDrawElements, InLayerId + 1, InGeometry, Lines, At, Color, Alpha, K);
		}

		static void PaintClick(const FPaint& InData, const FGeometry& InGeometry, FSlateWindowElementList& OutDrawElements, int32 InLayerId)
		{
			const float Alpha = FadeAlpha(InData.ClickUntil, InData.Now);
			const FLinearColor Color = InData.Kind == GameTestClickMark::EKind::Code ? CodeClickColor : ClickColor;
			const FVector2D Center = FVector2D(InGeometry.AbsoluteToLocal(InData.Click));
			const FPaintGeometry Whole = InGeometry.ToPaintGeometry();

			const double K = DrawScale(InGeometry, InData.UserScale);
			const float Thick = static_cast<float>(2.5 * K);

			// 十字圈：圈 + 四条短线 + 中心点，准星一样指着点下去的位置
			DrawCircle(OutDrawElements, InLayerId, Whole, Center, 11.0 * K, WithAlpha(Color, Alpha), Thick);
			const FVector2D Arms[4][2] = {
				{ FVector2D(-18.0, 0.0), FVector2D(-6.0, 0.0) }, { FVector2D(6.0, 0.0), FVector2D(18.0, 0.0) },
				{ FVector2D(0.0, -18.0), FVector2D(0.0, -6.0) }, { FVector2D(0.0, 6.0), FVector2D(0.0, 18.0) },
			};
			for (const FVector2D (&Arm)[2] : Arms)
			{
				const TArray<FVector2D> Line = { Center + Arm[0] * K, Center + Arm[1] * K };
				FSlateDrawElement::MakeLines(OutDrawElements, InLayerId, Whole, Line, ESlateDrawEffect::None, WithAlpha(Color, Alpha), true, Thick);
			}
			const FVector2D Dot(5.0 * K, 5.0 * K);
			FSlateDrawElement::MakeBox(OutDrawElements, InLayerId, InGeometry.ToPaintGeometry(Dot, FSlateLayoutTransform(Center - Dot * 0.5)), WhiteBrush(), ESlateDrawEffect::None, WithAlpha(Color, Alpha));

			// 波纹：点下去那一刻往外扩一圈，一眼看到「刚点了这里」
			const double Ripple = (InData.Now - InData.ClickAt) / RippleSeconds;
			if (Ripple >= 0.0 && Ripple < 1.0)
			{
				DrawCircle(OutDrawElements, InLayerId, Whole, Center, (11.0 + 32.0 * Ripple) * K, WithAlpha(Color, static_cast<float>(1.0 - Ripple) * Alpha), static_cast<float>(3.0 * K));
			}

			TArray<FLabelLine> Lines;
			Lines.Add({ GameTestClickMark::KindText(InData.Kind), OverlayFont(false, 11.0, K), LabelTextColor });
			DrawLabel(OutDrawElements, InLayerId + 1, InGeometry, Lines, Center + FVector2D(16.0, 12.0) * K, Color, Alpha, K);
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
	if (RunWindow.IsValid())
	{
		RunWindow->Hide();
	}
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
	const bool bNewTouch = InTouch.Serial > 0 && InTouch.Serial != SeenTouchSerial && (InTouch.Widget.IsValid() || InTouch.bHasRect);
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
	Paint.UserScale = Scale;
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
	// 步骤横幅放进视口外的运行窗（stepWindow，默认）：和视口里的横幅同一份数据、同样的去留
	Paint.bBannerInWindow = bStepWindow;
	if (bStepWindow && Paint.bBanner)
	{
		if (!RunWindow.IsValid())
		{
			RunWindow = MakeShared<FGameTestRunWindow>();
		}
		FGameTestRunWindow::FState WindowState;
		WindowState.RunName = Paint.BannerRun;
		WindowState.StepText = Paint.BannerStep;
		WindowState.Detail = Paint.BannerDetail;
		WindowState.Result = Paint.BannerState;
		WindowState.Scale = Scale;
		RunWindow->Sync(WindowState);
	}
	else if (RunWindow.IsValid())
	{
		RunWindow->Hide();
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
