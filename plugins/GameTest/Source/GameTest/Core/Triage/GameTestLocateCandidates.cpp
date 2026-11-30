// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestLocateCandidates.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"
#include "Core/GameTestWorld.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Observe/GameTestSnapshot.h"
#include "Observe/GameTestWidgetNode.h"
#include "Observe/Ref/GameTestRef.h"
#include "Observe/Ref/GameTestRefFor.h"
#include "Observe/Ref/GameTestRefResolve.h"

#include "Blueprint/UserWidget.h"
#include "Components/Widget.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"

namespace GameTestLocateCandidatesImpl
{
	/** 步骤里放引用的字段，按常见程度排（click / type 用 target，obj.* 用 obj）。 */
	const TCHAR* const GRefFields[] = { TEXT("target"), TEXT("obj"), TEXT("widget"), TEXT("object") };

	/** 一屏最多看多少个控件：失败时顺手找一次，不能把编辑器卡住。 */
	constexpr int32 GMaxVisit = 4000;

	/** 文字比较前的规整：去首尾空白、忽略大小写。 */
	FString Norm(const FString& InText)
	{
		return InText.TrimStartAndEnd().ToLower();
	}

	/** 短文字的编辑距离（只用来认「確定 / 确定」这种差一两个字的），超过 InCap 提前返回。 */
	int32 Distance(const FString& A, const FString& B, int32 InCap)
	{
		if (FMath::Abs(A.Len() - B.Len()) >= InCap)
		{
			return InCap;
		}
		TArray<int32> Prev;
		TArray<int32> Cur;
		Prev.SetNumUninitialized(B.Len() + 1);
		Cur.SetNumUninitialized(B.Len() + 1);
		for (int32 J = 0; J <= B.Len(); ++J)
		{
			Prev[J] = J;
		}
		for (int32 I = 1; I <= A.Len(); ++I)
		{
			Cur[0] = I;
			for (int32 J = 1; J <= B.Len(); ++J)
			{
				Cur[J] = FMath::Min3(Prev[J] + 1, Cur[J - 1] + 1, Prev[J - 1] + (A[I - 1] == B[J - 1] ? 0 : 1));
			}
			Swap(Prev, Cur);
		}
		return FMath::Min(Prev[B.Len()], InCap);
	}

	/** 判断项要求的文字 / 名字：只认「等于一个字符串」的写法，表达式、变量不猜。 */
	void ReadIdent(const TArray<FGameTestIdentItem>& InIdent, FGameTestLocateWant& OutWant)
	{
		TArray<FGameTestIdentItem> Leaves;
		FGameTestIdentItem::CollectLeaves(InIdent, Leaves);
		for (const FGameTestIdentItem& Item : Leaves)
		{
			FString Value;
			const bool bEq = Item.Op.IsEmpty() || Item.Op == TEXT("eq") || Item.Op == TEXT("contains");
			if (Item.bNot || !bEq || !Item.Value.IsValid() || !Item.Value->TryGetString(Value) || Value.StartsWith(TEXT("$")) || Value.StartsWith(TEXT("=")))
			{
				continue;
			}
			const FString Prop = Item.Prop.ToLower();
			if (Prop.EndsWith(TEXT(":text")) || Prop.EndsWith(TEXT(".text")))
			{
				OutWant.Text = Value;
			}
			else if (Prop.EndsWith(TEXT(":name")))
			{
				OutWant.Name = Value;
			}
		}
	}

	/** 控件上的字：自己没有就取下面第一段文字（按钮的字在里面的 TextBlock 上），最多往下看 3 层。 */
	FString LabelOf(const FGameTestWidgetNode& InNode, int32 InDepth = 0)
	{
		if (!InNode.Text.IsEmpty() || InDepth >= 3)
		{
			return InNode.Text;
		}
		for (const TSharedPtr<FGameTestWidgetNode>& Child : InNode.Children)
		{
			if (Child.IsValid())
			{
				const FString Text = LabelOf(*Child, InDepth + 1);
				if (!Text.IsEmpty())
				{
					return Text;
				}
			}
		}
		return FString();
	}

	struct FHit
	{
		int32 Score = 0;
		TSharedPtr<FJsonObject> Json;
		TWeakObjectPtr<UWidget> Widget;
		bool bRoot = false;
	};

