// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Events/GameTestEventContract.h"

#include "Core/GameTestJson.h"
#include "Core/Script/GameTestDiag.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Internationalization/Regex.h"
#include "Misc/Paths.h"

namespace GameTestEventContractDetail
{
	/** 一个步骤里写到的事件名（name、seq / none 的每一项、count.name）。 */
	void CollectNames(const TSharedPtr<FJsonValue>& InJson, TArray<FString>& OutNames)
	{
		if (!InJson.IsValid())
		{
			return;
		}
		FString Text;
		if (InJson->TryGetString(Text))
		{
			OutNames.AddUnique(Text);
			return;
		}
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (InJson->TryGetArray(List) && List != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Item : *List)
			{
				CollectNames(Item, OutNames);
			}
			return;
		}
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (InJson->TryGetObject(Object) && Object != nullptr && Object->IsValid())
		{
			CollectNames((*Object)->TryGetField(TEXT("name")), OutNames);
		}
	}

	/** 写到的 `@e.data.<字段>`（按文字找，够查拼写了）。 */
	TArray<FString> DataFields(const FJsonObject& InStep)
	{
		TArray<FString> Out;
		const FString Text = GameTestJson::ToCompactString(MakeShared<FJsonObject>(InStep));
		const FRegexPattern Pattern(TEXT("@e\\.data\\.([A-Za-z_][A-Za-z0-9_]*)"));
		FRegexMatcher Matcher(Pattern, Text);
		while (Matcher.FindNext())
		{
			Out.AddUnique(Matcher.GetCaptureGroup(1));
		}
		return Out;
	}
}

const TCHAR* GameTestEventContract::FileName()
{
	return TEXT("_events.json");
}

bool GameTestEventContract::Find(const FString& InScenarioRoot, const FString& InContract, TSharedPtr<FJsonObject>& OutEvents, FString& OutError)
{
	const FString Path = FPaths::Combine(InScenarioRoot, FileName());
	if (InScenarioRoot.IsEmpty() || !FPaths::FileExists(Path))
	{
		OutError = FString::Printf(TEXT("场景根下没有 %s（写了 contract: \"%s\"）：先建这个文件写清事件名和字段，或去掉 contract"), FileName(), *InContract);
		return false;
	}
	FString ParseError;
	const TSharedPtr<FJsonObject> Root = GameTestJson::ParseObjectFromFile(Path, ParseError);
	if (!Root.IsValid())
	{
		OutError = FString::Printf(TEXT("%s 读不了：%s"), FileName(), *ParseError);
		return false;
	}
	const TSharedPtr<FJsonObject>* Contract = nullptr;
	if (!Root->TryGetObjectField(InContract, Contract) || Contract == nullptr || !Contract->IsValid())
	{
		TArray<FString> Have;
		Have = GameTestJson::Keys(*Root);
		OutError = FString::Printf(TEXT("%s 里没有契约 %s（有：%s）"), FileName(), *InContract, Have.Num() > 0 ? *FString::Join(Have, TEXT("、")) : TEXT("空"));
		return false;
	}
	const TSharedPtr<FJsonObject>* Events = nullptr;
	if (!(*Contract)->TryGetObjectField(TEXT("events"), Events) || Events == nullptr || !Events->IsValid())
	{
		OutError = FString::Printf(TEXT("%s 的契约 %s 缺 events（{事件名: {fields: {字段: 类型}}}）"), FileName(), *InContract);
		return false;
	}
	OutEvents = *Events;
	return true;
}

TArray<FString> GameTestEventContract::EventNames(const TSharedPtr<FJsonObject>& InEvents)
{
	TArray<FString> Out;
	if (InEvents.IsValid())
	{
		Out = GameTestJson::Keys(*InEvents);
	}
	return Out;
}

TArray<FString> GameTestEventContract::FieldNames(const TSharedPtr<FJsonObject>& InEvents, const FString& InEvent)
{
	TArray<FString> Out;
	const TSharedPtr<FJsonObject>* Event = nullptr;
	const TSharedPtr<FJsonObject>* Fields = nullptr;
	if (InEvents.IsValid() && InEvents->TryGetObjectField(InEvent, Event) && Event != nullptr && Event->IsValid()
		&& (*Event)->TryGetObjectField(TEXT("fields"), Fields) && Fields != nullptr && Fields->IsValid())
	{
		Out = GameTestJson::Keys(**Fields);
	}
	return Out;
}

void GameTestEventContract::FScope::Check(const FJsonObject& InStep, FName InAction, FGameTestDiagSink& InSink)
{
	namespace Detail = GameTestEventContractDetail;
	FString Watch;
	if (InAction == TEXT("events.watch"))
	{
		FString Contract;
		if (!InStep.TryGetStringField(TEXT("as"), Watch) || !InStep.TryGetStringField(TEXT("contract"), Contract) || Contract.IsEmpty())
		{
			Watches.Remove(Watch);
			return;
		}
		TSharedPtr<FJsonObject> Events;
		FString Error;
		if (!Find(ScenarioRoot, Contract, Events, Error))
		{
			FGameTestDiagSink::FScope Field(InSink, TEXT("contract"));
			InSink.Error(TEXT("event_contract"), Error);
			return;
		}
		Watches.Add(Watch, Events);
		return;
	}
	if (InAction != TEXT("events.wait") && InAction != TEXT("events.expect"))
	{
		return;
	}
	if (!InStep.TryGetStringField(TEXT("watch"), Watch))
	{
		return;
	}
	const TSharedPtr<FJsonObject>* Events = Watches.Find(Watch);
	if (Events == nullptr)
	{
		return;
	}
	const TArray<FString> Known = EventNames(*Events);
	TArray<FString> Used;
	for (const TCHAR* Key : { TEXT("name"), TEXT("seq"), TEXT("none"), TEXT("count") })
	{
		Detail::CollectNames(InStep.TryGetField(Key), Used);
	}
	TArray<FString> Fields;
	for (const FString& Name : Used)
	{
		if (!Known.Contains(Name))
		{
			InSink.Error(TEXT("event_unknown"), FString::Printf(TEXT("事件契约里没有 %s（%s 有：%s）"), *Name, *Watch, *FString::Join(Known, TEXT("、"))));
			continue;
		}
		Fields.Append(FieldNames(*Events, Name));
	}
	if (Fields.Num() == 0)
	{
		return;
	}
	for (const FString& Field : Detail::DataFields(InStep))
	{
		if (!Fields.Contains(Field))
		{
			InSink.Warning(TEXT("event_field"), FString::Printf(TEXT("@e.data.%s：契约里这几个事件没有这个字段（有：%s）"), *Field, *FString::Join(Fields, TEXT("、"))));
		}
	}
}
