// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * 「刚才点在哪」的记录（2.12.0）：发鼠标事件、调按钮点击委托的地方各记一笔，运行覆盖层读它在画面上画点击标记。
 *
 * 为什么单独一份、不放进覆盖层：输入层（GameTestInput、GameTestCodeClick）不该知道 Slate 覆盖层的存在，
 * 它只记事实（屏幕坐标、怎么点的）；画不画、画成什么样由覆盖层决定。只在游戏线程上用。
 */
namespace GameTestClickMark
{
	/** 怎么点的：标记的样式和旁边的小字按它分。 */
	enum class EKind : uint8
	{
		/** 真实鼠标（移光标、按下松开） */
		Pointer,
		/** 虚拟鼠标事件（不动系统光标） */
		Virtual,
		/** 调控件的点击委托（不经鼠标）：点在控件上的哪一点只是示意 */
		Code,
		/** 合成触摸（手指按下，2.19.0）：触屏游戏只认触摸委托的界面用它 */
		Touch,
	};

	struct FMark
	{
		/** 每记一笔 +1；0 = 还没记过。 */
		int64 Serial = 0;
		/** 屏幕绝对坐标（和 FGeometry::GetAbsolutePosition、鼠标事件的 ScreenSpacePosition 同一套）。 */
		FVector2D Screen = FVector2D::ZeroVector;
		EKind Kind = EKind::Virtual;
	};

	/** 记一笔点击。 */
	GAMETEST_API void Note(const FVector2D& InScreen, EKind InKind);

	/** 最近一笔。 */
	GAMETEST_API const FMark& Last();

	/** 小字：真实鼠标 / 虚拟鼠标 / 代码点击。 */
	GAMETEST_API const TCHAR* KindText(EKind InKind);
}
