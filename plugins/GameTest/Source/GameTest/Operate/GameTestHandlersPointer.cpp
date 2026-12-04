// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestClock.h"

#include "Core/GameTestJson.h"
#include "Input/GameTestHandlerWatch.h"
#include "Input/GameTestInput.h"
#include "Observe/GameTestHintPick.h"
#include "Observe/GameTestHitTest.h"
#include "Observe/GameTestSlate.h"
#include "Observe/GameTestWidgetNode.h"
#include "Operate/GameTestAutoScroll.h"
#include "Operate/GameTestCodeClick.h"
#include "GameTest.h"

#include "Components/Widget.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "InputCoreTypes.h"
#include "Widgets/SWidget.h"

/**
 * 真实指针的 UI 动作：click / drag / wheel / type（按键方式）。
 *
 * 和「代码级点击」（`via: "code"`，按控件类走 OnClicked / 状态回调）不同，这里**不认控件类**：
 * 先等控件可操作（出现、可见、可用、位置稳定、点击点没被挡住），再把光标移过去，发真实的鼠标按下 / 松开，
 * 由控件自己处理——按钮、复选框、BP 或 Lua 里重写了 OnMouseButtonDown 的 WBP、UImage 绑的事件都走同一条路。
 * 点完再核对「接住按下的是不是目标或它里面的控件」，点到别处就判失败，不算通过。
 */
namespace GameTestPointerDetail
{
	/** 自动等待的状态：连续两帧位置不变才算「稳定」（入场动画、滑入结束）。 */
	struct FWaitState
	{
		FVector2D LastMin = FVector2D(-1.0, -1.0);
		FVector2D LastMax = FVector2D(-1.0, -1.0);
		uint64 LastFrame = 0;
		int32 StableFrames = 0;
		/** 这一步里替用户滚过的列表、滚动框（目标没滚到时先滚过去再等）。 */
		GameTestAutoScroll::FState Scroll;
		/** 点击点被谁挡住、从什么时候开始（引导遮罩挡久了，真实鼠标点击改用代码点击）。 */
		FString BlockedBy;
		double BlockedSince = 0.0;
	};

	/** 真实鼠标的点击点被同一个控件连续挡住这么久，而 pointer 不是这一步自己写的，就改用代码点击。 */
	constexpr double PointerBlockedFallbackSeconds = 1.5;

	/** 一次可操作检查的结果。 */
	struct FActionable
	{
		TSharedPtr<SWidget> Slate;
		FString Path;
		FVector2D Screen = FVector2D::ZeroVector;
		/** 选择器命中多个、按录制线索挑出来的时候写怎么挑的（进步骤结果的 `picked`）。 */
		FString PickNote;
		/** 等它可操作时自动滚过的列表、滚动框（进步骤结果的 `scrolled`）。 */
		FString ScrollNote;
	};

	/** 目标是怎么找到的（按线索挑的、自动滚过的）写进步骤结果：面板步骤详情里显示「这次回放：…」。 */
	void WriteTargetNotes(FJsonObject& InPayload, const FActionable& InTarget)
	{
		if (!InTarget.PickNote.IsEmpty())
		{
			InPayload.SetStringField(TEXT("picked"), InTarget.PickNote);
		}
		if (!InTarget.ScrollNote.IsEmpty())
		{
			InPayload.SetStringField(TEXT("scrolled"), InTarget.ScrollNote);
		}
	}

	TSharedPtr<SWidget> SlateOf(const FGameTestWidgetNode& InNode)
	{
		if (const TSharedPtr<SWidget> Slate = InNode.Slate.Pin())
		{
			return Slate;
		}
		const UWidget* Widget = InNode.Widget.Get();
		return Widget != nullptr ? Widget->GetCachedWidget() : nullptr;
	}

