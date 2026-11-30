// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Pie/GameTestPie.h"

#include "Core/Flow/GameTestNode.h"
#include "Core/GameTestJson.h"
#include "GameTestCompat.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/DateTime.h"

namespace
{
	/** 运行配置和脚本里 `pie` 对象认的字段（mode 只有脚本里能写）。 */
	const TArray<FString>& PiePlanFields()
	{
		static const TArray<FString> Fields = { TEXT("mode"), TEXT("map"), TEXT("window"), TEXT("fresh"), TEXT("readyWhen") };
		return Fields;
	}

	/** 这次 PIE 什么时候开的（UTC）；Ticks 为 0 表示不知道（插件晚于 PIE 加载、或 PIE 没在跑）。 */
	FDateTime GPieStartedAtUtc(0);

	/** 产物最后一次更新（UTC）和种类：面板 gt.artifacts 推过来的。 */
	FDateTime GArtifactsAtUtc(0);
	FString GArtifactsKind;

	bool ParsePieMode(const FString& InText, EGameTestPieMode& OutMode)
	{
		if (InText == TEXT("auto"))
		{
			OutMode = EGameTestPieMode::Auto;
			return true;
		}
		if (InText == TEXT("manual"))
		{
			OutMode = EGameTestPieMode::Manual;
			return true;
		}
		if (InText == TEXT("none"))
		{
			OutMode = EGameTestPieMode::None;
			return true;
		}
		return false;
	}

	/** 子树里出现过的动作名（块的子节点也算；call 进去的子脚本不展开：库脚本自己开 PIE 的，脚本上写 "pie": "manual"）。 */
	void CollectPieActions(const FGameTestNodeList& InList, TSet<FName>& OutActions)
	{
		for (const TSharedRef<FGameTestNode>& Node : InList.Nodes)
		{
			if (Node->bDisabled)
			{
				continue;
			}
			if (!Node->IsBlock())
			{
				OutActions.Add(Node->Action);
				continue;
			}
			for (const FGameTestNodeList& Child : Node->Lists)
			{
				CollectPieActions(Child, OutActions);
			}
		}
	}

	/** 从 gt.run 的 params、脚本 params 的默认值里找 `map`（地图顺序：pie.map → 参数 map → 编辑器当前关卡）。 */
	FString FindMapParam(const FGameTestScript& InScript, const TSharedPtr<FJsonObject>& InRunParams)
	{
		FString Map;
		if (InRunParams.IsValid() && GameTestJson::TryGetString(*InRunParams, TEXT("map"), Map) && !Map.IsEmpty())
		{
			return Map;
		}
		for (const FGameTestParamDef& Def : InScript.Params)
		{
			if (Def.Name == TEXT("map") && Def.Default.IsValid() && Def.Default->TryGetString(Map) && !Map.IsEmpty())
			{
				return Map;
			}
		}
		return FString();
	}

	/** 把一个 `pie` 对象的字段盖到计划上（运行配置先盖、脚本后盖）。 */
	void ApplyPieObject(const FJsonObject& InObject, FGameTestPiePlan& InOutPlan)
	{
		FString Text;
		if (GameTestJson::TryGetString(InObject, TEXT("mode"), Text))
		{
			ParsePieMode(Text, InOutPlan.Mode);
		}
		GameTestJson::TryGetString(InObject, TEXT("map"), InOutPlan.Map);
		GameTestJson::TryGetString(InObject, TEXT("window"), InOutPlan.Window);
		if (GameTestJson::TryGetString(InObject, TEXT("fresh"), Text))
		{
			GameTestPiePlan::ParseFresh(Text, InOutPlan.Fresh);
		}
		const TSharedPtr<FJsonObject> Ready = GameTestJson::TryGetObject(InObject, TEXT("readyWhen"));
		if (Ready.IsValid())
		{
			InOutPlan.ReadyWhen = Ready;
		}
	}
}

