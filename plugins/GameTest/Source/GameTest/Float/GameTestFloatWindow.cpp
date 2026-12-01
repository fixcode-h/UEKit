// Copyright Epic Games, Inc. All Rights Reserved.

#include "Float/GameTestFloatWindow.h"

#include "Core/GameTestWorld.h"
#include "Float/GameTestFloatStyle.h"

#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/GenericApplication.h"
#include "InputCoreTypes.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

FGameTestFloatWindow::FGameTestFloatWindow(const FOptions& InOptions)
	: Options(InOptions)
{
}

bool FGameTestFloatWindow::Sync(const TFunction<TSharedRef<SWidget>()>& InBuildContent)
{
	UGameViewportClient* Current = GameTestWorld::FindGameViewport();
	if (Current != Viewport.Get() || !Window.IsValid())
	{
		Hide();
		if (Current == nullptr || !Open(Current, InBuildContent))
		{
			return false;
		}
	}
	FitToContent();
	FollowViewport();
	return true;
}

bool FGameTestFloatWindow::IsOpen() const
{
	return Window.IsValid();
}

void FGameTestFloatWindow::FitToContent()
{
	if (!Window.IsValid() || !Panel.IsValid())
	{
		return;
	}
	// 窗口大小自己按内容算：Slate 的自动尺寸窗口在一些机器上第一次建出来比内容高好几倍、之后也不缩回去，
	// 下面空一大片。这里每帧拿内容想要的大小（上一帧排版的结果）换成屏幕像素，差一个像素以上才改。
	const FVector2D Desired = FVector2D(Panel->GetDesiredSize());
	if (Desired.X <= 0.0 || Desired.Y <= 0.0)
	{
		return;
	}
	const double Scale = double(Window->GetDPIScaleFactor()) * double(FSlateApplication::Get().GetApplicationScale());
	const FVector2D Target(FMath::CeilToDouble(Desired.X * Scale), FMath::CeilToDouble(Desired.Y * Scale));
	const FVector2D CurrentSize = FVector2D(Window->GetSizeInScreen());
	if (FMath::Abs(Target.X - CurrentSize.X) > 1.0 || FMath::Abs(Target.Y - CurrentSize.Y) > 1.0)
	{
		Window->Resize(Target);
	}
}

bool FGameTestFloatWindow::Open(UGameViewportClient* InViewport, const TFunction<TSharedRef<SWidget>()>& InBuildContent)
{
	if (InViewport == nullptr || !FSlateApplication::IsInitialized())
	{
		return false;
	}
	// 父窗口取游戏视口所在的窗口：PIE 在关卡视口里时是编辑器主窗口，单独窗口 PIE / 独立游戏时是游戏窗口。
	// 做成它的子窗口：始终在它上面、跟着它最小化，父窗口关了（停止 PIE）子窗口一起关。
	TSharedPtr<SWindow> Parent;
	const TSharedPtr<SViewport> ViewportWidget = InViewport->GetGameViewportWidget();
	if (ViewportWidget.IsValid())
	{
		Parent = FSlateApplication::Get().FindWidgetWindow(ViewportWidget.ToSharedRef());
	}
	if (!Parent.IsValid())
	{
		Parent = InViewport->GetWindow();
	}
	if (!Parent.IsValid())
	{
		return false;
	}

	if (!Options.bRememberPlace)
	{
		bPlaced = false;
	}
	bDragging = false;
	const TSharedRef<SWindow> NewWindow = SNew(SWindow)
		.Title(FText::FromString(Options.Title))
		.Type(EWindowType::Normal)
		// 固定尺寸、由 FitToContent 按内容大小改：不用 Autosized，见 FitToContent 的说明。
		.SizingRule(ESizingRule::FixedSize)
		.ClientSize(FVector2D(640.0, 32.0))
		.CreateTitleBar(false)
		.UseOSWindowBorder(false)
		.HasCloseButton(false)
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		.LayoutBorder(FMargin(0.0f))
		.UserResizeBorder(FMargin(0.0f))
		.SaneWindowPlacement(false)
		// 不抢焦点：点窗口时游戏窗口保持激活，键盘焦点留在游戏上。
		.ActivationPolicy(EWindowActivationPolicy::Never)
		.FocusWhenFirstShown(false)
		[
			Wrap(InBuildContent())
		];
	Window = NewWindow;
	Viewport = InViewport;

	// 父窗口关掉时子窗口跟着关：清掉引用，下一帧 Sync 按需重开。
	const TWeakPtr<FGameTestFloatWindow> WeakSelf = AsShared();
	NewWindow->SetOnWindowClosed(FOnWindowClosed::CreateLambda([WeakSelf](const TSharedRef<SWindow>& InClosed)
	{
		const TSharedPtr<FGameTestFloatWindow> This = WeakSelf.Pin();
		if (This.IsValid() && This->Window.Get() == &InClosed.Get())
		{
			This->Window.Reset();
			This->Panel.Reset();
			This->bDragging = false;
		}
	}));
	FSlateApplication::Get().AddWindowAsNativeChild(NewWindow, Parent.ToSharedRef(), /*bShowImmediately=*/true);
	FitToContent();
	if (bPlaced)
	{
		NewWindow->MoveWindowTo(ClampToDesktop(PlacedAt));
	}
	FollowViewport();
	return true;
}

