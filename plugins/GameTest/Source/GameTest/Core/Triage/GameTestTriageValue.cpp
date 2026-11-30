// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestTriage.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace GameTestTriageValueImpl
{
	/** 「等到某个条件」的动作没等到是 timeout，不是值不对：它本来就是在等值变过去。 */
	bool IsWaitAction(const FString& InAction)
	{
		return InAction.StartsWith(TEXT("wait")) || InAction == TEXT("obj.wait");
	}

	/** payload.cond.parts 里第一个不成立的判断（`{path, holds:false, actual?, say?, unresolved?}`）。 */
	TSharedPtr<FJsonObject> FirstFailingPart(const FGameTestStepRecord& InRecord)
	{
		const TSharedPtr<FJsonObject> Cond = GameTestTriage::PayloadObject(InRecord, TEXT("cond"));
		const TArray<TSharedPtr<FJsonValue>>* Parts = Cond.IsValid() ? GameTestJson::TryGetArray(*Cond, TEXT("parts")) : nullptr;
		if (Parts == nullptr)
		{
			return nullptr;
		}
		for (const TSharedPtr<FJsonValue>& Value : *Parts)
		{
			const TSharedPtr<FJsonObject>* Part = nullptr;
			bool bHolds = true;
			if (Value.IsValid() && Value->TryGetObject(Part) && Part != nullptr && (*Part).IsValid()
				&& (*Part)->TryGetBoolField(TEXT("holds"), bHolds) && !bHolds)
			{
				return *Part;
			}
		}
		return nullptr;
	}

	bool Matches(const FGameTestTriageInput& In)
	{
		return !IsWaitAction(In.Action) && FirstFailingPart(In.Record).IsValid();
	}

	void Fill(const FGameTestTriageInput& In, FGameTestTriageResult& Out)
	{
		const TSharedPtr<FJsonObject> Part = FirstFailingPart(In.Record);
		const TSharedPtr<FJsonObject> Value = MakeShared<FJsonObject>();
		FString Text;
		if (Part.IsValid())
		{
			for (const TCHAR* Field : { TEXT("path"), TEXT("actual"), TEXT("say"), TEXT("unresolved") })
			{
				if (Part->TryGetStringField(Field, Text) && !Text.IsEmpty())
				{
					Value->SetStringField(Field, Text);
				}
			}
		}
		Out.Value = Value;
		FString Unresolved;
		if (Value->TryGetStringField(TEXT("unresolved"), Unresolved))
		{
			Out.Why = FString::Printf(TEXT("判断读不到值：%s"), *Unresolved.Left(200));
			Out.Next = TEXT("属性路径写错或对象不对：look what=props 看这个对象有哪些属性，改路径");
			return;
		}
		FString Path;
		FString Actual;
		Value->TryGetStringField(TEXT("path"), Path);
		Value->TryGetStringField(TEXT("actual"), Actual);
		Out.Why = FString::Printf(TEXT("%s 实际是 %s，和期望不符"), Path.IsEmpty() ? TEXT("判断的值") : *Path, Actual.IsEmpty() ? TEXT("（空）") : *Actual.Left(120));
		Out.Next = TEXT("先判断是期望写错还是游戏真有问题（看截图、回放、和上次通过比）：期望写错才改期望；游戏的问题就报给用户，不要把期望直接改成实际值");
	}
}

namespace GameTestBuiltin
{
	void RegisterTriageValue()
	{
		FGameTestTriageRegistry::Get().Register(MakeShared<FGameTestTriageFn>(TEXT("value"), 50, &GameTestTriageValueImpl::Matches, &GameTestTriageValueImpl::Fill));
	}
}
