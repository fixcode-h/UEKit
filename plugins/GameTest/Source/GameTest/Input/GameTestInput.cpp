// Copyright Epic Games, Inc. All Rights Reserved.

#include "Input/GameTestInput.h"

#include "Core/GameTestWorld.h"
#include "Observe/GameTestSlate.h"
#include "Observe/Overlay/GameTestClickMark.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "InputCoreTypes.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWidget.h"
#include "Widgets/SWindow.h"

namespace
{
	/** 按下还没松开的键（run 收尾时全部松开）。 */
	TSet<FKey>& GetHeldKeys()
	{
		static TSet<FKey> Held;
		return Held;
	}

	bool GIsSendingSynthetic = false;

	/** 激活过的游戏视口（每次 PIE 是新的视口控件，换了就要重新激活一次）。 */
	TWeakPtr<SViewport> GActivatedViewport;

	/**
	 * 虚拟光标（1.2.3 起默认开）：回放的光标位置只记在这里、带进发给 Slate 的事件，不调 SetCursorPos，
	 * 系统光标留给人用。run 的点击方式是 pointer（真实鼠标）时关掉，照旧移真实光标。
	 */
	bool GUseVirtualCursor = true;
	TOptional<FVector2D> GVirtualCursorPos;

	/** 合成触摸用的手指序号：Touch1。游戏的触摸逻辑大多只认第一根手指。 */
	constexpr uint32 GTouchPointerIndex = 0;

	/** 合成触摸按下了还没松开时记着最后的位置（移动事件的「上一个位置」、收尾松开用）。 */
	TOptional<FVector2D> GTouchPos;

	/** 这根手指按下后还没移动过：第一次移动要标 IsFirstMove，控件的 OnTouchFirstMove 才会被调。 */
	bool GTouchFirstMove = false;

	/** 鼠标事件该用的位置：虚拟光标摆过就用它，否则用真实光标。 */
	FVector2D CursorForEvents(const FSlateApplication& InApp)
	{
		return GUseVirtualCursor && GVirtualCursorPos.IsSet() ? GVirtualCursorPos.GetValue() : FVector2D(InApp.GetCursorPos());
	}

	/** 把光标摆到 InPosition：虚拟时只记下来，真实时移系统光标。返回移动前的位置（移动事件要用）。 */
	FVector2D PlaceCursor(FSlateApplication& InApp, const FVector2D& InPosition)
	{
		const FVector2D Last = CursorForEvents(InApp);
		if (GUseVirtualCursor)
		{
			GVirtualCursorPos = InPosition;
		}
		else
		{
			InApp.SetCursorPos(InPosition);
		}
		return Last;
	}

	/** 发合成事件期间置位，录制器看到就跳过；作用域结束自动复位，提前返回也不会漏。 */
	struct FSyntheticScope
	{
		FSyntheticScope() { GIsSendingSynthetic = true; }
		~FSyntheticScope() { GIsSendingSynthetic = false; }
	};

	/**
	 * 发出去的事件带的修饰键 = 物理键盘上真按着的 + 回放按下还没松开的。
	 * `GetModifierKeys()` 只问操作系统，回放用 `key phase=press` 按住的 Alt / Ctrl / Shift 它看不见：
	 * 录制时按住 Alt 点的按钮，回放时控件拿到的点击事件 `IsAltDown()` 是 false，走的是另一条逻辑。
	 */
	FModifierKeysState MergedModifiers(const FSlateApplication& InApp)
	{
		const FModifierKeysState Real = InApp.GetModifierKeys();
		const TSet<FKey>& Held = GetHeldKeys();
		return FModifierKeysState(
			Real.IsLeftShiftDown() || Held.Contains(EKeys::LeftShift),
			Real.IsRightShiftDown() || Held.Contains(EKeys::RightShift),
			Real.IsLeftControlDown() || Held.Contains(EKeys::LeftControl),
			Real.IsRightControlDown() || Held.Contains(EKeys::RightControl),
			Real.IsLeftAltDown() || Held.Contains(EKeys::LeftAlt),
			Real.IsRightAltDown() || Held.Contains(EKeys::RightAlt),
			Real.IsLeftCommandDown() || Held.Contains(EKeys::LeftCommand),
			Real.IsRightCommandDown() || Held.Contains(EKeys::RightCommand),
			Real.AreCapsLocked());
	}
}