void FGameTestFloatWindow::FollowViewport()
{
	if (bPlaced || bDragging || !Window.IsValid())
	{
		return;
	}
	UGameViewportClient* Current = Viewport.Get();
	const TSharedPtr<SViewport> ViewportWidget = Current != nullptr ? Current->GetGameViewportWidget() : nullptr;
	if (!ViewportWidget.IsValid())
	{
		return;
	}
	// 视口的屏幕位置和大小（屏幕像素）；第一次排版前是 0，等下一帧。
	const FGeometry& Geometry = ViewportWidget->GetCachedGeometry();
	const FVector2D ViewportPos = FVector2D(Geometry.GetAbsolutePosition());
	const FVector2D ViewportSize = FVector2D(Geometry.GetAbsoluteSize());
	if (ViewportSize.X <= 0.0 || ViewportSize.Y <= 0.0)
	{
		return;
	}
	const FVector2D WindowSize = FVector2D(Window->GetSizeInScreen());
	const double GapPixels = Options.Gap * double(Geometry.Scale);
	double TargetY = 0.0;
	if (Options.Anchor == EAnchor::AboveTop)
	{
		FDisplayMetrics Metrics;
		FSlateApplication::Get().GetCachedDisplayMetrics(Metrics);
		TargetY = ViewportPos.Y - WindowSize.Y - GapPixels;
		if (TargetY < double(Metrics.VirtualDisplayRect.Top))
		{
			// 视口顶着屏幕（全屏、独立窗口贴顶）：放进视口顶边里面
			TargetY = ViewportPos.Y + GapPixels;
		}
	}
	else
	{
		TargetY = ViewportPos.Y + ViewportSize.Y - WindowSize.Y - GapPixels;
	}
	const FVector2D Target(FMath::RoundToDouble(ViewportPos.X + (ViewportSize.X - WindowSize.X) * 0.5), FMath::RoundToDouble(TargetY));
	// 位置没变就不动：MoveWindowTo 每帧调会让系统窗口一直重绘。
	if (FVector2D::Distance(Target, FVector2D(Window->GetPositionInScreen())) > 0.5)
	{
		Window->MoveWindowTo(Target);
	}
}

void FGameTestFloatWindow::Hide()
{
	const TSharedPtr<SWindow> Old = Window;
	Window.Reset();
	Panel.Reset();
	Viewport.Reset();
	bDragging = false;
	if (Old.IsValid() && FSlateApplication::IsInitialized())
	{
		Old->RequestDestroyWindow();
	}
}