	void Visit(const FGameTestLocateWant& InWant, const FGameTestWidgetNode& InNode, const FString& InOwner, bool bInRoot, TArray<FHit>& OutHits, int32& InOutBudget)
	{
		if (--InOutBudget < 0)
		{
			return;
		}
		// 看不见的不算候选：Agent 套上一个隐藏的控件照样点不到
		const bool bHidden = InNode.Visibility == TEXT("Collapsed") || InNode.Visibility == TEXT("Hidden");
		if (!bHidden)
		{
			TArray<FString> Diff;
			const FString Label = LabelOf(InNode);
			const int32 Score = GameTestLocateCandidates::Score(InWant, InNode.ClassName, InNode.Name, Label, bInRoot ? FString() : InOwner, Diff);
			if (Score >= 3)
			{
				FHit Hit;
				Hit.Score = Score;
				Hit.Widget = InNode.Widget;
				Hit.bRoot = bInRoot;
				Hit.Json = MakeShared<FJsonObject>();
				Hit.Json->SetStringField(TEXT("name"), InNode.Name);
				Hit.Json->SetStringField(TEXT("class"), InNode.ClassName);
				if (!Label.IsEmpty())
				{
					Hit.Json->SetStringField(TEXT("text"), Label.Left(80));
				}
				if (!bInRoot && !InOwner.IsEmpty())
				{
					Hit.Json->SetStringField(TEXT("owner"), InOwner);
				}
				Hit.Json->SetStringField(TEXT("path"), InNode.Path);
				Hit.Json->SetStringField(TEXT("diff"), FString::Join(Diff, TEXT("、")));
				Hit.Json->SetNumberField(TEXT("score"), Score);
				OutHits.Add(MoveTemp(Hit));
			}
		}
		if (bHidden)
		{
			return;
		}
		for (const TSharedPtr<FGameTestWidgetNode>& Child : InNode.Children)
		{
			if (Child.IsValid())
			{
				Visit(InWant, *Child, InOwner, false, OutHits, InOutBudget);
			}
		}
	}
}

FString FGameTestLocateWant::Describe() const
{
	FString Out = Class.IsEmpty() ? FString(TEXT("对象")) : Class;
	if (!Part.IsEmpty())
	{
		Out = FString::Printf(TEXT("%s 里的 %s"), *Out, *Part);
	}
	if (!Text.IsEmpty())
	{
		Out += FString::Printf(TEXT("（文字「%s」）"), *Text);
	}
	if (!Name.IsEmpty())
	{
		Out += FString::Printf(TEXT("（名字 %s）"), *Name);
	}
	return Out;
}

FString GameTestLocateCandidates::NormalizeClass(const FString& InClass)
{
	FString Out = InClass;
	int32 Cut = INDEX_NONE;
	if (Out.FindLastChar(TEXT('/'), Cut))
	{
		Out.RightChopInline(Cut + 1);
	}
	if (Out.FindLastChar(TEXT('.'), Cut))
	{
		Out.RightChopInline(Cut + 1);
	}
	Out.RemoveFromEnd(TEXT("_C"));
	return Out;
}

bool GameTestLocateCandidates::ReadWant(const FGameTestStepRecord& InRecord, FGameTestFlowContext* InContext, FGameTestLocateWant& OutWant)
{
	using namespace GameTestLocateCandidatesImpl;
	OutWant = FGameTestLocateWant();
	// 解析时记下的类（payload.ref.class）最可靠：命名引用、$var 已经展开过
	if (InRecord.Payload.IsValid())
	{
		if (const TSharedPtr<FJsonObject> Ref = GameTestJson::TryGetObject(*InRecord.Payload, TEXT("ref")))
		{
			FString Class;
			if (GameTestJson::TryGetString(*Ref, TEXT("class"), Class))
			{
				OutWant.Class = NormalizeClass(Class);
			}
		}
	}
	if (!InRecord.Step.Params.IsValid())
	{
		return !OutWant.IsEmpty();
	}
	for (const TCHAR* Field : GRefFields)
	{
		const TSharedPtr<FJsonValue> Value = InRecord.Step.Params->TryGetField(Field);
		if (!Value.IsValid())
		{
			continue;
		}
		FGameTestTarget Target;
		TSharedPtr<FJsonValue> RefValue = Value;
		if (FGameTestTarget::FromJson(Value, Target) && Target.Obj.IsValid())
		{
			RefValue = Target.Obj;
			int32 Dot = INDEX_NONE;
			OutWant.Part = Target.Part.FindLastChar(TEXT('.'), Dot) ? Target.Part.RightChop(Dot + 1) : Target.Part;
		}
		FGameTestRef Ref;
		UObject* Direct = nullptr;
		FString Error;
		const bool bRead = InContext != nullptr ? GameTestRefResolve::ToRef(RefValue, *InContext, Ref, Direct, Error) : false;
		if (!bRead)
		{
			// 没有脚本上下文（单步）时只认内联写法
			const TSharedPtr<FJsonObject>* Inline = nullptr;
			if (!RefValue.IsValid() || !RefValue->TryGetObject(Inline) || Inline == nullptr || !(*Inline).IsValid() || !FGameTestRef::FromJson(**Inline, Ref))
			{
				continue;
			}
		}
		if (OutWant.Class.IsEmpty())
		{
			OutWant.Class = NormalizeClass(Ref.Class);
		}
		ReadIdent(Ref.Ident, OutWant);
		OutWant.Field = Field;
		break;
	}
	return !OutWant.IsEmpty();
}

