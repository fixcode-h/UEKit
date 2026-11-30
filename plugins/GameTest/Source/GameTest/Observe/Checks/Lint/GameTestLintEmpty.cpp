// Copyright Epic Games, Inc. All Rights Reserved.

// ui.lint 的规则：空文本（empty，默认不查）。

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Observe/GameTestWidgetNode.h"

#include "Components/Widget.h"
#include "Widgets/SWidget.h"

namespace GameTestLintEmptyImpl
{
	/** 看得见的文字控件是空的（有的界面故意留空，默认不查）。 */
	class FRule final : public IGameTestUiLintRule
	{
	public:
		virtual FName GetKey() const override { return TEXT("empty"); }
		virtual FString GetSummary() const override { return TEXT("看得见的文字控件是空的（默认不查，rules 里写 empty 才查）"); }
		virtual bool IsDefault() const override { return false; }

		virtual void Check(const FGameTestLintContext& InContext, TArray<FGameTestLintIssue>& OutIssues) const override
		{
			for (const FGameTestLintNode& Node : InContext.Nodes)
			{
				if (Node.bText && Node.Node.IsValid() && Node.Node->Text.TrimStartAndEnd().IsEmpty())
				{
					OutIssues.Add(GameTestUiLint::MakeIssue(GetKey(), Node, TEXT("文字是空的")));
				}
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterLintEmpty()
	{
		FGameTestUiLintRules::Get().Register(MakeShared<GameTestLintEmptyImpl::FRule>());
	}
}
