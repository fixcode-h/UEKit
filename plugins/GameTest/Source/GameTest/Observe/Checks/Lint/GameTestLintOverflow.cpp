// Copyright Epic Games, Inc. All Rights Reserved.

// ui.lint 的规则：文字溢出 / 被截断（overflow）。

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Observe/GameTestWidgetNode.h"

#include "Components/Widget.h"
#include "Widgets/SWidget.h"

namespace GameTestLintOverflowImpl
{
	/** 文字要的大小超过给它的地方：一行字被裁掉、多行字下面几行看不到、省略号截断都算。 */
	class FRule final : public IGameTestUiLintRule
	{
	public:
		virtual FName GetKey() const override { return TEXT("overflow"); }
		virtual FString GetSummary() const override { return TEXT("文字溢出或被截断：文字要的宽高超过给它的地方"); }

		virtual void Check(const FGameTestLintContext& InContext, TArray<FGameTestLintIssue>& OutIssues) const override
		{
			for (const FGameTestLintNode& Node : InContext.Nodes)
			{
				const UWidget* Widget = Node.Widget.Get();
				const TSharedPtr<SWidget> Slate = Widget != nullptr && Node.bText ? Widget->GetCachedWidget() : TSharedPtr<SWidget>();
				if (!Slate.IsValid() || !Node.Node.IsValid() || Node.Node->Text.IsEmpty())
				{
					continue;
				}
				// 自动换行的文字要的宽度就是给它的宽度，只会在高度上溢出；一行的文字两个方向都可能
				const FVector2D Desired = Slate->GetDesiredSize();
				const FVector2D Allotted = FVector2D(Slate->GetCachedGeometry().GetLocalSize());
				const double OverX = Desired.X - Allotted.X;
				const double OverY = Desired.Y - Allotted.Y;
				if (OverX > 2.0 || OverY > 2.0)
				{
					OutIssues.Add(GameTestUiLint::MakeIssue(GetKey(), Node, FString::Printf(TEXT("文字「%s」放不下：要 %.0fx%.0f，只给了 %.0fx%.0f"),
						*Node.Node->Text.Left(40), Desired.X, Desired.Y, Allotted.X, Allotted.Y)));
				}
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterLintOverflow()
	{
		FGameTestUiLintRules::Get().Register(MakeShared<GameTestLintOverflowImpl::FRule>());
	}
}