TSharedPtr<FJsonObject> FGameTestPiePlan::ToJson() const
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("mode"), GameTestPiePlan::ModeToString(Mode));
	if (!Why.IsEmpty())
	{
		Json->SetStringField(TEXT("why"), Why);
	}
	if (Mode != EGameTestPieMode::Auto)
	{
		return Json;
	}
	if (!Map.IsEmpty())
	{
		Json->SetStringField(TEXT("map"), Map);
	}
	if (!Window.IsEmpty())
	{
		Json->SetStringField(TEXT("window"), Window);
	}
	Json->SetStringField(TEXT("fresh"), GameTestPiePlan::FreshToString(Fresh));
	if (ReadyWhen.IsValid())
	{
		Json->SetObjectField(TEXT("readyWhen"), ReadyWhen);
	}
	return Json;
}

const TCHAR* GameTestPiePlan::EnsureAction()
{
	return TEXT("pie.ensure");
}

const TCHAR* GameTestPiePlan::ModeToString(EGameTestPieMode InMode)
{
	switch (InMode)
	{
	case EGameTestPieMode::Manual: return TEXT("manual");
	case EGameTestPieMode::None:   return TEXT("none");
	default:                       return TEXT("auto");
	}
}

const TCHAR* GameTestPiePlan::FreshToString(EGameTestPieFresh InFresh)
{
	switch (InFresh)
	{
	case EGameTestPieFresh::Always: return TEXT("always");
	case EGameTestPieFresh::Never:  return TEXT("never");
	default:                        return TEXT("code");
	}
}

bool GameTestPiePlan::ParseFresh(const FString& InText, EGameTestPieFresh& OutFresh)
{
	if (InText == TEXT("code"))
	{
		OutFresh = EGameTestPieFresh::Code;
		return true;
	}
	if (InText == TEXT("always"))
	{
		OutFresh = EGameTestPieFresh::Always;
		return true;
	}
	if (InText == TEXT("never"))
	{
		OutFresh = EGameTestPieFresh::Never;
		return true;
	}
	return false;
}

bool GameTestPiePlan::Validate(const TSharedPtr<FJsonValue>& InValue, bool bInProjectDefaults, FString& OutError)
{
	if (!InValue.IsValid())
	{
		return true;
	}
	FString Text;
	if (InValue->TryGetString(Text))
	{
		EGameTestPieMode Mode = EGameTestPieMode::Auto;
		if (bInProjectDefaults || !ParsePieMode(Text, Mode))
		{
			OutError = bInProjectDefaults
				? TEXT("运行配置的 pie 要写成对象 {map, window, fresh, readyWhen}（要不要 PIE 写在每份脚本顶层的 pie 里）")
				: TEXT("pie 只能是 auto（默认，预备段自动确保游戏在跑）/ manual（脚本自己写 pie.start）/ none（不要游戏世界），或对象 {map, window, fresh, readyWhen}");
			return false;
		}
		return true;
	}
	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (!InValue->TryGetObject(Object) || Object == nullptr || !Object->IsValid())
	{
		OutError = TEXT("pie 要写成字符串（auto / manual / none）或对象 {map, window, fresh, readyWhen}");
		return false;
	}
	for (const auto& Pair : (*Object)->Values)
	{
		const FString Key = GAMETEST_JSON_KEY(Pair.Key);
		if (!PiePlanFields().Contains(Key) || (bInProjectDefaults && Key == TEXT("mode")))
		{
			OutError = FString::Printf(TEXT("pie 不认 %s（认 %s）"), *Key,
				bInProjectDefaults ? TEXT("map、window、fresh、readyWhen") : TEXT("mode、map、window、fresh、readyWhen"));
			return false;
		}
	}
	FString Value;
	EGameTestPieMode Mode = EGameTestPieMode::Auto;
	if (GameTestJson::TryGetString(**Object, TEXT("mode"), Value) && !ParsePieMode(Value, Mode))
	{
		OutError = TEXT("pie.mode 只能是 auto / manual / none");
		return false;
	}
	if (GameTestJson::TryGetString(**Object, TEXT("window"), Value) && !Value.IsEmpty() && Value != TEXT("viewport") && Value != TEXT("new"))
	{
		OutError = TEXT("pie.window 只能是 viewport（选中的视口）或 new（独立窗口）");
		return false;
	}
	EGameTestPieFresh Fresh = EGameTestPieFresh::Code;
	if (GameTestJson::TryGetString(**Object, TEXT("fresh"), Value) && !ParseFresh(Value, Fresh))
	{
		OutError = TEXT("pie.fresh 只能是 code（Lua 编译、导表比 PIE 新就重开，默认）/ always（每次重开）/ never（有就沿用）");
		return false;
	}
	if ((*Object)->HasField(TEXT("readyWhen")) && !GameTestJson::TryGetObject(**Object, TEXT("readyWhen")).IsValid())
	{
		OutError = TEXT("pie.readyWhen 要写成统一条件对象（和 wait until=cond 的 cond 一样，例如 {\"expr\": \"=...\"}）");
		return false;
	}
	return true;
}

