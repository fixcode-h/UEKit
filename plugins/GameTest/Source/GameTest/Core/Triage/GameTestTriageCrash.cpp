// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestTriage.h"

#include "Core/GameTestTypes.h"

namespace GameTestTriageCrashImpl
{
	/** 被测代码自己炸了：Ensure、断言、致命错误。这些不是测试写错，改测试绕过去只会把真问题藏起来。 */
	bool LooksLikeCrash(const FString& InText)
	{
		return InText.Contains(TEXT("Ensure condition failed")) || InText.Contains(TEXT("Assertion failed"))
			|| InText.Contains(TEXT("Fatal error")) || InText.Contains(TEXT("EXCEPTION_ACCESS_VIOLATION"));
	}

	bool Matches(const FGameTestTriageInput& In)
	{
		return LooksLikeCrash(In.LastScriptError) || LooksLikeCrash(In.Message);
	}

	void Fill(const FGameTestTriageInput& In, FGameTestTriageResult& Out)
	{
		Out.Why = TEXT("这一步执行期间游戏代码报了 Ensure / 断言 / 致命错误");
		Out.Next = TEXT("被测代码的问题：看失败证据里的 log.txt 找报错位置，交给开发或修游戏代码；不要改测试绕过它");
	}
}

namespace GameTestBuiltin
{
	void RegisterTriageCrash()
	{
		FGameTestTriageRegistry::Get().Register(MakeShared<FGameTestTriageFn>(TEXT("crash"), 20, &GameTestTriageCrashImpl::Matches, &GameTestTriageCrashImpl::Fill));
	}
}