int32 GameTestLocateCandidates::Score(const FGameTestLocateWant& InWant, const FString& InClass, const FString& InName, const FString& InText, const FString& InOwner, TArray<FString>& OutDiff)
{
	using namespace GameTestLocateCandidatesImpl;
	int32 Score = 0;
	OutDiff.Reset();
	if (!InWant.Part.IsEmpty())
	{
		// 部件写法：要找的是界面里叫这个名字的控件，按名字认；它在不在要求的界面里另算
		if (InName.Equals(InWant.Part, ESearchCase::IgnoreCase))
		{
			Score += 3;
			OutDiff.Add(TEXT("名字对"));
		}
		else
		{
			OutDiff.Add(FString::Printf(TEXT("名字是 %s 不是 %s"), *InName, *InWant.Part));
		}
		if (!InWant.Class.IsEmpty() && !InOwner.IsEmpty())
		{
			if (InOwner.Equals(InWant.Class, ESearchCase::IgnoreCase))
			{
				Score += 1;
				OutDiff.Add(FString::Printf(TEXT("在 %s 里"), *InOwner));
			}
			else
			{
				OutDiff.Add(FString::Printf(TEXT("在 %s 里（不在 %s）"), *InOwner, *InWant.Class));
			}
		}
	}
	else if (!InWant.Class.IsEmpty())
	{
		if (InClass.Equals(InWant.Class, ESearchCase::IgnoreCase))
		{
			Score += 3;
			OutDiff.Add(TEXT("类对"));
		}
		else
		{
			OutDiff.Add(FString::Printf(TEXT("类是 %s 不是 %s"), *InClass, *InWant.Class));
		}
	}
	if (!InWant.Text.IsEmpty())
	{
		const FString Want = Norm(InWant.Text);
		const FString Have = Norm(InText);
		if (!Have.IsEmpty() && Have == Want)
		{
			Score += 3;
			OutDiff.Add(TEXT("文字对"));
		}
		else if (!Have.IsEmpty() && (Have.Contains(Want) || Want.Contains(Have) || Distance(Have, Want, 3) <= FMath::Max(1, Want.Len() / 4)))
		{
			Score += 1;
			OutDiff.Add(FString::Printf(TEXT("文字是「%s」不是「%s」"), *InText.Left(40), *InWant.Text));
		}
		else if (!Have.IsEmpty())
		{
			OutDiff.Add(FString::Printf(TEXT("文字是「%s」"), *InText.Left(40)));
		}
	}
	if (!InWant.Name.IsEmpty())
	{
		if (InName.Equals(InWant.Name, ESearchCase::IgnoreCase))
		{
			Score += 2;
			OutDiff.Add(TEXT("名字对"));
		}
		else
		{
			OutDiff.Add(FString::Printf(TEXT("名字是 %s"), *InName));
		}
	}
	return Score;
}

TArray<TSharedPtr<FJsonValue>> GameTestLocateCandidates::Find(const FGameTestLocateWant& InWant, FGameTestFlowContext* InContext, int32 InMax)
{
	using namespace GameTestLocateCandidatesImpl;
	TArray<TSharedPtr<FJsonValue>> Out;
	UWorld* World = InContext != nullptr && InContext->World != nullptr ? InContext->World : GameTestWorld::FindGameWorld();
	if (World == nullptr || !IsValid(World) || World->bIsTearingDown || InWant.IsEmpty())
	{
		return Out;
	}

	TArray<TSharedPtr<FGameTestWidgetNode>> Screens;
	GameTestSnapshot::CaptureScreens(World, Screens, /*bInLight=*/true);
	TArray<FHit> Hits;
	int32 Budget = GMaxVisit;
	for (const TSharedPtr<FGameTestWidgetNode>& Screen : Screens)
	{
		if (Screen.IsValid())
		{
			Visit(InWant, *Screen, Screen->ClassName, true, Hits, Budget);
		}
	}
	Hits.StableSort([](const FHit& A, const FHit& B) { return A.Score > B.Score; });

	for (FHit& Hit : Hits)
	{
		if (Out.Num() >= InMax)
		{
			break;
		}
		UWidget* Widget = Hit.Widget.Get();
		if (Widget != nullptr && InContext != nullptr)
		{
			// 推荐引用和面板「选对象」出的一样：Agent 照抄进 target 就能用
			FGameTestRefForResult RefFor;
			UUserWidget* AsScreen = Cast<UUserWidget>(Widget);
			const bool bBuilt = Hit.bRoot && AsScreen != nullptr && InWant.Part.IsEmpty()
				? GameTestRefFor::ForObject(AsScreen, *InContext, RefFor)
				: GameTestRefFor::ForWidget(Widget, *InContext, RefFor);
			if (bBuilt)
			{
				const TSharedPtr<FJsonObject> Ref = RefFor.Target.IsValid() ? RefFor.Target : RefFor.Ref;
				if (Ref.IsValid())
				{
					Hit.Json->SetObjectField(TEXT("ref"), Ref);
					Hit.Json->SetNumberField(TEXT("matches"), RefFor.Matches);
				}
			}
		}
		Out.Add(MakeShared<FJsonValueObject>(Hit.Json));
	}
	return Out;
}