	/** 读 `[x, y]`（0–1）；没写时用缺省值。 */
	bool ReadPoint(const FJsonObject& InParams, const TCHAR* InField, FVector2D& InOutPoint, FString& OutError)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (!InParams.HasField(InField))
		{
			return true;
		}
		if (!InParams.TryGetArrayField(InField, Values) || Values == nullptr || Values->Num() != 2)
		{
			OutError = FString::Printf(TEXT("%s 要写成 [x, y]（控件内归一化坐标，0–1）"), InField);
			return false;
		}
		InOutPoint.X = FMath::Clamp((*Values)[0]->AsNumber(), 0.0, 1.0);
		InOutPoint.Y = FMath::Clamp((*Values)[1]->AsNumber(), 0.0, 1.0);
		return true;
	}

	bool ReadButton(const FJsonObject& InParams, FKey& OutButton, FString& OutError)
	{
		FString ButtonName = TEXT("LeftMouseButton");
		GameTestJson::TryGetString(InParams, TEXT("button"), ButtonName);
		OutButton = FKey(*ButtonName);
		if (!OutButton.IsValid() || !OutButton.IsMouseButton())
		{
			OutError = FString::Printf(TEXT("button 要写鼠标键名（LeftMouseButton / RightMouseButton / MiddleMouseButton），收到 '%s'"), *ButtonName);
			return false;
		}
		return true;
	}

	/**
	 * 一帧的可操作检查：解析 → 可见 → 尺寸 → 可用 → 稳定 →（需要时）点击点没被挡住。
	 * 不满足时 `OutWhy` 写还差什么（超时消息里拼出去，「被谁挡住」「哪一层是 Collapsed」比一句超时有用）。
	 */
	bool CheckActionable(const FString& InTarget, TMap<FString, TWeakObjectPtr<UWidget>>* InHandles, const FJsonObject* InHint, const FVector2D& InAt, bool bInNeedHit, FWaitState& InOutState, FActionable& OutTarget, FString& OutWhy)
	{
		// 「被谁挡住」只算连续挡着的：这一帧没走到命中测试（解析不到、还在动）就清掉，挡住的计时重来。
		const FString PrevBlockedBy = MoveTemp(InOutState.BlockedBy);
		InOutState.BlockedBy.Reset();

		TSharedPtr<FGameTestWidgetNode> Node;
		FString PickNote;
		if (!GameTestHandlers::TryResolveTarget(InTarget, InHandles, Node, OutWhy, InHint, &PickNote))
		{
			InOutState.StableFrames = 0;
			// 选择器停在没生成的列表条目上（虚拟化列表没滚到）：替用户滚过去，下一帧再解析。
			if (GameTestAutoScroll::ScrollToUngeneratedEntry(InOutState.Scroll))
			{
				OutWhy += TEXT("（已自动把列表滚到这个条目，等它生成）");
			}
			else
			{
				// 认不出是第几个条目（按文字、路径认的）：把界面上的列表从头翻到底找，翻完还没有就原地等到超时
				GameTestAutoScroll::ScanForMissing(InTarget, InHandles, InOutState.Scroll, &OutWhy);
			}
			return false;
		}
		GameTestAutoScroll::MarkFound(InOutState.Scroll);

		const TSharedPtr<SWidget> Slate = SlateOf(*Node);
		if (!Slate.IsValid())
		{
			OutWhy = FString::Printf(TEXT("%s 还没建出 Slate 控件"), *Node->Path);
			return false;
		}

		for (TSharedPtr<SWidget> Current = Slate; Current.IsValid(); Current = Current->GetParentWidget())
		{
			if (!Current->GetVisibility().IsVisible())
			{
				OutWhy = FString::Printf(TEXT("找到了 %s，但不可见（%s 是 %s）"),
					*Node->Path, *GameTestSlate::Describe(Current), *Current->GetVisibility().ToString());
				InOutState.StableFrames = 0;
				return false;
			}
			if (!Current->IsEnabled())
			{
				OutWhy = FString::Printf(TEXT("找到了 %s，但禁用中（%s）"), *Node->Path, *GameTestSlate::Describe(Current));
				InOutState.StableFrames = 0;
				return false;
			}
		}

		const FGeometry& Geometry = Slate->GetCachedGeometry();
		const FVector2D LocalSize = FVector2D(Geometry.GetLocalSize());
		if (LocalSize.X < 1.0 || LocalSize.Y < 1.0)
		{
			OutWhy = FString::Printf(TEXT("找到了 %s，但尺寸为 0（还没布局）"), *Node->Path);
			InOutState.StableFrames = 0;
			return false;
		}

		// 在滚动框里但不在可见范围（录制时滚过去了，回放从头开始）：滚过去再等它稳定。
		if (GameTestAutoScroll::ScrollIntoScrollBox(Slate, InOutState.Scroll))
		{
			OutWhy = FString::Printf(TEXT("找到了 %s，在滚动框的可见范围外，已自动滚过去"), *Node->Path);
			InOutState.StableFrames = 0;
			return false;
		}

		const FVector2D Min = FVector2D(Geometry.GetAbsolutePosition());
		const FVector2D Max = Min + FVector2D(Geometry.GetAbsoluteSize());
		if (GFrameCounter != InOutState.LastFrame)
		{
			const bool bSame = Min.Equals(InOutState.LastMin, 0.5) && Max.Equals(InOutState.LastMax, 0.5);
			InOutState.StableFrames = bSame ? InOutState.StableFrames + 1 : 0;
			InOutState.LastMin = Min;
			InOutState.LastMax = Max;
			InOutState.LastFrame = GFrameCounter;
		}
		if (InOutState.StableFrames < 1)
		{
			OutWhy = FString::Printf(TEXT("找到了 %s，还在动（位置没稳定）"), *Node->Path);
			return false;
		}

		if (bInNeedHit)
		{
			GameTestHitTest::FResult Hit;
			FString HitError;
			if (!GameTestHitTest::ProbeSlate(Slate.ToSharedRef(), InAt, Hit, HitError))
			{
				OutWhy = FString::Printf(TEXT("找到了 %s，但点不到：%s"), *Node->Path, *HitError);
				return false;
			}
			if (!Hit.bTargetHit)
			{
				OutWhy = FString::Printf(TEXT("找到了 %s，但点击点被 %s 挡住"), *Node->Path, *Hit.TopDescription);
				// 记下谁挡着、挡了多久；目标信息也先填好，挡久了调用方可以改用代码点击。
				if (PrevBlockedBy != Hit.TopDescription)
				{
					InOutState.BlockedSince = GameTestClock::Now();
				}
				InOutState.BlockedBy = Hit.TopDescription;
				OutTarget.Slate = Slate;
				OutTarget.Path = Node->Path;
				OutTarget.PickNote = PickNote;
				OutTarget.ScrollNote = InOutState.Scroll.Note;
				OutTarget.Screen = FVector2D(Geometry.LocalToAbsolute(LocalSize * InAt));
				return false;
			}
		}

		OutTarget.Slate = Slate;
		OutTarget.Path = Node->Path;
		OutTarget.PickNote = PickNote;
		OutTarget.ScrollNote = InOutState.Scroll.Note;
		OutTarget.Screen = FVector2D(Geometry.LocalToAbsolute(LocalSize * InAt));
		return true;
	}

	/**
	 * 接住按下的控件和目标有没有关系：是目标本身或它里面的控件，或者是目标外面、游戏视口里面的控件（点在按钮里的文字上，
	 * 接住的是按钮；点列表条目，接住的是条目外面的表格行）。游戏视口及以上不算：那说明目标没接，点击落到了游戏画面上。
	 * 不要求外面那个控件是 UMG 建的：列表行这类包装控件不一定挂着 UMG 的元数据。
	 */
	bool IsRelatedHandler(const TSharedPtr<SWidget>& InHandler, const TSharedPtr<SWidget>& InTarget)
	{
		if (!InHandler.IsValid() || !InTarget.IsValid())
		{
			return false;
		}
		if (GameTestSlate::IsSelfOrAncestor(InTarget.Get(), InHandler))
		{
			return true;
		}
		const TSharedPtr<SWidget> Viewport = GameTestSlate::GetGameViewportWidget();
		return GameTestSlate::IsSelfOrAncestor(InHandler.Get(), InTarget)
			&& InHandler != Viewport
			&& GameTestSlate::IsSelfOrAncestor(Viewport.Get(), InHandler);
	}

	/** 点击 / 拖动共用的按键核对：这次按下有没有人接（Down 是最近一次被接住的按下，没变就是没人接）、接的是不是目标。 */
	bool JudgeDownHandler(const GameTestHandlerWatch::FHandled& InDown, uint64 InSerialBefore, const TCHAR* InDevice, const TSharedPtr<SWidget>& InTarget, const FString& InPath, FJsonObject& OutPayload, FString& OutFailure)
	{
		if (!GameTestHandlerWatch::IsSupported())
		{
			OutPayload.SetStringField(TEXT("handler"), TEXT("（这个进程没编 Slate 调试，核对不了）"));
			return true;
		}

		if (InDown.Serial == InSerialBefore)
		{
			// 没人接住按下：有的控件只在松开时响应，不算失败，如实写进结果。
			OutPayload.SetBoolField(TEXT("handled"), false);
			return true;
		}

		const TSharedPtr<SWidget> Handler = InDown.Handler.Pin();
		OutPayload.SetBoolField(TEXT("handled"), true);
		OutPayload.SetStringField(TEXT("handler"), GameTestSlate::Describe(Handler));
		if (!IsRelatedHandler(Handler, InTarget))
		{
			OutFailure = FString::Printf(TEXT("点了 %s，但接住按下的是 %s（目标不响应%s，或被它抢走了）"),
				*InPath, *GameTestSlate::Describe(Handler), InDevice);
			return false;
		}
		return true;
	}

	/**
	 * 按下用的「手」：鼠标键，或一根手指（click / drag 的 via=touch，2.19.0）。
	 * 触屏游戏里只实现了触摸委托（OnTouchStarted / Moved / Ended）的界面接不住鼠标事件，事件会一路落到游戏视口，
	 * 所以这类界面要用触摸测。点击和拖动的按下 → 移动 → 松开都经它发，两种手的差别只收在这里。
	 */
	struct FPress
	{
		bool bTouch = false;
		FKey Button;
		/** 按下前两类「被接住的按下」的序号：触摸没人接时 Slate 会再当鼠标按下问一遍，两种都要比。 */
		uint64 MouseBefore = 0;
		uint64 TouchBefore = 0;

		/** 按下前的准备：鼠标先移过去让悬停生效（按钮松开时要还悬停在上面才算点击）；手指不用。 */
		void Hover(const FVector2D& InScreen, FString& OutMessage) const
		{
			if (!bTouch)
			{
				GameTestInput::MovePointerTo(InScreen, OutMessage);
			}
		}

		void Down(const FVector2D& InScreen, FString& OutMessage)
		{
			MouseBefore = GameTestHandlerWatch::GetLast(GameTestHandlerWatch::EKind::MouseDown).Serial;
			TouchBefore = GameTestHandlerWatch::GetLast(GameTestHandlerWatch::EKind::TouchDown).Serial;
			if (bTouch)
			{
				GameTestInput::SendTouch(GameTestInput::ETouchPhase::Start, InScreen, OutMessage);
			}
			else
			{
				GameTestInput::SendKey(Button, /*bInDown=*/true, OutMessage);
			}
		}

		void Move(const FVector2D& InScreen, FString& OutMessage) const
		{
			if (bTouch)
			{
				GameTestInput::SendTouch(GameTestInput::ETouchPhase::Move, InScreen, OutMessage);
			}
			else
			{
				GameTestInput::MovePointerTo(InScreen, OutMessage);
			}
		}

		void Up(const FVector2D& InScreen, FString& OutMessage) const
		{
			if (bTouch)
			{
				GameTestInput::SendTouch(GameTestInput::ETouchPhase::End, InScreen, OutMessage);
			}
			else
			{
				GameTestInput::SendKey(Button, /*bInDown=*/false, OutMessage);
			}
		}

		/** 步骤超时或被取消时松开（按下了还没松开的那一下）。 */
		void Release() const
		{
			if (bTouch)
			{
				GameTestInput::ReleaseTouch();
			}
			else
			{
				FString Ignored;
				GameTestInput::SendKey(Button, /*bInDown=*/false, Ignored);
			}
		}

		/** 刚才那次按下被谁接住：手指先看触摸接住的，没人接再看有没有被当成鼠标按下接住。 */
		bool CheckDown(const TSharedPtr<SWidget>& InTarget, const FString& InPath, FJsonObject& OutPayload, FString& OutFailure) const
		{
			if (bTouch)
			{
				OutPayload.SetStringField(TEXT("via"), TEXT("touch"));
				const GameTestHandlerWatch::FHandled Touch = GameTestHandlerWatch::GetLast(GameTestHandlerWatch::EKind::TouchDown);
				if (Touch.Serial != TouchBefore)
				{
					// 触摸被游戏视口接住是正常的一条路（2.19.1，用户 2026-12-04 碰杯出杯拖不动）：不少项目的触控面板、摇杆不靠控件的
					// OnTouchStarted，而是从视口 → PlayerController 的触摸输入（InputTouch / BindTouch / 自己的触摸管理器）收手指。
					// 当成「没接对」判失败会当场松手、拖动根本没做，所以只记下来，效果交给后面的断言判断。
					const TSharedPtr<SWidget> Handler = Touch.Handler.Pin();
					if (GameTestHandlerWatch::IsSupported() && Handler.IsValid() && Handler == GameTestSlate::GetGameViewportWidget())
					{
						OutPayload.SetBoolField(TEXT("handled"), true);
						OutPayload.SetStringField(TEXT("handler"), GameTestSlate::Describe(Handler));
						OutPayload.SetStringField(TEXT("handlerNote"),
							TEXT("触摸由游戏视口接住，交给游戏的触摸输入（PlayerController / 触摸管理器）处理；有没有生效看后面的断言"));
						return true;
					}
					return JudgeDownHandler(Touch, TouchBefore, TEXT("触摸"), InTarget, InPath, OutPayload, OutFailure);
				}
			}
			const GameTestHandlerWatch::FHandled Mouse = GameTestHandlerWatch::GetLast(GameTestHandlerWatch::EKind::MouseDown);
			const bool bOk = JudgeDownHandler(Mouse, MouseBefore, bTouch ? TEXT("触摸") : TEXT("鼠标"), InTarget, InPath, OutPayload, OutFailure);
			if (!bOk && !bTouch)
			{
				// 鼠标按下被游戏视口这类外层接走，常见原因是目标只实现了触摸委托（触屏摇杆、触控面板）：直接告诉 Agent 换触摸试
				OutFailure += TEXT("；目标如果是只认触摸的界面（摇杆、触控面板），改写 via: \"touch\" 用手指再试");
			}
			return bOk;
		}

		/** 日志里写的「用什么按的」。 */
		FString Name() const
		{
			return bTouch ? FString(TEXT("触摸")) : Button.GetFName().ToString();
		}
	};

	/**
	 * 读 click（真实指针）/ drag 用哪只「手」：步骤的 via > 场景 / 运行配置的 clickVia。
	 * touch 用手指；其余（pointer、没写、clickVia=code）用鼠标键 button。
	 */
	bool ReadPress(const FJsonObject& InParams, const FString& InRunVia, FPress& OutPress, FString& OutError)
	{
		FString Via;
		GameTestJson::TryGetString(InParams, TEXT("via"), Via);
		if (!Via.IsEmpty() && !Via.Equals(TEXT("pointer"), ESearchCase::IgnoreCase) && !Via.Equals(TEXT("touch"), ESearchCase::IgnoreCase))
		{
			OutError = FString::Printf(TEXT("via 只能是 pointer（鼠标，默认）或 touch（触摸，触屏界面只认触摸委托时用），收到 '%s'"), *Via);
			return false;
		}
		const FString& Effective = Via.IsEmpty() ? InRunVia : Via;
		OutPress.bTouch = Effective.Equals(TEXT("touch"), ESearchCase::IgnoreCase);
		if (OutPress.bTouch)
		{
			OutPress.Button = EKeys::Invalid;
			return true;
		}
		return ReadButton(InParams, OutPress.Button, OutError);
	}

	/** 按住、拖动这类时长的上限：一分钟够摇杆推一段路了，再长多半是写错了单位。 */
	constexpr int32 MaxPressMs = 60000;

	/** 读可选的毫秒数（holdMs、durationMs）：没写是 0；写了要是 0–60000 的整数。 */
	bool ReadPressMs(const FJsonObject& InParams, const TCHAR* InField, const TCHAR* InMeaning, int32& OutMs, FString& OutError)
	{
		OutMs = 0;
		if (!InParams.HasField(InField))
		{
			return true;
		}
		if (!GameTestJson::TryGetInt(InParams, InField, OutMs) || OutMs < 0 || OutMs > MaxPressMs)
		{
			OutError = FString::Printf(TEXT("%s 要写 0–%d 的整数（毫秒，%s）"), InField, MaxPressMs, InMeaning);
			return false;
		}
		return true;
	}

	/**
	 * 按住、拖动要花的时间算进步骤的默认超时：超时从步骤开始算，等控件可操作已经用掉一些，
	 * 再按住 3 秒很容易超过运行配置的 UI 等待上限，步骤就被判超时了。不限时（-1）不用加。
	 */
	void ExtendTimeoutForPress(FGameTestStepContext& InContext, int32 InPressMs)
	{
		if (InContext.DefaultTimeoutMs > 0 && InPressMs > 0)
		{
			InContext.DefaultTimeoutMs += InPressMs;
		}
	}

	/**
	 * 每次真实指针点击写一行 LogGameTest：点了谁、屏幕坐标、带着哪些按住的键、按下被谁接住。
	 * 「录的时候点开了、回放没点开」这类问题，光看步骤成功没法查，要能在日志里看到点击到底送到了哪。
	 */
	void LogClick(const FJsonObject& InPayload, const FActionable& InTarget, const FString& InPressName, const FString& InFailure)
	{
		FString Handler = TEXT("（没人接住按下）");
		bool bHandled = false;
		if (InPayload.TryGetBoolField(TEXT("handled"), bHandled) && bHandled)
		{
			InPayload.TryGetStringField(TEXT("handler"), Handler);
		}
		else if (InPayload.HasField(TEXT("handler")))
		{
			InPayload.TryGetStringField(TEXT("handler"), Handler);
		}
		FString HeldKeys;
		InPayload.TryGetStringField(TEXT("heldKeys"), HeldKeys);
		FString Picked;
		InPayload.TryGetStringField(TEXT("picked"), Picked);
		UE_LOG(LogGameTest, Display, TEXT("点击 %s：%s 在屏幕 (%.0f, %.0f)，按住的键：%s；按下：%s%s%s"),
			*InTarget.Path, *InPressName, InTarget.Screen.X, InTarget.Screen.Y,
			HeldKeys.IsEmpty() ? TEXT("无") : *HeldKeys, *Handler,
			Picked.IsEmpty() ? TEXT("") : *FString::Printf(TEXT("；%s"), *Picked),
			InFailure.IsEmpty() ? TEXT("") : *FString::Printf(TEXT("；失败：%s"), *InFailure));
	}

	/** 读步骤通用的 at（控件内的点，默认中心）。 */
	FVector2D ReadAt(const FJsonObject& InParams, FString& OutError, bool& bOutOk)
	{
		FVector2D At(0.5, 0.5);
		bOutOk = ReadPoint(InParams, TEXT("at"), At, OutError);
		return At;
	}
}