FGameTestPiePlan GameTestPiePlan::Resolve(const FGameTestScript& InScript, const TSharedPtr<FJsonValue>& InScriptPie, const TSharedPtr<FJsonObject>& InDefaults, const TSharedPtr<FJsonObject>& InRunParams)
{
	FGameTestPiePlan Plan;
	if (InDefaults.IsValid())
	{
		ApplyPieObject(*InDefaults, Plan);
	}
	bool bExplicitMode = false;
	if (InScriptPie.IsValid())
	{
		FString Text;
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (InScriptPie->TryGetString(Text))
		{
			bExplicitMode = ParsePieMode(Text, Plan.Mode);
		}
		else if (InScriptPie->TryGetObject(Object) && Object != nullptr && Object->IsValid())
		{
			bExplicitMode = (*Object)->HasField(TEXT("mode"));
			ApplyPieObject(**Object, Plan);
		}
	}
	if (bExplicitMode)
	{
		Plan.Why = TEXT("脚本写了 pie");
	}
	else
	{
		// 没明说：按脚本内容判断。自己开 PIE / 切关卡的旧脚本和录制出来的脚本照旧由它自己管。
		TSet<FName> Actions;
		CollectPieActions(InScript.Setup, Actions);
		CollectPieActions(InScript.Steps, Actions);
		CollectPieActions(InScript.Teardown, Actions);
		if (Actions.Contains(FName(TEXT("pie.start"))) || Actions.Contains(FName(TEXT("level.load"))))
		{
			Plan.Mode = EGameTestPieMode::Manual;
			Plan.Why = TEXT("脚本里自己写了 pie.start / level.load");
		}
		else if (Actions.Num() > 0)
		{
			bool bOnlyEditor = true;
			bool bAnyEditor = false;
			for (const FName& Action : Actions)
			{
				const FString Name = Action.ToString();
				if (Name.StartsWith(TEXT("editor.")))
				{
					bAnyEditor = true;
				}
				else if (Name != TEXT("mark"))
				{
					bOnlyEditor = false;
				}
			}
			if (bOnlyEditor && bAnyEditor)
			{
				Plan.Mode = EGameTestPieMode::None;
				Plan.Why = TEXT("脚本只有 editor.* 动作");
			}
		}
	}
	if (Plan.Map.IsEmpty())
	{
		Plan.Map = FindMapParam(InScript, InRunParams);
	}
	return Plan;
}

