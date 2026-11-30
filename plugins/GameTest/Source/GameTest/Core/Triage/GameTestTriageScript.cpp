// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestTriage.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"

#include "Dom/JsonObject.h"

namespace GameTestTriageScriptImpl
{
	/** 脚本写法、参数、表达式、Lua 代码的错误码前缀（GameTestDiag、接口、Lua 节点报的）。 */
	bool IsScriptCode(const FString& InCode)
	{
		static const TCHAR* Prefixes[] = { TEXT("lua_"), TEXT("api_"), TEXT("arg_"), TEXT("expr_"), TEXT("call_"), TEXT("bad_") };
		for (const TCHAR* Prefix : Prefixes)
		{
			if (InCode.StartsWith(Prefix))
			{
				return true;
			}
		}
		return InCode == TEXT("unresolved") || InCode == TEXT("params");
	}

	/** 步骤期间出了 Lua 报错（payload.scriptErrors.lua > 0）。 */
	bool HadLuaErrors(const FGameTestStepRecord& InRecord)
	{
		const TSharedPtr<FJsonObject> Errors = GameTestTriage::PayloadObject(InRecord, TEXT("scriptErrors"));
		double Lua = 0.0;
		return Errors.IsValid() && GameTestJson::TryGetNumber(*Errors, TEXT("lua"), Lua) && Lua > 0.0;
	}

	bool Matches(const FGameTestTriageInput& In)
	{
		const bool bLuaStep = In.Action == TEXT("lua") || In.Action == TEXT("luafn");
		return IsScriptCode(In.Code) || HadLuaErrors(In.Record) || (bLuaStep && !In.Record.Payload.IsValid());
	}

	void Fill(const FGameTestTriageInput& In, FGameTestTriageResult& Out)
	{
		if (HadLuaErrors(In.Record) && !IsScriptCode(In.Code))
		{
			Out.Why = FString::Printf(TEXT("这一步执行期间有 Lua 报错：%s"), *In.LastScriptError.Left(200));
			Out.Next = TEXT("先看报错是测试里的 Lua（lua / luafn 节点、函数库）还是游戏代码：测试的就改这一步，游戏的交给开发；不要靠 onFail=continue 跳过");
			return;
		}
		Out.Why = In.Code.IsEmpty() ? TEXT("脚本里的 Lua 出错") : FString::Printf(TEXT("脚本写法或参数错（%s）"), *In.Code);
		Out.Next = TEXT("按 message 改这一步的写法、参数或 Lua 代码，改完 validate；接口名、字段名拿不准先 look what=api / vars");
	}
}

namespace GameTestBuiltin
{
	void RegisterTriageScript()
	{
		FGameTestTriageRegistry::Get().Register(MakeShared<FGameTestTriageFn>(TEXT("script"), 30, &GameTestTriageScriptImpl::Matches, &GameTestTriageScriptImpl::Fill));
	}
}