bool GameTestInput::MoveCursor(UWorld& InWorld, const FVector2D& InNormalizedPoint, FVector2D& OutScreenPosition, FString& OutMessage)
{
	if (!FSlateApplication::IsInitialized())
	{
		OutMessage = TEXT("Slate 未初始化，无法移动光标（-nullrhi 下没有真实光标）");
		return false;
	}

	UGameViewportClient* ViewportClient = InWorld.GetGameViewport();
	if (ViewportClient == nullptr)
	{
		OutMessage = TEXT("游戏世界还没有视口（PIE 起了吗）");
		return false;
	}

	const TSharedPtr<SViewport> ViewportWidget = ViewportClient->GetGameViewportWidget();
	if (!ViewportWidget.IsValid())
	{
		OutMessage = TEXT("拿不到游戏视口的 Slate 控件（视口还没建出来，或这一帧还没布局）");
		return false;
	}

	const FGeometry& ViewportGeometry = ViewportWidget->GetCachedGeometry();
	const FVector2D LocalSize = FVector2D(ViewportGeometry.GetLocalSize());
	if (LocalSize.X < 1.0 || LocalSize.Y < 1.0)
	{
		OutMessage = TEXT("视口尺寸为 0（还没布局，或窗口被最小化）");
		return false;
	}

	// 归一化 → 屏幕绝对坐标用引擎自己的换算（与高亮层、截图标注同一条链的同一份数）：
	// 它同时消掉窗口平移与 DPI 缩放，手写"乘尺寸再加窗口位置"会在缩放/DPI 上歪掉。
	const FVector2D Clamped(
		FMath::Clamp(InNormalizedPoint.X, 0.0, 1.0),
		FMath::Clamp(InNormalizedPoint.Y, 0.0, 1.0));
	const FVector2D AbsolutePosition = FVector2D(ViewportGeometry.GetAbsolutePositionAtCoordinates(FVector2f(Clamped)));

	{
		FSlateApplication& App = FSlateApplication::Get();
		const FSyntheticScope Scope;
		const FVector2D LastPosition = PlaceCursor(App, AbsolutePosition);
		if (GUseVirtualCursor)
		{
			// 虚拟光标没有系统光标移动带出来的事件：补一次移动，悬停、游戏里读鼠标事件的逻辑才看得到新位置
			const FPointerEvent Move(
				FSlateApplicationBase::CursorPointerIndex, AbsolutePosition, LastPosition, App.GetPressedMouseButtons(),
				EKeys::Invalid, 0.0f, MergedModifiers(App));
			App.ProcessMouseMoveEvent(Move);
		}
	}
	OutScreenPosition = AbsolutePosition;

	OutMessage = FString::Printf(TEXT("%s到视口归一化 (%.2f, %.2f) → 屏幕 (%.0f, %.0f)；视口 %.0f×%.0f"),
		GUseVirtualCursor ? TEXT("虚拟光标已移") : TEXT("光标已移"), Clamped.X, Clamped.Y, AbsolutePosition.X, AbsolutePosition.Y, LocalSize.X, LocalSize.Y);
	return true;
}

bool GameTestInput::SendKey(const FKey& InKey, bool bInDown, FString& OutMessage)
{
	return SendKeyTo(InKey, bInDown, nullptr, OutMessage);
}

