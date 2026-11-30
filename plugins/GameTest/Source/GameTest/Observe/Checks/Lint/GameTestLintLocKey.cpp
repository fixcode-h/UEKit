// Copyright Epic Games, Inc. All Rights Reserved.

// ui.lint 的规则：像没翻译的本地化键（lockey）。

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Observe/GameTestWidgetNode.h"

#include "Components/Widget.h"
#include "Widgets/SWidget.h"

namespace GameTestLintLocKeyImpl
{
	/** 屏上显示的是本地化键而不是翻译后的文字。 */
	class FRule final : public IGameTestUiLintRule
	{
	public:
		virtual FName GetKey() const override { return TEXT("lockey"); }
		virtual FString GetSummary() const override { return TEXT("显示的是没翻译的本地化键（#UI_Title、UI_BAG_TITLE、Bag.Title 这类）"); }

		virtual void Check(const FGameTestLintContext& InContext, TArray<FGameTestLintIssue>& OutIssues) const override
		{
			for (const FGameTestLintNode& Node : InContext.Nodes)
			{
				if (Node.bText && Node.Node.IsValid() && GameTestUiLint::LooksLikeLocKey(Node.Node->Text))
				{
					OutIssues.Add(GameTestUiLint::MakeIssue(GetKey(), Node, FString::Printf(TEXT("显示的像本地化键「%s」，没翻译或键写错了"), *Node.Node->Text.Left(60))));
				}
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterLintLocKey()
	{
		FGameTestUiLintRules::Get().Register(MakeShared<GameTestLintLocKeyImpl::FRule>());
	}
}