namespace GameTestPointerDetail
{

	EGameTestStepStatus RunClickPointer(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		bool bOk = true;
		const FVector2D At = ReadAt(Params, InContext.Message, bOk);
		FPress Press;
		int32 HoldMs = 0;
		if (!bOk || !ReadPress(Params, InContext.ClickVia, Press, InContext.Message)
			|| !ReadPressMs(Params, TEXT("holdMs"), TEXT("按住多久再松开，即长按；0 或不写是点一下"), HoldMs, InContext.Message))
		{
			return GameTestHandlers::StepFailed;
		}

		// 先解析一次：解析得到就记下来让视口高亮框出它；解析不到不算失败，进入等待。
		TSharedPtr<FGameTestWidgetNode> Initial;
		FString Ignored;
		GameTestHandlers::TryResolveStepTarget(InContext, Initial, Ignored);

		enum class EStage : uint8 { Wait, Down, Up };
		struct FState
		{
			EStage Stage = EStage::Wait;
			FWaitState Wait;
			FActionable Target;
			uint64 MarkFrame = 0;
			/** 按下的时刻（长按按 holdMs 数时间）。 */
			double DownAt = 0.0;
			FPress Press;
			bool bDownOk = true;
			FString DownFailure;
			/** 鼠标键或手指按下了还没松开：步骤中途超时或取消时由收尾松开。 */
			bool bHeld = false;
		};
		const TSharedRef<FState> State = MakeShared<FState>();
		State->Press = Press;
		const FString Target = InContext.Step->Target;
		const TSharedPtr<FJsonObject> StepParams = InContext.Step->Params;
		TMap<FString, TWeakObjectPtr<UWidget>>* Handles = InContext.Handles;
		const TSharedPtr<FJsonObject> Payload = InContext.Payload;
		InContext.PendingProgress = MakeShared<FString>();
		InContext.PendingFailure = MakeShared<FString>();
		const TSharedPtr<FString> Progress = InContext.PendingProgress;
		const TSharedPtr<FString> Failure = InContext.PendingFailure;

		InContext.DefaultTimeoutMs = InContext.UiWaitDefault();
		ExtendTimeoutForPress(InContext, HoldMs);
		InContext.Message = FString::Printf(TEXT("%s%s %s"), HoldMs > 0 ? TEXT("长按") : TEXT("点击"), Press.bTouch ? TEXT("（触摸）") : TEXT(""), *GameTestHandlers::DescribeTarget(Target));
		if (HoldMs > 0)
		{
			InContext.Message += FString::Printf(TEXT("，按住 %.1f 秒"), HoldMs / 1000.0);
		}
		// 按下后超时或被取消：执行器不再调谓词，这里把键松开，后面的步骤不会在「按住」下跑。
		InContext.PendingCleanup = [State]()
		{
			if (State->bHeld)
			{
				State->Press.Release();
				State->bHeld = false;
			}
		};
		// 这一步自己写了 via=pointer 是在测遮挡本身，挡住就照旧等到超时；从场景、运行配置继承来的才允许改用代码点击。
		const bool bExplicitPointer = Params.HasField(TEXT("via"));
		InContext.PendingPredicate = [State, Target, StepParams, Handles, Payload, Progress, Failure, At, bExplicitPointer, HoldMs](double)
		{
			FString Message;
			switch (State->Stage)
			{
			case EStage::Wait:
				if (!CheckActionable(Target, Handles, GameTestHintPick::GetHint(StepParams), At, /*bInNeedHit=*/true, State->Wait, State->Target, *Progress))
				{
					// 引导遮罩这类只留一个洞的界面挡住了真实鼠标：挡够久就改用代码点击（调按钮的委托，不受遮挡影响）。
					if (!bExplicitPointer && !State->Wait.BlockedBy.IsEmpty() && State->Target.Slate.IsValid()
						&& GameTestClock::Now() - State->Wait.BlockedSince >= PointerBlockedFallbackSeconds)
					{
						const FString Fallback = FString::Printf(TEXT("真实鼠标的点击点被 %s 挡住 %.1f 秒，改用代码点击"),
							*State->Wait.BlockedBy, PointerBlockedFallbackSeconds);
						const bool bClicked = GameTestCodeClick::Click(State->Target.Slate, State->Target.Screen, *Payload, Message);
						Payload->SetStringField(TEXT("path"), State->Target.Path);
						Payload->SetStringField(TEXT("how"), Message);
						Payload->SetStringField(TEXT("fallback"), Fallback);
						WriteTargetNotes(*Payload, State->Target);
						if (!bClicked)
						{
							*Failure = FString::Printf(TEXT("%s，但代码点击也失败：%s"), *Fallback, *Message);
						}
						UE_LOG(LogGameTest, Display, TEXT("点击 %s：%s；%s"), *State->Target.Path, *Fallback, *Message);
						return true;
					}
					return false;
				}
				State->Press.Hover(State->Target.Screen, Message);
				State->Stage = EStage::Down;
				State->MarkFrame = GFrameCounter;
				return false;

			case EStage::Down:
				// 移过去之后隔一帧再按：让悬停先生效（按钮松开时要还悬停在上面才算点击）。
				if (GFrameCounter <= State->MarkFrame)
				{
					return false;
				}
				{
					// 按下前记下回放按住的键（Alt 之类）：点击的效果常常取决于它，结果和日志里都要看得到。
					const FString HeldKeys = GameTestInput::DescribeHeldKeys();
					if (!HeldKeys.IsEmpty())
					{
						Payload->SetStringField(TEXT("heldKeys"), HeldKeys);
					}
				}
				State->Press.Down(State->Target.Screen, Message);
				State->DownAt = GameTestClock::Now();
				State->bHeld = true;
				State->bDownOk = State->Press.CheckDown(State->Target.Slate, State->Target.Path, *Payload, State->DownFailure);
				State->Stage = EStage::Up;
				State->MarkFrame = GFrameCounter;
				return false;

			case EStage::Up:
			default:
				if (GFrameCounter <= State->MarkFrame)
				{
					return false;
				}
				// 长按：按下接对了才按满时间；没接对马上松开，不白等
				if (State->bDownOk && HoldMs > 0 && GameTestClock::Now() - State->DownAt < HoldMs / 1000.0)
				{
					*Progress = FString::Printf(TEXT("按住中（%.1f / %.1f 秒）"), GameTestClock::Now() - State->DownAt, HoldMs / 1000.0);
					return false;
				}
				// 按下没接对也要松开：不留按住的键。
				State->Press.Up(State->Target.Screen, Message);
				State->bHeld = false;
				Payload->SetStringField(TEXT("path"), State->Target.Path);
				WriteTargetNotes(*Payload, State->Target);
				Payload->SetNumberField(TEXT("screenX"), State->Target.Screen.X);
				Payload->SetNumberField(TEXT("screenY"), State->Target.Screen.Y);
				if (HoldMs > 0)
				{
					Payload->SetNumberField(TEXT("heldMs"), FMath::RoundToInt((GameTestClock::Now() - State->DownAt) * 1000.0));
				}
				if (!State->bDownOk)
				{
					*Failure = State->DownFailure;
				}
				LogClick(*Payload, State->Target, State->Press.Name(), State->bDownOk ? FString() : State->DownFailure);
				return true;
			}
		};
		return GameTestHandlers::StepPending;
	}

