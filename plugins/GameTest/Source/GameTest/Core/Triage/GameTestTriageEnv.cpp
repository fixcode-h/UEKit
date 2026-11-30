// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestTriage.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace GameTestTriageEnvImpl
{
	/**
	 * 这一步执行期间编辑器失过焦、游戏被停过（payload.environment，2.10.0 的环境事件）：
	 * 失焦时引擎节流、输入丢失，后面的超时、没点中多半是它引起的，先算环境问题（碰杯复盘里失焦导致 Interrupted 5 次）。
	 */
	bool HadEnvironmentTrouble(const FGameTestStepRecord& InRecord, FString& OutKind)
	{
		if (!InRecord.Payload.IsValid())
		{
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>* Events = GameTestJson::TryGetArray(*InRecord.Payload, TEXT("environment"));
		if (Events == nullptr)
		{
			return false;
		}
		for (const TSharedPtr<FJsonValue>& Value : *Events)
		{
			const TSharedPtr<FJsonObject>* Event = nullptr;
			FString Kind;
			FString Note;
			if (!Value.IsValid() || !Value->TryGetObject(Event) || Event == nullptr || !(*Event).IsValid())
			{
				continue;
			}
			(*Event)->TryGetStringField(TEXT("kind"), Kind);
			(*Event)->TryGetStringField(TEXT("note"), Note);
			// 脚本自己开 / 停的 PIE 是预期的，不算
			const bool bUnexpectedPie = Kind == TEXT("pieEnded") && !Note.Contains(TEXT("脚本自己"));
			if (Kind == TEXT("focusLost") || Kind == TEXT("aborted") || bUnexpectedPie)
			{
				OutKind = Kind;
				return true;
			}
		}
		return false;
	}

	bool Matches(const FGameTestTriageInput& In)
	{
		FString Kind;
		return In.Message.StartsWith(TEXT("游戏被停止")) || HadEnvironmentTrouble(In.Record, Kind);
	}

	void Fill(const FGameTestTriageInput& In, FGameTestTriageResult& Out)
	{
		FString Kind;
		HadEnvironmentTrouble(In.Record, Kind);
		Out.Why = Kind == TEXT("focusLost") ? TEXT("这一步执行期间编辑器失去了焦点（引擎降速、输入可能丢失）")
			: TEXT("游戏中途被停止或重开了，不是脚本做的");
		Out.Next = TEXT("环境问题，不是脚本写错：不要改脚本，直接重跑；反复失焦就在运行配置写 focus: hold，或跑测试时别切走窗口");
	}
}

namespace GameTestBuiltin
{
	void RegisterTriageEnv()
	{
		FGameTestTriageRegistry::Get().Register(MakeShared<FGameTestTriageFn>(TEXT("env"), 10, &GameTestTriageEnvImpl::Matches, &GameTestTriageEnvImpl::Fill));
	}
}
