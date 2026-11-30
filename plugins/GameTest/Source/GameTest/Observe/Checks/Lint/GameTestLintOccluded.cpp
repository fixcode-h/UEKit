// Copyright Epic Games, Inc. All Rights Reserved.

// ui.lint 的规则：可点的控件被挡住（occluded）。

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Observe/GameTestHitTest.h"
#include "Observe/GameTestWidgetNode.h"

#include "Components/Widget.h"
#include "Widgets/SWidget.h"

namespace GameTestLintOccludedImpl
{
	class FRule final : public IGameTestUiLintRule
	{
	public:
		virtual FName GetKey() const override { return TEXT("occluded"); }
		virtual FString GetSummary() const override { return TEXT("可点的控件被挡住：点它中间命中的是别的控件"); }

		virtual void Check(const FGameTestLintContext& InContext, TArray<FGameTestLintIssue>& OutIssues) const override
		{
			for (const FGameTestLintNode& Node : InContext.Nodes)
			{
				UWidget* Widget = Node.Widget.Get();
				if (!Node.bClickable || !Node.bEnabled || Widget == nullptr)
				{
					continue;
				}
				GameTestHitTest::FResult Result;
				FString Error;
				if (GameTestHitTest::Probe(*Widget, FVector2D(0.5, 0.5), Result, Error) && !Result.bTargetHit)
				{
					OutIssues.Add(GameTestUiLint::MakeIssue(GetKey(), Node, FString::Printf(TEXT("%s 被挡住了，点中间命中的是 %s"), *GameTestUiLint::NameOf(Node),
						Result.TopDescription.IsEmpty() ? TEXT("别的控件") : *Result.TopDescription)));
				}
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterLintOccluded()
	{
		FGameTestUiLintRules::Get().Register(MakeShared<GameTestLintOccludedImpl::FRule>());
	}
}