	/**
	 * 不动真实鼠标的点击（click 的默认方式）：和真实指针一样先等控件可操作（出现、可见、可用、位置稳定），
	 * 但不要求点击点没被挡住——调的是对象的委托，挡没挡住不影响；然后交给 GameTestCodeClick。
	 */
	EGameTestStepStatus RunClickCode(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		bool bOk = true;
		const FVector2D At = ReadAt(Params, InContext.Message, bOk);
		if (!bOk)
		{
			return GameTestHandlers::StepFailed;
		}

		TSharedPtr<FGameTestWidgetNode> Initial;
		FString Ignored;
		GameTestHandlers::TryResolveStepTarget(InContext, Initial, Ignored);

		struct FState
		{
			FWaitState Wait;
			FActionable Target;
		};
		const TSharedRef<FState> State = MakeShared<FState>();
		const FString Target = InContext.Step->Target;
		const TSharedPtr<FJsonObject> StepParams = InContext.Step->Params;
		TMap<FString, TWeakObjectPtr<UWidget>>* Handles = InContext.Handles;
		const TSharedPtr<FJsonObject> Payload = InContext.Payload;
		InContext.PendingProgress = MakeShared<FString>();
		InContext.PendingFailure = MakeShared<FString>();
		const TSharedPtr<FString> Progress = InContext.PendingProgress;
		const TSharedPtr<FString> Failure = InContext.PendingFailure;

		InContext.DefaultTimeoutMs = InContext.UiWaitDefault();
		InContext.Message = FString::Printf(TEXT("点击 %s"), *GameTestHandlers::DescribeTarget(Target));
		InContext.PendingPredicate = [State, Target, StepParams, Handles, Payload, Progress, Failure, At](double)
		{
			if (!CheckActionable(Target, Handles, GameTestHintPick::GetHint(StepParams), At, /*bInNeedHit=*/false, State->Wait, State->Target, *Progress))
			{
				return false;
			}
			FString Message;
			const bool bClicked = GameTestCodeClick::Click(State->Target.Slate, State->Target.Screen, *Payload, Message);
			Payload->SetStringField(TEXT("path"), State->Target.Path);
			Payload->SetStringField(TEXT("how"), Message);
			WriteTargetNotes(*Payload, State->Target);
			if (!bClicked)
			{
				*Failure = FString::Printf(TEXT("点 %s 失败：%s"), *State->Target.Path, *Message);
			}
			FString Clicked;
			Payload->TryGetStringField(TEXT("clicked"), Clicked);
			UE_LOG(LogGameTest, Display, TEXT("点击 %s（不动鼠标）：%s%s"), *State->Target.Path,
				bClicked ? *FString::Printf(TEXT("调了 %s，%s"), *Clicked, *Message) : *FString::Printf(TEXT("失败：%s"), *Message),
				State->Target.PickNote.IsEmpty() ? TEXT("") : *FString::Printf(TEXT("；%s"), *State->Target.PickNote));
			return true;
		};
		return GameTestHandlers::StepPending;
	}

