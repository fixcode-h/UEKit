// Copyright Epic Games, Inc. All Rights Reserved.

#include "Observe/Ref/GameTestScreenWalk.h"

#include "Observe/GameTestItemKey.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/DynamicEntryBoxBase.h"
#include "Components/ListViewBase.h"
#include "Components/PanelWidget.h"

namespace GameTestScreenWalkImpl
{
	/** 界面套界面、条目套列表的层数上限：防异常的树把栈走爆。 */
	constexpr int32 MaxWalkDepth = 64;

	struct FWalkState
	{
		TSet<const UWidget*> Seen;
		bool bStopped = false;
	};

	void WalkAt(const FGameTestScreenVisit& InVisit, int32 InDepth, FWalkState& InState, TFunctionRef<bool(const FGameTestScreenVisit&)> InCallback)
	{
		UWidget* Widget = InVisit.Widget;
		if (InState.bStopped || !IsValid(Widget) || InDepth > MaxWalkDepth || InState.Seen.Contains(Widget))
		{
			return;
		}
		InState.Seen.Add(Widget);
		if (!InCallback(InVisit))
		{
			InState.bStopped = true;
			return;
		}
		if (UUserWidget* User = Cast<UUserWidget>(Widget))
		{
			if (User->WidgetTree != nullptr && User->WidgetTree->RootWidget != nullptr)
			{
				FGameTestScreenVisit Child;
				Child.Widget = User->WidgetTree->RootWidget;
				WalkAt(Child, InDepth + 1, InState, InCallback);
			}
			return;
		}
		if (UPanelWidget* Panel = Cast<UPanelWidget>(Widget))
		{
			for (int32 Index = 0; Index < Panel->GetChildrenCount(); ++Index)
			{
				FGameTestScreenVisit Child;
				Child.Widget = Panel->GetChildAt(Index);
				WalkAt(Child, InDepth + 1, InState, InCallback);
			}
			return;
		}
		// 条目控件是运行时生成的，不在任何 WidgetTree 里：从容器取此刻显示出来的那些（没显示的 ListView 条目只有数据，没有控件）
		if (!Widget->IsA<UListViewBase>() && !Widget->IsA<UDynamicEntryBoxBase>())
		{
			return;
		}
		TArray<FGameTestKeyEntry> Entries;
		if (!GameTestItemKey::CollectEntries(Widget, Entries))
		{
			return;
		}
		for (const FGameTestKeyEntry& Entry : Entries)
		{
			UWidget* EntryWidget = Entry.Widget.Get();
			if (EntryWidget == nullptr)
			{
				continue;
			}
			FGameTestScreenVisit Child;
			Child.Widget = EntryWidget;
			Child.Item = Entry.Item.Get();
			Child.Index = Entry.Index;
			Child.Container = Widget;
			WalkAt(Child, InDepth + 1, InState, InCallback);
		}
	}
}

void GameTestScreenWalk::Walk(UWidget* InRoot, TFunctionRef<bool(const FGameTestScreenVisit&)> InVisit)
{
	GameTestScreenWalkImpl::FWalkState State;
	FGameTestScreenVisit Root;
	Root.Widget = InRoot;
	GameTestScreenWalkImpl::WalkAt(Root, 0, State, InVisit);
}