bool GameTestInput::SendKeyTo(const FKey& InKey, bool bInDown, const TSharedPtr<SWidget>& InFocus, FString& OutMessage)
{
	if (!FSlateApplication::IsInitialized())
	{
		OutMessage = TEXT("Slate 未初始化，发不了按键（-nullrhi 下没有输入系统）");
		return false;
	}

	if (!InKey.IsValid())
	{
		OutMessage = TEXT("不认识的键名（用 UE 的 FKey 名，例如 W、SpaceBar、LeftMouseButton、Gamepad_FaceButton_Bottom）");
		return false;
	}

	FSlateApplication& App = FSlateApplication::Get();
	const FSyntheticScope Scope;

	// 先记下按住的键再发事件：真实按下 Alt 时，Alt 自己的按下事件里修饰键就已经是 Alt。
	if (bInDown)
	{
		GetHeldKeys().Add(InKey);
	}
	else
	{
		GetHeldKeys().Remove(InKey);
	}
	const FModifierKeysState Modifiers = MergedModifiers(App);

	if (InKey.IsMouseButton())
	{
		const FVector2D Position = CursorForEvents(App);
		TSet<FKey> Pressed = App.GetPressedMouseButtons();
		if (bInDown)
		{
			Pressed.Add(InKey);
		}
		else
		{
			Pressed.Remove(InKey);
		}

		const FPointerEvent Event(
			FSlateApplicationBase::CursorPointerIndex, Position, Position, Pressed, InKey, 0.0f, Modifiers);
		if (bInDown)
		{
			// 画面上标出按在哪（运行覆盖层读）：虚拟光标开着时系统光标没动，按的是记下的虚拟位置
			GameTestClickMark::Note(Position, IsVirtualCursor() ? GameTestClickMark::EKind::Virtual : GameTestClickMark::EKind::Pointer);
			App.ProcessMouseButtonDownEvent(nullptr, Event);
		}
		else
		{
			App.ProcessMouseButtonUpEvent(Event);
		}
	}
	else
	{
		// 键盘事件发给有焦点的控件：给了目标就交给目标（输入框里的回车、退格）。没给目标时，焦点已经在游戏界面上
		// （游戏视口或它里面的 UMG）就不动它——按住 Alt 这类键时把焦点从打开的界面抢回视口，界面可能因失焦而关掉；
		// 焦点在编辑器别的面板上时才交给游戏视口，按键不会落到编辑器里。
		if (InFocus.IsValid())
		{
			App.SetUserFocus(0, InFocus, EFocusCause::SetDirectly);
		}
		else
		{
			// 2.18.0：不只是把焦点挪过去，还要像人点一下游戏画面那样激活（窗口到前台、视口收到「鼠标」焦点），否则按键可能没反应
			FString Ignored;
			ActivateGame(/*bInForce=*/false, Ignored);
		}

		const FKeyEvent Event(InKey, Modifiers, /*InUserIndex=*/0, /*bInIsRepeat=*/false, /*InCharacterCode=*/0, /*InKeyCode=*/0);
		if (bInDown)
		{
			App.ProcessKeyDownEvent(Event);
		}
		else
		{
			App.ProcessKeyUpEvent(Event);
		}
	}

	OutMessage = FString::Printf(TEXT("已%s %s"), bInDown ? TEXT("按下") : TEXT("松开"), *InKey.GetFName().ToString());
	return true;
}