bool FGameTestFloatWindow::Contains(const FVector2D& InScreenPosition) const
{
	if (!Window.IsValid() || !Window->IsVisible())
	{
		return false;
	}
	return Window->GetRectInScreen().ContainsPoint(InScreenPosition);
}

FVector2D FGameTestFloatWindow::ClampToDesktop(const FVector2D& InTarget) const
{
	if (!Window.IsValid())
	{
		return InTarget;
	}
	// 只夹在整个桌面里（多显示器合起来，可以拖出游戏视口、拖到别的显示器）
	FDisplayMetrics Metrics;
	FSlateApplication::Get().GetCachedDisplayMetrics(Metrics);
	const FPlatformRect& Desktop = Metrics.VirtualDisplayRect;
	const FVector2D DesktopMin(double(Desktop.Left), double(Desktop.Top));
	const FVector2D DesktopMax(double(Desktop.Right), double(Desktop.Bottom));
	if (DesktopMax.X <= DesktopMin.X || DesktopMax.Y <= DesktopMin.Y)
	{
		return InTarget;
	}
	const FVector2D Size = FVector2D(Window->GetSizeInScreen());
	return FVector2D(
		FMath::Clamp(InTarget.X, DesktopMin.X, FMath::Max(DesktopMin.X, DesktopMax.X - Size.X)),
		FMath::Clamp(InTarget.Y, DesktopMin.Y, FMath::Max(DesktopMin.Y, DesktopMax.Y - Size.Y)));
}

TSharedRef<SWidget> FGameTestFloatWindow::Wrap(const TSharedRef<SWidget>& InContent)
{
	const TWeakPtr<FGameTestFloatWindow> WeakSelf = AsShared();
	const TSharedRef<SBorder> PanelWidget = SNew(SBorder)
		.BorderImage(GameTestFloatStyle::PanelBrush())
		.Padding(Options.Padding)
		.VAlign(VAlign_Top)
		.Cursor(EMouseCursor::GrabHand)
		.OnMouseButtonDown_Lambda([WeakSelf](const FGeometry&, const FPointerEvent& InEvent)
		{
			// 按在把手、文字或空白处开始拖整个窗口：按钮自己接住点击，到不了这里。
			// 录制器看到按下点在录制工具栏上就不录，配对的松开也跳过，所以拖动不会变成步骤。
			const TSharedPtr<FGameTestFloatWindow> This = WeakSelf.Pin();
			if (!This.IsValid() || !This->Panel.IsValid() || !This->Window.IsValid() || InEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				return FReply::Unhandled();
			}
			This->GrabOffset = FVector2D(InEvent.GetScreenSpacePosition()) - FVector2D(This->Window->GetPositionInScreen());
			This->PlacedAt = FVector2D(This->Window->GetPositionInScreen());
			This->bPlaced = true;
			This->bDragging = true;
			return FReply::Handled().CaptureMouse(This->Panel.ToSharedRef());
		})
		.OnMouseMove_Lambda([WeakSelf](const FGeometry&, const FPointerEvent& InEvent)
		{
			const TSharedPtr<FGameTestFloatWindow> This = WeakSelf.Pin();
			if (!This.IsValid() || !This->bDragging || !This->Window.IsValid())
			{
				return FReply::Unhandled();
			}
			const FVector2D Target = This->ClampToDesktop(FVector2D(InEvent.GetScreenSpacePosition()) - This->GrabOffset);
			This->PlacedAt = Target;
			This->Window->MoveWindowTo(Target);
			return FReply::Handled();
		})
		.OnMouseButtonUp_Lambda([WeakSelf](const FGeometry&, const FPointerEvent&)
		{
			const TSharedPtr<FGameTestFloatWindow> This = WeakSelf.Pin();
			if (!This.IsValid() || !This->bDragging)
			{
				return FReply::Unhandled();
			}
			This->bDragging = false;
			return FReply::Handled().ReleaseMouseCapture();
		})
		[
			InContent
		];
	Panel = PanelWidget;
	return PanelWidget;
}
