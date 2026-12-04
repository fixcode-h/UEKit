// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Overlay/GameTestClickMark.h"

namespace
{
	/** 进程里只有一份：点击只发生在游戏线程上，覆盖层也在游戏线程上读。 */
	GameTestClickMark::FMark GLastClickMark;
}

void GameTestClickMark::Note(const FVector2D& InScreen, EKind InKind)
{
	GLastClickMark.Serial += 1;
	GLastClickMark.Screen = InScreen;
	GLastClickMark.Kind = InKind;
}

const GameTestClickMark::FMark& GameTestClickMark::Last()
{
	return GLastClickMark;
}

const TCHAR* GameTestClickMark::KindText(EKind InKind)
{
	switch (InKind)
	{
	case EKind::Pointer:
		return TEXT("真实鼠标");
	case EKind::Code:
		return TEXT("代码点击");
	case EKind::Touch:
		return TEXT("触摸");
	default:
		return TEXT("虚拟鼠标");
	}
}