	EGameTestStepStatus RunDrag(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		bool bOk = true;
		const FVector2D At = ReadAt(Params, InContext.Message, bOk);
		FPress Press;
		int32 DurationMs = 0;
		int32 HoldMs = 0;
		int32 PressMs = 0;
		if (!bOk || !ReadPress(Params, InContext.ClickVia, Press, InContext.Message)
			|| !ReadPressMs(Params, TEXT("durationMs"), TEXT("从按下到移到终点花多久；不写是 8 帧移完"), DurationMs, InContext.Message)
			|| !ReadPressMs(Params, TEXT("holdMs"), TEXT("移到终点后按住多久再松开，推摇杆走一段路用"), HoldMs, InContext.Message)
			|| !ReadPressMs(Params, TEXT("pressMs"), TEXT("按下后先在起点按住多久再开始移动，即先长按再拖"), PressMs, InContext.Message))
		{
			return GameTestHandlers::StepFailed;
		}

		// toTarget 和 target 一样是部件写法（v4），转成内部 target 字符串
		FString ToTarget;
		FString ToTargetError;
		if (!GameTestHandlers::TargetText(Params, TEXT("toTarget"), ToTarget, ToTargetError))
		{
			InContext.Message = ToTargetError;
			return GameTestHandlers::StepFailed;
		}
		FVector2D ToAt(0.5, 0.5);
		if (!ReadPoint(Params, TEXT("toAt"), ToAt, InContext.Message))
		{
			return GameTestHandlers::StepFailed;
		}
		FVector2D By = FVector2D::ZeroVector;
		const bool bHasBy = Params.HasField(TEXT("by"));
		if (bHasBy)
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (!Params.TryGetArrayField(TEXT("by"), Values) || Values == nullptr || Values->Num() != 2)
			{
				InContext.Message = TEXT("by 要写成 [dx, dy]（按视口尺寸归一化的位移，可以是负数）");
				return GameTestHandlers::StepFailed;
			}
			By = FVector2D((*Values)[0]->AsNumber(), (*Values)[1]->AsNumber());
		}
		if (ToTarget.IsEmpty() == !bHasBy)
		{
			InContext.Message = TEXT("drag 要给 toTarget（拖到哪个控件）或 by（位移），二选一");
			return GameTestHandlers::StepFailed;
		}