bool GameTestInput::ActivateGame(bool bInForce, FString& OutNote)
{
	OutNote.Reset();
	if (!FSlateApplication::IsInitialized())
	{
		OutNote = TEXT("Slate 未初始化，没法激活游戏");
		return false;
	}
	UGameViewportClient* ViewportClient = GEngine != nullptr ? GEngine->GameViewport : nullptr;
	const TSharedPtr<SViewport> ViewportWidget = ViewportClient != nullptr ? ViewportClient->GetGameViewportWidget() : nullptr;
	if (!ViewportWidget.IsValid())
	{
		OutNote = TEXT("没有游戏视口（游戏还没开）");
		return false;
	}

	FSlateApplication& App = FSlateApplication::Get();
	TArray<FString> Done;
	const TSharedPtr<SWindow> Window = ViewportClient->GetWindow();
	if (Window.IsValid() && App.GetActiveTopLevelWindow() != Window)
	{
		// 系统可能不让后台进程抢前台（Windows 的前台锁）：拉不回来也照样把焦点交给视口
		Window->BringToFront(/*bForce=*/true);
		Done.Add(TEXT("游戏窗口拉到前台"));
	}

	const TSharedPtr<SWidget> Focused = App.GetUserFocusedWidget(0);
	const bool bOnViewport = Focused.IsValid() && Focused == StaticCastSharedPtr<SWidget>(ViewportWidget);
	const bool bInGameUi = !bOnViewport && GameTestSlate::IsInGameUi(Focused);
	const bool bFresh = GActivatedViewport.Pin() != ViewportWidget;
	if (!bInGameUi && (bInForce || bFresh || !bOnViewport))
	{
		// 焦点本来就在视口上时 SetAllUserFocusToGameViewport 不会再触发 OnFocusReceived：先清掉，视口才会像被点了一下那样被激活
		if (bOnViewport)
		{
			App.ClearUserFocus(0, EFocusCause::SetDirectly);
		}
		App.SetAllUserFocusToGameViewport(EFocusCause::Mouse);
		Done.Add(TEXT("焦点交给游戏视口"));
	}
	GActivatedViewport = ViewportWidget;
	OutNote = FString::Join(Done, TEXT("，"));
	return true;
}

bool GameTestInput::MovePointerTo(const FVector2D& InScreenPosition, FString& OutMessage)
{
	if (!FSlateApplication::IsInitialized())
	{
		OutMessage = TEXT("Slate 未初始化，移不了光标（-nullrhi 下没有真实光标）");
		return false;
	}

	FSlateApplication& App = FSlateApplication::Get();
	const FSyntheticScope Scope;
	const FVector2D LastPosition = PlaceCursor(App, InScreenPosition);

	// 只调 SetCursorPos 要等下一帧 Slate 合成移动才更新悬停；这里直接发一次移动，按下时悬停已经对了。
	const FPointerEvent Move(
		FSlateApplicationBase::CursorPointerIndex, InScreenPosition, LastPosition, App.GetPressedMouseButtons(),
		EKeys::Invalid, 0.0f, MergedModifiers(App));
	App.ProcessMouseMoveEvent(Move);

	OutMessage = FString::Printf(TEXT("光标移到屏幕 (%.0f, %.0f)"), InScreenPosition.X, InScreenPosition.Y);
	return true;
}

bool GameTestInput::SendVirtualClick(const FVector2D& InScreenPosition, FString& OutMessage)
{
	if (!FSlateApplication::IsInitialized())
	{
		OutMessage = TEXT("Slate 未初始化，发不了虚拟鼠标事件");
		return false;
	}

	FSlateApplication& App = FSlateApplication::Get();
	const FSyntheticScope Scope;
	const FModifierKeysState Modifiers = MergedModifiers(App);
	const FKey Button = EKeys::LeftMouseButton;

	const FPointerEvent Move(
		FSlateApplicationBase::CursorPointerIndex, InScreenPosition, InScreenPosition, TSet<FKey>(), EKeys::Invalid, 0.0f, Modifiers);
	App.ProcessMouseMoveEvent(Move);

	TSet<FKey> Pressed;
	Pressed.Add(Button);
	const FPointerEvent Down(
		FSlateApplicationBase::CursorPointerIndex, InScreenPosition, InScreenPosition, Pressed, Button, 0.0f, Modifiers);
	App.ProcessMouseButtonDownEvent(nullptr, Down);
	GameTestClickMark::Note(InScreenPosition, GameTestClickMark::EKind::Virtual);

	const FPointerEvent Up(
		FSlateApplicationBase::CursorPointerIndex, InScreenPosition, InScreenPosition, TSet<FKey>(), Button, 0.0f, Modifiers);
	App.ProcessMouseButtonUpEvent(Up);

	OutMessage = FString::Printf(TEXT("虚拟鼠标点击屏幕 (%.0f, %.0f)"), InScreenPosition.X, InScreenPosition.Y);
	return true;
}

