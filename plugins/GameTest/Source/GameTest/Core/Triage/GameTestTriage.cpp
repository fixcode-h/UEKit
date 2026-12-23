// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestTriage.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"
#include "Core/Run/GameTestRunObserver.h"
#include "Core/Script/GameTestBuiltins.h"
#include "Core/Triage/GameTestTriageNearby.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

FGameTestTriageInput::FGameTestTriageInput(const FGameTestStepRecord& InRecord, const FGameTestStepFailure* InFailure)
	: Record(InRecord)
	, Failure(InFailure)
{
	Action = InRecord.Step.Action.ToString();
	Message = InRecord.Message;
	if (InRecord.Payload.IsValid())
	{
		GameTestJson::TryGetString(*InRecord.Payload, TEXT("code"), Code);
		if (Code.IsEmpty())
		{
			if (const TSharedPtr<FJsonObject> Ref = GameTestJson::TryGetObject(*InRecord.Payload, TEXT("ref")))
			{
				GameTestJson::TryGetString(*Ref, TEXT("code"), Code);
			}
		}
		if (const TSharedPtr<FJsonObject> Errors = GameTestJson::TryGetObject(*InRecord.Payload, TEXT("scriptErrors")))
		{
			GameTestJson::TryGetString(*Errors, TEXT("last"), LastScriptError);
		}
	}
}

TSharedRef<FJsonObject> FGameTestTriageResult::ToJson() const
{
	const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("category"), Category);
	if (!Why.IsEmpty())
	{
		Json->SetStringField(TEXT("why"), Why);
	}
	if (!Next.IsEmpty())
	{
		Json->SetStringField(TEXT("next"), Next);
	}
	if (Candidates.Num() > 0)
	{
		Json->SetArrayField(TEXT("candidates"), Candidates);
		if (!Field.IsEmpty())
		{
			Json->SetStringField(TEXT("field"), Field);
		}
	}
	if (Value.IsValid())
	{
		Json->SetObjectField(TEXT("value"), Value);
	}
	return Json;
}

TGameTestRegistry<IGameTestFailTriage>& FGameTestTriageRegistry::Get()
{
	static TGameTestRegistry<IGameTestFailTriage> Registry;
	GameTestBuiltins::EnsureRegistered();
	return Registry;
}

FGameTestTriageResult GameTestTriage::Classify(const FGameTestTriageInput& InInput)
{
	TArray<const IGameTestFailTriage*> Sorted;
	for (const TSharedRef<IGameTestFailTriage>& Item : FGameTestTriageRegistry::Get().GetAll())
	{
		Sorted.Add(&Item.Get());
	}
	Sorted.StableSort([](const IGameTestFailTriage& A, const IGameTestFailTriage& B) { return A.Priority() < B.Priority(); });

	FGameTestTriageResult Result;
	for (const IGameTestFailTriage* Triage : Sorted)
	{
		if (Triage->Matches(InInput))
		{
			Result.Category = Triage->GetKey().ToString();
			Triage->Fill(InInput, Result);
			return Result;
		}
	}
	Result.Category = TEXT("other");
	Result.Why = TEXT("没认出是哪一类");
	Result.Next = TEXT("看 message 和失败证据（截图、log.txt）判断；认不出规律时把这次的报告给用户看");
	return Result;
}

void GameTestTriage::Analyze(FGameTestStepRecord& InOutRecord, const FGameTestStepFailure* InFailure)
{
	const FGameTestTriageInput Input(InOutRecord, InFailure);
	const FGameTestTriageResult Result = Classify(Input);
	if (!InOutRecord.Payload.IsValid())
	{
		InOutRecord.Payload = MakeShared<FJsonObject>();
	}
	const TSharedRef<FJsonObject> Json = Result.ToJson();
	// 失败时附近的对象（T6）：环境问题（游戏都停了）不看
	if (InFailure != nullptr && Result.Category != TEXT("env"))
	{
		const TSharedPtr<FJsonObject> Nearby = GameTestTriageNearby::Capture(InOutRecord, *InFailure);
		if (Nearby.IsValid())
		{
			Json->SetObjectField(TEXT("nearby"), Nearby);
		}
	}
	InOutRecord.Payload->SetObjectField(TEXT("triage"), Json);
}

FString GameTestTriage::CategoryOf(const FGameTestStepRecord& InRecord)
{
	FString Category;
	if (const TSharedPtr<FJsonObject> Triage = PayloadObject(InRecord, TEXT("triage")))
	{
		GameTestJson::TryGetString(*Triage, TEXT("category"), Category);
	}
	return Category;
}

TSharedPtr<FJsonObject> GameTestTriage::PayloadObject(const FGameTestStepRecord& InRecord, const TCHAR* InField)
{
	return InRecord.Payload.IsValid() ? GameTestJson::TryGetObject(*InRecord.Payload, InField) : nullptr;
}

namespace GameTestTriageObserverImpl
{
	/** 失败时分诊、run 结束时把第一个失败的类别抄到报告上（列表、卡片、总览按它显示）。 */
	class FTriageObserver final : public IGameTestRunObserver
	{
	public:
		virtual FName GetKey() const override { return TEXT("triage"); }

		virtual void OnStepFailed(FGameTestStepRecord& InOutRecord, const FGameTestStepFailure& InFailure) override
		{
			GameTestTriage::Analyze(InOutRecord, &InFailure);
		}

		virtual void OnRunEnd(FGameTestReport& InOutReport) override
		{
			InOutReport.FailCategory.Reset();
			if (InOutReport.Outcome == TEXT("passed"))
			{
				return;
			}
			if (InOutReport.Outcome == TEXT("aborted"))
			{
				// 人为停止的（2.21.0）没有失败原因可归：不记成环境问题
				if (!InOutReport.bCancelled)
				{
					InOutReport.FailCategory = TEXT("env");
				}
				return;
			}
			for (const FGameTestStepRecord& Record : InOutReport.Steps)
			{
				if (Record.Status == EGameTestStepStatus::Failed && !Record.bWarn && !Record.bSuperseded)
				{
					InOutReport.FailCategory = GameTestTriage::CategoryOf(Record);
					break;
				}
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterRunObserverTriage()
	{
		FGameTestRunObservers::Get().Register(MakeShared<GameTestTriageObserverImpl::FTriageObserver>());
	}
}
