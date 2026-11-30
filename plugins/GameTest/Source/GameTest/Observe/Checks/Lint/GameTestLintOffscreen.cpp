// Copyright Epic Games, Inc. All Rights Reserved.

// ui.lint 的规则：超出视口（offscreen）。

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Observe/GameTestWidgetNode.h"

#include "Components/Widget.h"
#include "Widgets/SWidget.h"

namespace GameTestLintOffscreenImpl
{
	class FRule final : public IGameTestUiLintRule
	{
	public:
		virtual FName GetKey() const override { return TEXT("offscreen"); }
		virtual FString GetSummary() const override { return TEXT("控件超出游戏视口（有一部分在画面外）"); }

		virtual void Check(const FGameTestLintContext& InContext, TArray<FGameTestLintIssue>& OutIssues) const override
		{
			if (!InContext.bHasViewport)
			{
				return;
			}
			for (const FGameTestLintNode& Node : InContext.Nodes)
			{
				const double Outside = Node.Rect.OutsideBy(InContext.Viewport);
				if (Outside > 2.0)
				{
					OutIssues.Add(GameTestUiLint::MakeIssue(GetKey(), Node, FString::Printf(TEXT("%s 超出视口 %.0f 像素"), *GameTestUiLint::NameOf(Node), Outside)));
				}
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterLintOffscreen()
	{
		FGameTestUiLintRules::Get().Register(MakeShared<GameTestLintOffscreenImpl::FRule>());
	}
}