bool GameTestInput::SendTouch(ETouchPhase InPhase, const FVector2D& InScreenPosition, FString& OutMessage)
{
	if (!FSlateApplication::IsInitialized())
	{
		OutMessage = TEXT("Slate 未初始化，发不了触摸事件");
		return false;
	}
	if (InPhase != ETouchPhase::Start && !GTouchPos.IsSet())
	{
		OutMessage = TEXT("还没有按下的触摸（先 Start 再 Move / End）");
		return false;
	}

	// 上一根合成手指没松开（上一步被取消之类）：先在原处松开，Slate 那边不会留着一根按住的手指。
	// 要在下面的 FSyntheticScope 之前：它里面会再开一个作用域，嵌套的话里层结束时会提前把「正在发合成输入」清掉。
	if (InPhase == ETouchPhase::Start && GTouchPos.IsSet())
	{
		ReleaseTouch();
	}

	FSlateApplication& App = FSlateApplication::Get();
	const FSyntheticScope Scope;
	const FModifierKeysState Modifiers = MergedModifiers(App);
	const FVector2D Last = GTouchPos.IsSet() ? GTouchPos.GetValue() : InScreenPosition;

	switch (InPhase)
	{
	case ETouchPhase::Start:
	{
		// 用户号 0、手指 Touch1、力度 1；和平台层（FSlateApplication::OnTouchStarted）发的触摸事件同一种构造
		const FPointerEvent Event(static_cast<uint32>(0), GTouchPointerIndex, InScreenPosition, InScreenPosition, 1.0f, /*bPressLeftMouseButton=*/true,
			/*bInIsForceChanged=*/false, /*bInIsFirstMove=*/false, Modifiers);
		GTouchPos = InScreenPosition;
		GTouchFirstMove = true;
		GameTestClickMark::Note(InScreenPosition, GameTestClickMark::EKind::Touch);
		App.ProcessTouchStartedEvent(nullptr, Event);
		OutMessage = FString::Printf(TEXT("触摸按下屏幕 (%.0f, %.0f)"), InScreenPosition.X, InScreenPosition.Y);
		break;
	}
	case ETouchPhase::Move:
	{
		const FPointerEvent Event(static_cast<uint32>(0), GTouchPointerIndex, InScreenPosition, Last, 1.0f, /*bPressLeftMouseButton=*/true,
			/*bInIsForceChanged=*/false, /*bInIsFirstMove=*/GTouchFirstMove, Modifiers);
		GTouchPos = InScreenPosition;
		GTouchFirstMove = false;
		App.ProcessTouchMovedEvent(Event);
		OutMessage = FString::Printf(TEXT("触摸移到屏幕 (%.0f, %.0f)"), InScreenPosition.X, InScreenPosition.Y);
		break;
	}
	case ETouchPhase::End:
	default:
	{
		const FPointerEvent Event(static_cast<uint32>(0), GTouchPointerIndex, InScreenPosition, Last, 0.0f, /*bPressLeftMouseButton=*/true,
			/*bInIsForceChanged=*/false, /*bInIsFirstMove=*/false, Modifiers);
		GTouchPos.Reset();
		GTouchFirstMove = false;
		App.ProcessTouchEndedEvent(Event);
		OutMessage = FString::Printf(TEXT("触摸在屏幕 (%.0f, %.0f) 松开"), InScreenPosition.X, InScreenPosition.Y);
		break;
	}
	}
	return true;
}

void GameTestInput::ReleaseTouch()
{
	if (!GTouchPos.IsSet())
	{
		return;
	}
	const FVector2D Last = GTouchPos.GetValue();
	FString Ignored;
	SendTouch(ETouchPhase::End, Last, Ignored);
	// Slate 没初始化时 SendTouch 不清状态：这里兜底清掉，下次不会以为还按着
	GTouchPos.Reset();
}

