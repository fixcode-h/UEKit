// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestTriage.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"
#include "Core/Run/GameTestRunObserver.h"
#include "Core/Triage/GameTestLocateCandidates.h"

#include "Dom/JsonObject.h"

namespace GameTestTriageLocateImpl
{
	bool IsLocateCode(const FString& InCode)
	{
		return InCode.StartsWith(TEXT("ref_")) || InCode == TEXT("part_missing");
	}

	bool Matches(const FGameTestTriageInput& In)
	{
		if (IsLocateCode(In.Code))
		{
			return true;
		}
		// 旧的选择器 / 控件解析失败：证据里留了 selectorError
		const TSharedPtr<FJsonObject> Evidence = GameTestTriage::PayloadObject(In.Record, TEXT("evidence"));
		return Evidence.IsValid() && Evidence->HasField(TEXT("selectorError"));
	}

	void Fill(const FGameTestTriageInput& In, FGameTestTriageResult& Out)
	{
		const bool bAmbiguous = In.Code == TEXT("ref_ambiguous");
		FGameTestLocateWant Want;
		FGameTestFlowContext* Context = In.Failure != nullptr ? In.Failure->Flow : nullptr;
		if (GameTestLocateCandidates::ReadWant(In.Record, Context, Want))
		{
			Out.Candidates = GameTestLocateCandidates::Find(Want, Context);
			Out.Field = Want.Field;
		}
		const FString What = Want.IsEmpty() ? FString(TEXT("要找的对象")) : Want.Describe();
		Out.Why = bAmbiguous ? FString::Printf(TEXT("%s 命中了不止一个"), *What) : FString::Printf(TEXT("%s 没找到"), *What);
		if (Out.Candidates.Num() > 0)
		{
			Out.Next = bAmbiguous
				? FString::Printf(TEXT("屏上有 %d 个相近的（candidates，带能区分的引用）：选对的那个，用 fix 里的 edits 换掉这一步的引用"), Out.Candidates.Num())
				: FString::Printf(TEXT("屏上有 %d 个相近的控件（candidates，按像不像排，diff 写了差在哪）：确认是哪个后用 fix 里的 edits 换掉这一步的引用；都不是就看截图，多半是前一步没把界面打开"), Out.Candidates.Num());
			return;
		}
		Out.Next = TEXT("屏上没有相近的控件：多半是界面还没打开或被别的界面挡住，看失败截图和回放修前面的步骤；要换对象就 look what=screen 取引用");
	}
}

namespace GameTestBuiltin
{
	void RegisterTriageLocate()
	{
		FGameTestTriageRegistry::Get().Register(MakeShared<FGameTestTriageFn>(TEXT("locate"), 40, &GameTestTriageLocateImpl::Matches, &GameTestTriageLocateImpl::Fill));
	}
}