		TSharedPtr<FGameTestWidgetNode> Initial;
		FString Ignored;
		GameTestHandlers::TryResolveStepTarget(InContext, Initial, Ignored);

		/** 拖动分几帧移过去：一下跳到终点，有的控件识别不出拖动。 */
		constexpr int32 MoveFrames = 8;

		enum class EStage : uint8 { Wait, Down, Press, Move, Hold, Up };
		struct FState
		{
			EStage Stage = EStage::Wait;
			FWaitState Wait;
			FActionable Target;
			FVector2D End = FVector2D::ZeroVector;
			int32 MoveIndex = 0;
			uint64 MarkFrame = 0;
			/** 开始移动、移到终点的时刻（按 durationMs、holdMs 数时间）。 */
			double DownAt = 0.0;
			double MoveAt = 0.0;
			double ArriveAt = 0.0;
			/** 移到终点了：松开在终点；按下没接对、没移动时松开在起点。 */
			bool bArrived = false;
			FPress Press;
			bool bDownOk = true;
			FString DownFailure;
			/** 鼠标键或手指按下了还没松开：步骤中途超时或取消时由收尾松开。 */
			bool bHeld = false;
		};
		const TSharedRef<FState> State = MakeShared<FState>();
		State->Press = Press;
		const FString Target = InContext.Step->Target;
		const TSharedPtr<FJsonObject> StepParams = InContext.Step->Params;
		TMap<FString, TWeakObjectPtr<UWidget>>* Handles = InContext.Handles;
		const TSharedPtr<FJsonObject> Payload = InContext.Payload;
		InContext.PendingProgress = MakeShared<FString>();
		InContext.PendingFailure = MakeShared<FString>();
		const TSharedPtr<FString> Progress = InContext.PendingProgress;
		const TSharedPtr<FString> Failure = InContext.PendingFailure;