bool GameTestInput::SendWheel(float InDelta, FString& OutMessage)
{
	if (!FSlateApplication::IsInitialized())
	{
		OutMessage = TEXT("Slate 未初始化，发不了滚轮");
		return false;
	}

	FSlateApplication& App = FSlateApplication::Get();
	const FSyntheticScope Scope;
	const FVector2D Position = CursorForEvents(App);
	const FPointerEvent Wheel(
		FSlateApplicationBase::CursorPointerIndex, Position, Position, App.GetPressedMouseButtons(),
		EKeys::Invalid, InDelta, MergedModifiers(App));
	App.ProcessMouseWheelOrGestureEvent(Wheel, nullptr);

	OutMessage = FString::Printf(TEXT("在 (%.0f, %.0f) 滚动 %.1f"), Position.X, Position.Y, InDelta);
	return true;
}

bool GameTestInput::SendCharacters(const FString& InText, FString& OutMessage)
{
	if (!FSlateApplication::IsInitialized())
	{
		OutMessage = TEXT("Slate 未初始化，发不了字符");
		return false;
	}

	FSlateApplication& App = FSlateApplication::Get();
	const FSyntheticScope Scope;
	for (const TCHAR Character : InText)
	{
		const FCharacterEvent Event(Character, MergedModifiers(App), /*InUserIndex=*/0, /*bInIsRepeat=*/false);
		App.ProcessKeyCharEvent(Event);
	}

	OutMessage = FString::Printf(TEXT("输入 %d 个字符"), InText.Len());
	return true;
}

bool GameTestInput::SendSelectAll(FString& OutMessage)
{
	if (!FSlateApplication::IsInitialized())
	{
		OutMessage = TEXT("Slate 未初始化，发不了按键");
		return false;
	}

	FSlateApplication& App = FSlateApplication::Get();
	const FSyntheticScope Scope;
	// 文本框按事件里的修饰键判断快捷键，所以只要事件带上 Ctrl，不用真去按下 Ctrl 键。
	const FModifierKeysState Control(
		/*bInIsLeftShiftDown=*/false, /*bInIsRightShiftDown=*/false,
		/*bInIsLeftControlDown=*/true, /*bInIsRightControlDown=*/false,
		/*bInIsLeftAltDown=*/false, /*bInIsRightAltDown=*/false,
		/*bInIsLeftCommandDown=*/false, /*bInIsRightCommandDown=*/false,
		/*bInAreCapsLocked=*/false);
	App.ProcessKeyDownEvent(FKeyEvent(EKeys::A, Control, /*InUserIndex=*/0, /*bInIsRepeat=*/false, /*InCharacterCode=*/0, /*InKeyCode=*/0));
	App.ProcessKeyUpEvent(FKeyEvent(EKeys::A, Control, /*InUserIndex=*/0, /*bInIsRepeat=*/false, /*InCharacterCode=*/0, /*InKeyCode=*/0));

	OutMessage = TEXT("全选");
	return true;
}

void GameTestInput::SetVirtualCursor(bool bInVirtual)
{
	GUseVirtualCursor = bInVirtual;
	GVirtualCursorPos.Reset();
}

bool GameTestInput::IsVirtualCursor()
{
	return GUseVirtualCursor;
}

void GameTestInput::ReleaseHeldKeys()
{
	ReleaseTouch();
	const TArray<FKey> Held = GetHeldKeys().Array();
	for (const FKey& Key : Held)
	{
		FString Ignored;
		SendKey(Key, /*bInDown=*/false, Ignored);
	}
	GetHeldKeys().Reset();
}

bool GameTestInput::IsSendingSynthetic()
{
	return GIsSendingSynthetic;
}

FString GameTestInput::DescribeHeldKeys()
{
	TArray<FString> Names;
	for (const FKey& Key : GetHeldKeys())
	{
		Names.Add(Key.GetFName().ToString());
	}
	Names.Sort();
	return FString::Join(Names, TEXT("、"));
}
