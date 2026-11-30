// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestTriage.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"

#include "Dom/JsonObject.h"

namespace GameTestTriageTimeoutImpl
{
	bool Matches(const FGameTestTriageInput& In)
	{
		bool bTimedOut = false;
		if (In.Record.Payload.IsValid())
		{
			GameTestJson::TryGetBool(*In.Record.Payload, TEXT("timedOut"), bTimedOut);
		}
		return bTimedOut || In.Message.Contains(TEXT("超时"));
	}

	void Fill(const FGameTestTriageInput& In, FGameTestTriageResult& Out)
	{
		Out.Why = TEXT("等的条件在时限内没等到");
		Out.Next = TEXT("先看失败截图和回放：界面卡在别处就修前面那一步（多半没点成）；只是动画、加载慢就加大这一步的 timeoutMs；不要直接删掉等待");
	}
}

namespace GameTestBuiltin
{
	void RegisterTriageTimeout()
	{
		// 排在 value 后面：带判断的步骤等超时了，「实际值是多少」比「超时了」更有用
		FGameTestTriageRegistry::Get().Register(MakeShared<FGameTestTriageFn>(TEXT("timeout"), 60, &GameTestTriageTimeoutImpl::Matches, &GameTestTriageTimeoutImpl::Fill));
	}
}
