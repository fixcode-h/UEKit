// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

class UObject;
class UWidget;

/** 走到的一个控件；是 ListView 族 / DynamicEntryBox 生成的条目时带上条目信息。 */
struct GAMETEST_API FGameTestScreenVisit
{
	UWidget* Widget = nullptr;
	/** ListView 族条目的数据对象；其他为空。 */
	UObject* Item = nullptr;
	/** 条目在容器里第几个；不是条目时 INDEX_NONE。 */
	int32 Index = INDEX_NONE;
	/** 条目所在的容器控件；不是条目时为空。 */
	UWidget* Container = nullptr;
};

/**
 * 屏上 UMG 控件的统一走法（docs/game-test-ref.md 第 1 节 `in: screen`、7.1 `gt.tree`）：
 * 界面的 WidgetTree、面板子项、嵌套界面，以及 ListView 族、DynamicEntryBox 此刻显示出来的条目控件。
 * 以前按规则找界面只走 WidgetTree，列表条目（运行时生成、不在 WidgetTree 里）在面板选对象和 gt.tree 里看得到、按规则却找不到；
 * 引用解析和选对象面板看到的同一批控件都走这里，两边才对得上。
 */
namespace GameTestScreenWalk
{
	/** 从 InRoot（含它自己）往下按树的顺序走；InVisit 返回 false 停下。同一个控件只走一次。 */
	GAMETEST_API void Walk(UWidget* InRoot, TFunctionRef<bool(const FGameTestScreenVisit&)> InVisit);
}
