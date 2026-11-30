// Copyright Epic Games, Inc. All Rights Reserved.

// ui.lint 的规则：两个可点的控件叠在一起（overlap）。

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Observe/GameTestSlate.h"
#include "Observe/GameTestWidgetNode.h"

#include "Components/Widget.h"
#include "Widgets/SWidget.h"

namespace GameTestLintOverlapImpl
{
	class FRule final : public IGameTestUiLintRule
	{
	public:
		/** 交叠面积超过较小那个的这么多才算：圆角、阴影挨着的不算。 */
		static constexpr double MinFraction = 0.3;

		virtual FName GetKey() const override { return TEXT("overlap"); }
		virtual FString GetSummary() const override { return TEXT("两个可点的控件叠在一起（交叠超过较小那个的 30%，嵌套的不算）"); }

		virtual void Check(const FGameTestLintContext& InContext, TArray<FGameTestLintIssue>& OutIssues) const override
		{
			for (int32 First = 0; First < InContext.Nodes.Num(); ++First)
			{
				const FGameTestLintNode& A = InContext.Nodes[First];
				const UWidget* WidgetA = A.Widget.Get();
				if (!A.bClickable || WidgetA == nullptr)
				{
					continue;
				}
				for (int32 Second = First + 1; Second < InContext.Nodes.Num(); ++Second)
				{
					const FGameTestLintNode& B = InContext.Nodes[Second];
					const UWidget* WidgetB = B.Widget.Get();
					if (!B.bClickable || WidgetB == nullptr)
					{
						continue;
					}
					const double Fraction = A.Rect.OverlapFraction(B.Rect);
					if (Fraction <= MinFraction)
					{
						continue;
					}
					// 一个嵌在另一个里面（列表条目按钮里的复选框）是有意的布局，不算重叠
					const TSharedPtr<SWidget> SlateA = WidgetA->GetCachedWidget();
					const TSharedPtr<SWidget> SlateB = WidgetB->GetCachedWidget();
					if (SlateA.IsValid() && SlateB.IsValid() && (GameTestSlate::IsSelfOrAncestor(SlateA.Get(), SlateB) || GameTestSlate::IsSelfOrAncestor(SlateB.Get(), SlateA)))
					{
						continue;
					}
					OutIssues.Add(GameTestUiLint::MakeIssue(GetKey(), A, FString::Printf(TEXT("%s 和 %s 叠在一起（交叠 %.0f%%）"), *GameTestUiLint::NameOf(A), *GameTestUiLint::NameOf(B), Fraction * 100.0)));
				}
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterLintOverlap()
	{
		FGameTestUiLintRules::Get().Register(MakeShared<GameTestLintOverlapImpl::FRule>());
	}
}