TArray<TSharedPtr<FJsonObject>> GameTestPiePlan::MakeSteps(const FGameTestPiePlan& InPlan)
{
	TArray<TSharedPtr<FJsonObject>> Steps;
	if (InPlan.Mode != EGameTestPieMode::Auto)
	{
		return Steps;
	}
	const TSharedPtr<FJsonObject> Ensure = MakeShared<FJsonObject>();
	Ensure->SetStringField(TEXT("action"), EnsureAction());
	Ensure->SetStringField(TEXT("title"), TEXT("确保游戏在跑"));
	if (!InPlan.Map.IsEmpty())
	{
		Ensure->SetStringField(TEXT("map"), InPlan.Map);
	}
	if (!InPlan.Window.IsEmpty())
	{
		Ensure->SetStringField(TEXT("window"), InPlan.Window);
	}
	Ensure->SetStringField(TEXT("fresh"), FreshToString(InPlan.Fresh));
	Steps.Add(Ensure);

	if (InPlan.ReadyWhen.IsValid())
	{
		const TSharedPtr<FJsonObject> Ready = MakeShared<FJsonObject>();
		Ready->SetStringField(TEXT("action"), TEXT("wait"));
		Ready->SetStringField(TEXT("title"), TEXT("等游戏就绪"));
		Ready->SetStringField(TEXT("until"), TEXT("cond"));
		Ready->SetObjectField(TEXT("cond"), InPlan.ReadyWhen);
		Steps.Add(Ready);
	}
	return Steps;
}

//~ GameTestPieState ------------------------------------------------------------

void GameTestPieState::NotePieStarted()
{
	GPieStartedAtUtc = FDateTime::UtcNow();
}

void GameTestPieState::NotePieEnded()
{
	GPieStartedAtUtc = FDateTime(0);
}

void GameTestPieState::NoteArtifacts(const FString& InKind, const FDateTime& InAtUtc)
{
	GArtifactsAtUtc = InAtUtc.GetTicks() > 0 ? InAtUtc : FDateTime::UtcNow();
	GArtifactsKind = InKind.IsEmpty() ? TEXT("code") : InKind;
}

bool GameTestPieState::GetPieStartedAt(FDateTime& OutUtc)
{
	OutUtc = GPieStartedAtUtc;
	return GPieStartedAtUtc.GetTicks() > 0;
}

bool GameTestPieState::IsStale(FString& OutWhat)
{
	OutWhat.Reset();
	if (GPieStartedAtUtc.GetTicks() <= 0 || GArtifactsAtUtc.GetTicks() <= 0 || GArtifactsAtUtc <= GPieStartedAtUtc)
	{
		return false;
	}
	const FString Kind = GArtifactsKind == TEXT("lua") ? TEXT("Lua 编译")
		: GArtifactsKind == TEXT("tables") ? TEXT("导表")
		: GArtifactsKind;
	OutWhat = FString::Printf(TEXT("%s %s（UTC），比这次 PIE（%s）新"), *Kind,
		*GArtifactsAtUtc.ToString(TEXT("%H:%M:%S")), *GPieStartedAtUtc.ToString(TEXT("%H:%M:%S")));
	return true;
}

TSharedPtr<FJsonObject> GameTestPieState::ToJson(bool bInRunning)
{
	const TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("running"), bInRunning);
	if (bInRunning && GPieStartedAtUtc.GetTicks() > 0)
	{
		Json->SetStringField(TEXT("startedAtUtc"), GPieStartedAtUtc.ToString(TEXT("%Y-%m-%dT%H:%M:%SZ")));
	}
	if (GArtifactsAtUtc.GetTicks() > 0)
	{
		Json->SetStringField(TEXT("artifactsAtUtc"), GArtifactsAtUtc.ToString(TEXT("%Y-%m-%dT%H:%M:%SZ")));
		Json->SetStringField(TEXT("artifactsKind"), GArtifactsKind);
	}
	FString What;
	if (bInRunning && IsStale(What))
	{
		Json->SetBoolField(TEXT("stale"), true);
		Json->SetStringField(TEXT("staleReason"), What);
	}
	return Json;
}
