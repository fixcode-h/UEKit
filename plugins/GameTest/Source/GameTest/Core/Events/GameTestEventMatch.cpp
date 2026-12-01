// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Events/GameTestEventMatch.h"

#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Observe/Checks/GameTestCond.h"

namespace GameTestEventMatchDetail
{
	const FGameTestEventRecord* GEventCurrent = nullptr;
	FString GEventConsumer;

	struct FPending
	{
		FString Watch;
		int32 N = 0;
	};
	/** 消费者 → 看到的（每卷一条，取最大的序号）。 */
	TMap<FString, TArray<FPending>> GEventPending;

	bool ReadNames(const TSharedPtr<FJsonValue>& InJson, TArray<FString>& OutNames, FString& OutError)
	{
		if (!InJson.IsValid())
		{
			return true;
		}
		FString One;
		if (InJson->TryGetString(One))
		{
			if (!One.IsEmpty())
			{
				OutNames.Add(One);
			}
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (InJson->TryGetArray(List) && List != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Item : *List)
			{
				FString Text;
				if (!Item.IsValid() || !Item->TryGetString(Text) || Text.IsEmpty())
				{
					OutError = TEXT("name 的每一项都要是事件名（字符串）");
					return false;
				}
				OutNames.Add(Text);
			}
			return true;
		}
		OutError = TEXT("name 要写成事件名或事件名数组");
		return false;
	}
}

FString FGameTestEventMatcher::Describe() const
{
	FString Text = Names.Num() > 0 ? FString::Join(Names, TEXT(" 或 ")) : FString(TEXT("任一事件"));
	if (Match.IsValid())
	{
		Text += TEXT(" 且 ") + GameTestCond::Describe(*Match);
	}
	return Text;
}

const FGameTestEventRecord* GameTestEventMatch::Current()
{
	return GameTestEventMatchDetail::GEventCurrent;
}

GameTestEventMatch::FScope::FScope(const FGameTestEventRecord& InRecord)
	: Previous(GameTestEventMatchDetail::GEventCurrent)
{
	GameTestEventMatchDetail::GEventCurrent = &InRecord;
}

GameTestEventMatch::FScope::~FScope()
{
	GameTestEventMatchDetail::GEventCurrent = Previous;
}

FGameTestValue GameTestEventMatch::ToValue(const FGameTestEventRecord& InRecord)
{
	TMap<FString, FGameTestValue> Fields;
	Fields.Add(TEXT("n"), FGameTestValue::FromNumber(InRecord.N));
	Fields.Add(TEXT("name"), FGameTestValue::FromString(InRecord.Name));
	Fields.Add(TEXT("atMs"), FGameTestValue::FromNumber(FMath::RoundToDouble((InRecord.At - GameTestEventWatch::RunStartSeconds()) * 1000.0)));
	Fields.Add(TEXT("frame"), FGameTestValue::FromNumber(static_cast<double>(InRecord.Frame)));
	Fields.Add(TEXT("step"), FGameTestValue::FromString(InRecord.Step));
	Fields.Add(TEXT("data"), InRecord.Data);
	return FGameTestValue::FromMap(MoveTemp(Fields));
}

bool GameTestEventMatch::ParseObject(const FJsonObject& InJson, FGameTestEventMatcher& OutMatcher, FString& OutError)
{
	namespace Detail = GameTestEventMatchDetail;
	OutMatcher = FGameTestEventMatcher();
	if (!Detail::ReadNames(InJson.TryGetField(TEXT("name")), OutMatcher.Names, OutError))
	{
		return false;
	}
	if (const TSharedPtr<FJsonValue> Match = InJson.TryGetField(TEXT("match")))
	{
		OutMatcher.Match = GameTestCond::AsObject(Match);
		if (!OutMatcher.Match.IsValid())
		{
			OutError = TEXT("match 要写成统一条件（对象，或表达式字符串，如 \"@e.data.to == 'Opening'\"）");
			return false;
		}
	}
	return true;
}

bool GameTestEventMatch::Parse(const TSharedPtr<FJsonValue>& InJson, FGameTestEventMatcher& OutMatcher, FString& OutError)
{
	OutMatcher = FGameTestEventMatcher();
	if (!InJson.IsValid())
	{
		OutError = TEXT("没写要找的事件");
		return false;
	}
	FString Name;
	if (InJson->TryGetString(Name))
	{
		if (Name.IsEmpty())
		{
			OutError = TEXT("事件名不能是空串");
			return false;
		}
		OutMatcher.Names.Add(Name);
		return true;
	}
	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (!InJson->TryGetObject(Object) || Object == nullptr || !Object->IsValid())
	{
		OutError = TEXT("要找的事件写成事件名，或 {name, match}");
		return false;
	}
	for (const auto& Pair : (*Object)->Values)
	{
		if (Pair.Key != TEXT("name") && Pair.Key != TEXT("match"))
		{
			OutError = FString::Printf(TEXT("要找的事件只认 name、match，多写了 %s"), *Pair.Key);
			return false;
		}
	}
	return ParseObject(**Object, OutMatcher, OutError);
}