		InContext.DefaultTimeoutMs = InContext.UiWaitDefault();
		ExtendTimeoutForPress(InContext, PressMs + DurationMs + HoldMs);
		InContext.Message = ToTarget.IsEmpty()
			? FString::Printf(TEXT("从 %s %s (%.2f, %.2f)"), *GameTestHandlers::DescribeTarget(Target), Press.bTouch ? TEXT("触摸拖动") : TEXT("拖动"), By.X, By.Y)
			: FString::Printf(TEXT("把 %s %s到 %s"), *GameTestHandlers::DescribeTarget(Target), Press.bTouch ? TEXT("触摸拖") : TEXT("拖"), *GameTestHandlers::DescribeTarget(ToTarget));
		if (PressMs > 0)
		{
			InContext.Message += FString::Printf(TEXT("，先长按 %.1f 秒"), PressMs / 1000.0);
		}
		if (DurationMs > 0)
		{
			InContext.Message += FString::Printf(TEXT("，用 %.1f 秒拖过去"), DurationMs / 1000.0);
		}
		if (HoldMs > 0)
		{
			InContext.Message += FString::Printf(TEXT("，到了按住 %.1f 秒"), HoldMs / 1000.0);
		}
		// 按下后超时或被取消：执行器不再调谓词，这里把键松开，后面的步骤不会在「按住」下跑。
		InContext.PendingCleanup = [State]()
		{
			if (State->bHeld)
			{
				State->Press.Release();
				State->bHeld = false;
			}
		};
		InContext.PendingPredicate = [State, Target, StepParams, Handles, Payload, Progress, Failure, At, ToTarget, ToAt, By, DurationMs, HoldMs, PressMs](double)
		{
			FString Message;
			switch (State->Stage)
			{
			case EStage::Wait:
				// 拖动的起点不要求没被挡住（2.19.1）：拖动柄、摇杆常常盖在透明的触控层下面，真手指按下去也是落在最上面那层，
				// 谁接住由按下后的核对写明；要求没被挡住会让步骤一直等到超时，拖动根本不做。
				if (!CheckActionable(Target, Handles, GameTestHintPick::GetHint(StepParams), At, /*bInNeedHit=*/false, State->Wait, State->Target, *Progress))
				{
					return false;
				}
				State->Press.Hover(State->Target.Screen, Message);
				State->Stage = EStage::Down;
				State->MarkFrame = GFrameCounter;
				return false;

			case EStage::Down:
			{
				if (GFrameCounter <= State->MarkFrame)
				{
					return false;
				}

				// 终点在按下前算好：toTarget 只要求解析得到、有几何，不要求没被挡住（拖过去的东西常常盖在上面）。
				if (!ToTarget.IsEmpty())
				{
					TSharedPtr<FGameTestWidgetNode> EndNode;
					FString EndError;
					const TSharedPtr<SWidget> EndSlate = GameTestHandlers::TryResolveTarget(ToTarget, Handles, EndNode, EndError) ? SlateOf(*EndNode) : nullptr;
					if (!EndSlate.IsValid())
					{
						*Progress = FString::Printf(TEXT("终点 %s 还没出现：%s"), *GameTestHandlers::DescribeTarget(ToTarget), *EndError);
						return false;
					}
					const FGeometry& EndGeometry = EndSlate->GetCachedGeometry();
					State->End = FVector2D(EndGeometry.LocalToAbsolute(FVector2D(EndGeometry.GetLocalSize()) * ToAt));
				}
				else
				{
					const TSharedPtr<SWidget> Viewport = GameTestSlate::GetGameViewportWidget();
					const FVector2D ViewSize = Viewport.IsValid() ? FVector2D(Viewport->GetCachedGeometry().GetAbsoluteSize()) : FVector2D::ZeroVector;
					State->End = State->Target.Screen + FVector2D(By.X * ViewSize.X, By.Y * ViewSize.Y);
				}

				State->Press.Down(State->Target.Screen, Message);
				State->bHeld = true;
				State->bDownOk = State->Press.CheckDown(State->Target.Slate, State->Target.Path, *Payload, State->DownFailure);
				// 接住的不是目标也照常拖完（2.19.1）：以前当场松开，游戏里实际处理这次拖动的逻辑（视口、外层面板）根本看不到移动；
				// 不对的话结束时照旧判失败，结果里有 handler
				State->Stage = PressMs > 0 ? EStage::Press : EStage::Move;
				State->MarkFrame = GFrameCounter;
				State->DownAt = GameTestClock::Now();
				State->MoveAt = State->DownAt;
				return false;
			}

			case EStage::Press:
				// 先在起点按住（长按后才进入拖动的界面）：手指不动时真机也不发移动事件，只等时间到
				if (GameTestClock::Now() - State->DownAt < PressMs / 1000.0)
				{
					*Progress = FString::Printf(TEXT("长按中（%.1f / %.1f 秒）"), GameTestClock::Now() - State->DownAt, PressMs / 1000.0);
					return false;
				}
				State->Stage = EStage::Move;
				State->MarkFrame = GFrameCounter;
				State->MoveAt = GameTestClock::Now();
				return false;

			case EStage::Move:
			{
				if (GFrameCounter <= State->MarkFrame)
				{
					return false;
				}
				// 没写 durationMs 按帧数移（老行为，8 帧）；写了按时间移，每帧移到该到的位置，帧率高低都是这么久
				++State->MoveIndex;
				const double Alpha = DurationMs > 0
					? FMath::Clamp((GameTestClock::Now() - State->MoveAt) / (DurationMs / 1000.0), 0.0, 1.0)
					: FMath::Clamp(static_cast<double>(State->MoveIndex) / MoveFrames, 0.0, 1.0);
				State->Press.Move(FMath::Lerp(State->Target.Screen, State->End, Alpha), Message);
				State->MarkFrame = GFrameCounter;
				if (Alpha >= 1.0)
				{
					State->bArrived = true;
					State->ArriveAt = GameTestClock::Now();
					State->Stage = HoldMs > 0 ? EStage::Hold : EStage::Up;
				}
				else if (DurationMs > 0)
				{
					*Progress = FString::Printf(TEXT("拖动中（%.0f%%）"), Alpha * 100.0);
				}
				return false;
			}

			case EStage::Hold:
				// 停在终点按住不放（摇杆推着走）：手指不动时真机也不发移动事件，这里只等时间到
				if (GameTestClock::Now() - State->ArriveAt < HoldMs / 1000.0)
				{
					*Progress = FString::Printf(TEXT("按住中（%.1f / %.1f 秒）"), GameTestClock::Now() - State->ArriveAt, HoldMs / 1000.0);
					return false;
				}
				State->Stage = EStage::Up;
				State->MarkFrame = GFrameCounter;
				return false;

			case EStage::Up:
			default:
				if (GFrameCounter <= State->MarkFrame)
				{
					return false;
				}
				// 松开在终点（没移到终点就被取消时由收尾松开）
				if (HoldMs > 0 && State->bArrived)
				{
					Payload->SetNumberField(TEXT("heldMs"), FMath::RoundToInt((GameTestClock::Now() - State->ArriveAt) * 1000.0));
				}
				State->Press.Up(State->bArrived ? State->End : State->Target.Screen, Message);
				State->bHeld = false;
				Payload->SetStringField(TEXT("path"), State->Target.Path);
				WriteTargetNotes(*Payload, State->Target);
				if (!State->bDownOk)
				{
					*Failure = State->DownFailure;
				}
				return true;
			}
		};
		return GameTestHandlers::StepPending;
	}

	EGameTestStepStatus RunWheel(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		double Delta = 0.0;
		if (!GameTestJson::TryGetNumber(Params, TEXT("delta"), Delta) || FMath::IsNearlyZero(Delta))
		{
			InContext.Message = TEXT("wheel 需要 delta（滚几格，正数向上、负数向下）");
			return GameTestHandlers::StepFailed;
		}

		// 没给 target：在光标当前位置滚（游戏画面上的缩放之类，先用 input.cursor 摆好光标）。
		if (InContext.Step->Target.IsEmpty())
		{
			if (!GameTestInput::SendWheel(static_cast<float>(Delta), InContext.Message))
			{
				return GameTestHandlers::StepFailed;
			}
			return GameTestHandlers::StepSucceeded;
		}

		bool bOk = true;
		const FVector2D At = ReadAt(Params, InContext.Message, bOk);
		if (!bOk)
		{
			return GameTestHandlers::StepFailed;
		}

		TSharedPtr<FGameTestWidgetNode> Initial;
		FString Ignored;
		GameTestHandlers::TryResolveStepTarget(InContext, Initial, Ignored);

		struct FState
		{
			bool bMoved = false;
			FWaitState Wait;
			FActionable Target;
			uint64 MarkFrame = 0;
		};
		const TSharedRef<FState> State = MakeShared<FState>();
		const FString Target = InContext.Step->Target;
		const TSharedPtr<FJsonObject> StepParams = InContext.Step->Params;
		TMap<FString, TWeakObjectPtr<UWidget>>* Handles = InContext.Handles;
		const TSharedPtr<FJsonObject> Payload = InContext.Payload;
		InContext.PendingProgress = MakeShared<FString>();
		const TSharedPtr<FString> Progress = InContext.PendingProgress;

		InContext.DefaultTimeoutMs = InContext.UiWaitDefault();
		InContext.Message = FString::Printf(TEXT("在 %s 上滚动 %.1f"), *GameTestHandlers::DescribeTarget(Target), Delta);
		InContext.PendingPredicate = [State, Target, StepParams, Handles, Payload, Progress, At, Delta](double)
		{
			FString Message;
			if (!State->bMoved)
			{
				if (!CheckActionable(Target, Handles, GameTestHintPick::GetHint(StepParams), At, /*bInNeedHit=*/true, State->Wait, State->Target, *Progress))
				{
					return false;
				}
				GameTestInput::MovePointerTo(State->Target.Screen, Message);
				State->bMoved = true;
				State->MarkFrame = GFrameCounter;
				return false;
			}
			if (GFrameCounter <= State->MarkFrame)
			{
				return false;
			}
			GameTestInput::SendWheel(static_cast<float>(Delta), Message);
			Payload->SetStringField(TEXT("path"), State->Target.Path);
			WriteTargetNotes(*Payload, State->Target);
			return true;
		};
		return GameTestHandlers::StepPending;
	}

	EGameTestStepStatus RunTypeKeys(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;
		FString Text;
		if (!GameTestJson::TryGetString(Params, TEXT("text"), Text))
		{
			InContext.Message = TEXT("type 需要 text");
			return GameTestHandlers::StepFailed;
		}
		bool bCommit = false;
		GameTestJson::TryGetBool(Params, TEXT("commit"), bCommit);
		bool bAppend = false;
		GameTestJson::TryGetBool(Params, TEXT("append"), bAppend);

		TSharedPtr<FGameTestWidgetNode> Initial;
		FString Ignored;
		GameTestHandlers::TryResolveStepTarget(InContext, Initial, Ignored);

		struct FState
		{
			FWaitState Wait;
			FActionable Target;
		};
		const TSharedRef<FState> State = MakeShared<FState>();
		const FString Target = InContext.Step->Target;
		const TSharedPtr<FJsonObject> StepParams = InContext.Step->Params;
		TMap<FString, TWeakObjectPtr<UWidget>>* Handles = InContext.Handles;
		const TSharedPtr<FJsonObject> Payload = InContext.Payload;
		InContext.PendingProgress = MakeShared<FString>();
		InContext.PendingFailure = MakeShared<FString>();
		const TSharedPtr<FString> Progress = InContext.PendingProgress;
		const TSharedPtr<FString> Failure = InContext.PendingFailure;

		InContext.DefaultTimeoutMs = InContext.UiWaitDefault();
		InContext.Message = FString::Printf(TEXT("在 %s 输入「%s」%s"), *GameTestHandlers::DescribeTarget(Target), *Text, bCommit ? TEXT("并回车") : TEXT(""));
		InContext.PendingPredicate = [State, Target, StepParams, Handles, Payload, Progress, Failure, Text, bCommit, bAppend](double)
		{
			// 打字不要求点击点没被挡住：焦点直接给控件，不经过鼠标。
			if (!CheckActionable(Target, Handles, GameTestHintPick::GetHint(StepParams), FVector2D(0.5, 0.5), /*bInNeedHit=*/false, State->Wait, State->Target, *Progress))
			{
				return false;
			}

			FSlateApplication& App = FSlateApplication::Get();
			App.SetUserFocus(0, State->Target.Slate, EFocusCause::SetDirectly);
			if (!GameTestSlate::IsSelfOrAncestor(State->Target.Slate.Get(), App.GetUserFocusedWidget(0)))
			{
				*Failure = FString::Printf(TEXT("%s 不接受键盘焦点，没法打字（它是输入框吗？）；焦点在 %s"),
					*State->Target.Path, *GameTestSlate::Describe(App.GetUserFocusedWidget(0)));
				return true;
			}

			FString Message;
			if (!bAppend)
			{
				GameTestInput::SendSelectAll(Message);
			}
			GameTestInput::SendCharacters(Text, Message);
			if (bCommit)
			{
				GameTestInput::SendKeyTo(EKeys::Enter, /*bInDown=*/true, State->Target.Slate, Message);
				GameTestInput::SendKeyTo(EKeys::Enter, /*bInDown=*/false, State->Target.Slate, Message);
			}
			Payload->SetStringField(TEXT("path"), State->Target.Path);
			WriteTargetNotes(*Payload, State->Target);
			Payload->SetStringField(TEXT("text"), Text);
			return true;
		};
		return GameTestHandlers::StepPending;
	}
}

namespace GameTestHandlers
{
	EGameTestStepStatus HandleClickPointer(FGameTestStepContext& InContext)
	{
		return GameTestPointerDetail::RunClickPointer(InContext);
	}

	EGameTestStepStatus HandleClickCode(FGameTestStepContext& InContext)
	{
		return GameTestPointerDetail::RunClickCode(InContext);
	}

	EGameTestStepStatus HandleDrag(FGameTestStepContext& InContext)
	{
		return GameTestPointerDetail::RunDrag(InContext);
	}

	EGameTestStepStatus HandleWheel(FGameTestStepContext& InContext)
	{
		return GameTestPointerDetail::RunWheel(InContext);
	}

	EGameTestStepStatus HandleTypeKeys(FGameTestStepContext& InContext)
	{
		return GameTestPointerDetail::RunTypeKeys(InContext);
	}
}
