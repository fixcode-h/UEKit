// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/Script/GameTestRegistry.h"

class FJsonObject;
class UWidget;
struct FGameTestWidgetNode;

/** Slate 绝对坐标里的矩形。 */
struct GAMETEST_API FGameTestLintRect
{
	FVector2D Min = FVector2D::ZeroVector;
	FVector2D Max = FVector2D::ZeroVector;

	double Area() const { return FMath::Max(0.0, Max.X - Min.X) * FMath::Max(0.0, Max.Y - Min.Y); }
	/** 和另一个矩形相交的面积占两者里较小那个的比例（0–1）。 */
	double OverlapFraction(const FGameTestLintRect& InOther) const;
	/** 超出 InBounds 的最大距离（像素，都在里面为 0）。 */
	double OutsideBy(const FGameTestLintRect& InBounds) const;
};

/** 屏上一个看得见的控件（只收界面检查关心的：文字、按钮类、图片）。 */
struct GAMETEST_API FGameTestLintNode
{
	TSharedPtr<FGameTestWidgetNode> Node;
	TWeakObjectPtr<UWidget> Widget;
	/** 所在界面（屏根的类名）。 */
	FString Screen;
	FGameTestLintRect Rect;
	bool bText = false;
	bool bClickable = false;
	bool bEnabled = true;
};

/** 一次检查看到的东西：看得见的控件、游戏视口的矩形。 */
struct GAMETEST_API FGameTestLintContext
{
	TArray<FGameTestLintNode> Nodes;
	FGameTestLintRect Viewport;
	bool bHasViewport = false;
};

/** 一处问题。 */
struct GAMETEST_API FGameTestLintIssue
{
	FName Rule;
	FString Screen;
	FString Widget;
	FString Class;
	FString Message;
	FGameTestLintRect Rect;
};

/**
 * 界面规范的一条规则（2.13.0 `ui.lint`，设计稿 T5）：一条一个文件（`Observe/Checks/Lint/GameTestLint<名字>.cpp`），登记进 FGameTestUiLintRules。
 * 规则只读：不点、不改控件，只看控件树、几何和命中测试。
 */
class GAMETEST_API IGameTestUiLintRule
{
public:
	virtual ~IGameTestUiLintRule() = default;
	virtual FName GetKey() const = 0;
	/** 一句话说明（gt.actions、面板的规则选择用）。 */
	virtual FString GetSummary() const = 0;
	/** 不写 rules 时查不查它（空文本这种容易误报的默认不查）。 */
	virtual bool IsDefault() const { return true; }
	virtual void Check(const FGameTestLintContext& InContext, TArray<FGameTestLintIssue>& OutIssues) const = 0;
};

class GAMETEST_API FGameTestUiLintRules
{
public:
	static TGameTestRegistry<IGameTestUiLintRule>& Get();
};

/** 界面规范检查的公共部分：收集屏上看得见的控件、跑规则。 */
class GAMETEST_API GameTestUiLint
{
public:
	/** 收集：InRoots 是要查的屏（或 target 那棵子树）。 */
	static void Collect(const TArray<TSharedPtr<FGameTestWidgetNode>>& InRoots, FGameTestLintContext& OutContext);

	/** 这个控件此刻真的画在屏上（自己和 Slate 父链都可见、有大小）。 */
	static bool IsShown(const UWidget& InWidget);

	/**
	 * 查一遍：InRules 为空 = 默认那几条；有不认识的规则返回 false 并列出有哪些。InIgnore 是控件名 / 路径 / 界面类名里含这些字就不算。
	 * ui.lint 动作和运行配置的「每个界面出现时查一次」共用。OutChecked = 看了几个控件。
	 */
	static bool Run(const TArray<TSharedPtr<FGameTestWidgetNode>>& InRoots, const TArray<FString>& InRules, const TArray<FString>& InIgnore, TArray<FGameTestLintIssue>& OutIssues, TArray<FString>& OutRuleNames, int32& OutChecked, FString& OutError);

	/** 一处问题 → JSON（rule、screen、widget、class、message、rect）。 */
	static TSharedRef<FJsonObject> IssueToJson(const FGameTestLintIssue& InIssue);

	/** 一处问题（规则、控件、位置照这个控件填）。 */
	static FGameTestLintIssue MakeIssue(FName InRule, const FGameTestLintNode& InNode, const FString& InMessage);

	/** 控件名（报问题时说「哪个」）。 */
	static FString NameOf(const FGameTestLintNode& InNode);

	/** 文字像没翻译的本地化键：`#UI_Title`、`UI_BAG_TITLE`、`Bag.Title.Name` 这类。 */
	static bool LooksLikeLocKey(const FString& InText);
};