bool GameTestEventMatch::ParseList(const TSharedPtr<FJsonValue>& InJson, TArray<FGameTestEventMatcher>& OutMatchers, FString& OutError)
{
	OutMatchers.Reset();
	const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
	if (InJson.IsValid() && InJson->TryGetArray(List) && List != nullptr)
	{
		for (int32 Index = 0; Index < List->Num(); ++Index)
		{
			FGameTestEventMatcher Matcher;
			if (!Parse((*List)[Index], Matcher, OutError))
			{
				OutError = FString::Printf(TEXT("第 %d 项：%s"), Index + 1, *OutError);
				return false;
			}
			OutMatchers.Add(MoveTemp(Matcher));
		}
		if (OutMatchers.Num() == 0)
		{
			OutError = TEXT("数组是空的");
			return false;
		}
		return true;
	}
	FGameTestEventMatcher One;
	if (!Parse(InJson, One, OutError))
	{
		return false;
	}
	OutMatchers.Add(MoveTemp(One));
	return true;
}

void GameTestEventMatch::Validate(const TSharedPtr<FJsonValue>& InJson, const FGameTestExprScope& InScope, FGameTestDiagSink& InSink)
{
	if (!InJson.IsValid())
	{
		return;
	}
	const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
	if (InJson->TryGetArray(List) && List != nullptr)
	{
		for (int32 Index = 0; Index < List->Num(); ++Index)
		{
			FGameTestDiagSink::FScope Item(InSink, FString::FromInt(Index));
			Validate((*List)[Index], InScope, InSink);
		}
		return;
	}
	FGameTestEventMatcher Matcher;
	FString Error;
	if (!Parse(InJson, Matcher, Error))
	{
		InSink.Error(TEXT("bad_type"), Error);
		return;
	}
	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (InJson->TryGetObject(Object) && Object != nullptr && Object->IsValid() && (*Object)->HasField(TEXT("match")))
	{
		FGameTestDiagSink::FScope Match(InSink, TEXT("match"));
		GameTestCond::Validate((*Object)->TryGetField(TEXT("match")), InScope, InSink);
	}
}

bool GameTestEventMatch::Matches(const FGameTestEventRecord& InRecord, const FGameTestEventMatcher& InMatcher, FGameTestFlowContext& InContext, FString* OutWhy)
{
	if (InMatcher.Names.Num() > 0 && !InMatcher.Names.Contains(InRecord.Name))
	{
		return false;
	}
	if (!InMatcher.Match.IsValid())
	{
		return true;
	}
	FScope Scope(InRecord);
	FGameTestFlowContext::FReadOnlyScope ReadOnly(InContext);
	const FGameTestCondResult Result = GameTestCond::Evaluate(*InMatcher.Match, InContext);
	if (!Result.Holds() && OutWhy != nullptr)
	{
		*OutWhy = FString::Printf(TEXT("#%d %s：%s"), InRecord.N, *InRecord.Name, *Result.Summary());
	}
	return Result.Holds();
}

bool GameTestEventMatch::FindFirst(const FString& InWatch, int32 InFromN, const FGameTestEventMatcher& InMatcher, FGameTestFlowContext& InContext, FGameTestEventRecord& OutRecord)
{
	TArray<FGameTestEventRecord> Records;
	if (!GameTestEventWatch::Records(InWatch, InFromN, Records))
	{
		return false;
	}
	for (const FGameTestEventRecord& Record : Records)
	{
		if (Matches(Record, InMatcher, InContext))
		{
			OutRecord = Record;
			return true;
		}
	}
	return false;
}

FString GameTestEventMatch::CurrentConsumer()
{
	return GameTestEventMatchDetail::GEventConsumer;
}

GameTestEventMatch::FConsumerScope::FConsumerScope(const FString& InConsumer)
	: Previous(GameTestEventMatchDetail::GEventConsumer)
{
	GameTestEventMatchDetail::GEventConsumer = InConsumer;
}

GameTestEventMatch::FConsumerScope::~FConsumerScope()
{
	GameTestEventMatchDetail::GEventConsumer = Previous;
}

void GameTestEventMatch::NotePending(const FString& InConsumer, const FString& InWatch, int32 InN)
{
	namespace Detail = GameTestEventMatchDetail;
	TArray<Detail::FPending>& List = Detail::GEventPending.FindOrAdd(InConsumer);
	for (Detail::FPending& Pending : List)
	{
		if (Pending.Watch == InWatch)
		{
			Pending.N = FMath::Max(Pending.N, InN);
			return;
		}
	}
	Detail::FPending& Added = List.AddDefaulted_GetRef();
	Added.Watch = InWatch;
	Added.N = InN;
}

void GameTestEventMatch::Commit(const FString& InConsumer)
{
	namespace Detail = GameTestEventMatchDetail;
	TArray<Detail::FPending> List;
	if (!Detail::GEventPending.RemoveAndCopyValue(InConsumer, List))
	{
		return;
	}
	for (const Detail::FPending& Pending : List)
	{
		GameTestEventWatch::SetCursor(Pending.Watch, Pending.N, InConsumer);
	}
}

void GameTestEventMatch::Reset()
{
	namespace Detail = GameTestEventMatchDetail;
	Detail::GEventPending.Reset();
	Detail::GEventConsumer.Reset();
	Detail::GEventCurrent = nullptr;
}
