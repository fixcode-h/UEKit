// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Events/GameTestEventWatch.h"

#include "Core/Events/GameTestEventListener.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeLock.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

void UGameTestEventListener::OnFired()
{
	GameTestEventWatch::Note(WatchName, EventName);
}

namespace GameTestEventWatchDetail
{
	/** 一条记录最多留这么多次事件，免得每帧触发的委托把内存吃满。 */
	constexpr int32 MaxSeq = 500;

	struct FBinding
	{
		TWeakObjectPtr<UObject> Owner;
		FMulticastDelegateProperty* Property = nullptr;
		TStrongObjectPtr<UGameTestEventListener> Listener;
	};

	struct FWatch
	{
		TArray<FString> Seq;
		TMap<FString, int32> Counts;
		int32 Total = 0;
		TArray<FBinding> Bindings;
		TArray<FString> LogPatterns;
	};

	/** 日志从任意线程来：挂在 GLog 上，只碰下面加锁的表。 */
	class FLogTap final : public FOutputDevice
	{
	public:
		virtual void Serialize(const TCHAR* InData, ELogVerbosity::Type InVerbosity, const FName& InCategory) override;
		virtual bool CanBeUsedOnAnyThread() const override { return true; }
		virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
	};

	FCriticalSection GLock;
	TMap<FString, FWatch> GWatches;
	FLogTap GLogTap;
	bool GIsLogAttached = false;

	void NoteLocked(FWatch& InWatch, const FString& InEvent)
	{
		++InWatch.Total;
		InWatch.Counts.FindOrAdd(InEvent) += 1;
		if (InWatch.Seq.Num() < MaxSeq)
		{
			InWatch.Seq.Add(InEvent);
		}
	}

	void FLogTap::Serialize(const TCHAR* InData, ELogVerbosity::Type InVerbosity, const FName& InCategory)
	{
		if (InData == nullptr)
		{
			return;
		}
		const FString Line(InData);
		FScopeLock Guard(&GLock);
		for (TPair<FString, FWatch>& Pair : GWatches)
		{
			for (const FString& Pattern : Pair.Value.LogPatterns)
			{
				if (Line.Contains(Pattern, ESearchCase::IgnoreCase))
				{
					NoteLocked(Pair.Value, Pattern);
				}
			}
		}
	}

	FWatch& Fresh(const FString& InName)
	{
		FWatch& Watch = GWatches.FindOrAdd(InName);
		Watch.Seq.Reset();
		Watch.Counts.Reset();
		Watch.Total = 0;
		return Watch;
	}

	void Unbind(FWatch& InWatch)
	{
		for (FBinding& Binding : InWatch.Bindings)
		{
			UObject* Owner = Binding.Owner.Get();
			if (Owner != nullptr && Binding.Property != nullptr && Binding.Listener.IsValid())
			{
				FScriptDelegate Delegate;
				Delegate.BindUFunction(Binding.Listener.Get(), GET_FUNCTION_NAME_CHECKED(UGameTestEventListener, OnFired));
				Binding.Property->RemoveDelegate(Delegate, Owner);
			}
		}
		InWatch.Bindings.Reset();
	}
}

bool GameTestEventWatch::WatchDelegates(const FString& InName, UObject* InObject, const TArray<FString>& InEvents, FString& OutError)
{
	namespace Detail = GameTestEventWatchDetail;
	if (InObject == nullptr)
	{
		OutError = TEXT("对象没找到");
		return false;
	}
	// 先全部找到再绑：有一个名字写错就一个都不绑，不留半截
	TArray<FMulticastDelegateProperty*> Properties;
	for (const FString& Event : InEvents)
	{
		FMulticastDelegateProperty* Property = FindFProperty<FMulticastDelegateProperty>(InObject->GetClass(), FName(*Event));
		if (Property == nullptr)
		{
			TArray<FString> Have;
			for (TFieldIterator<FMulticastDelegateProperty> It(InObject->GetClass()); It; ++It)
			{
				Have.Add(It->GetName());
			}
			OutError = FString::Printf(TEXT("%s 上没有委托 %s（有：%s；Lua 里的事件改用 log 按日志记）"), *GetNameSafe(InObject), *Event,
				Have.Num() > 0 ? *FString::Join(Have, TEXT("、")) : TEXT("没有可绑的委托"));
			return false;
		}
		Properties.Add(Property);
	}
	FScopeLock Guard(&Detail::GLock);
	Detail::FWatch& Watch = Detail::Fresh(InName);
	Detail::Unbind(Watch);
	for (int32 Index = 0; Index < Properties.Num(); ++Index)
	{
		UGameTestEventListener* Listener = NewObject<UGameTestEventListener>(GetTransientPackage());
		Listener->WatchName = InName;
		Listener->EventName = InEvents[Index];
		FScriptDelegate Delegate;
		Delegate.BindUFunction(Listener, GET_FUNCTION_NAME_CHECKED(UGameTestEventListener, OnFired));
		Properties[Index]->AddDelegate(MoveTemp(Delegate), InObject);
		Detail::FBinding& Binding = Watch.Bindings.AddDefaulted_GetRef();
		Binding.Owner = InObject;
		Binding.Property = Properties[Index];
		Binding.Listener.Reset(Listener);
	}
	return true;
}

bool GameTestEventWatch::WatchLog(const FString& InName, const TArray<FString>& InPatterns, FString& OutError)
{
	namespace Detail = GameTestEventWatchDetail;
	if (InPatterns.Num() == 0)
	{
		OutError = TEXT("log 至少写一段文字");
		return false;
	}
	FScopeLock Guard(&Detail::GLock);
	Detail::FWatch& Watch = Detail::Fresh(InName);
	Watch.LogPatterns = InPatterns;
	if (!Detail::GIsLogAttached && GLog != nullptr)
	{
		GLog->AddOutputDevice(&Detail::GLogTap);
		Detail::GIsLogAttached = true;
	}
	return true;
}

void GameTestEventWatch::Note(const FString& InName, const FString& InEvent)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GLock);
	if (Detail::FWatch* Watch = Detail::GWatches.Find(InName))
	{
		Detail::NoteLocked(*Watch, InEvent);
	}
}

bool GameTestEventWatch::Read(const FString& InName, FGameTestValue& OutValue)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GLock);
	const Detail::FWatch* Watch = Detail::GWatches.Find(InName);
	if (Watch == nullptr)
	{
		return false;
	}
	TArray<FGameTestValue> Seq;
	for (const FString& Event : Watch->Seq)
	{
		Seq.Add(FGameTestValue::FromString(Event));
	}
	TMap<FString, FGameTestValue> Counts;
	for (const TPair<FString, int32>& Pair : Watch->Counts)
	{
		Counts.Add(Pair.Key, FGameTestValue::FromNumber(Pair.Value));
	}
	TMap<FString, FGameTestValue> Fields;
	Fields.Add(TEXT("count"), FGameTestValue::FromNumber(Watch->Total));
	Fields.Add(TEXT("seq"), FGameTestValue::FromArray(MoveTemp(Seq)));
	Fields.Add(TEXT("counts"), FGameTestValue::FromMap(MoveTemp(Counts)));
	Fields.Add(TEXT("last"), Watch->Seq.Num() > 0 ? FGameTestValue::FromString(Watch->Seq.Last()) : FGameTestValue::Null());
	OutValue = FGameTestValue::FromMap(MoveTemp(Fields));
	return true;
}

TArray<FString> GameTestEventWatch::Names()
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GLock);
	TArray<FString> Out;
	Detail::GWatches.GetKeys(Out);
	return Out;
}

void GameTestEventWatch::Reset()
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GLock);
	for (TPair<FString, Detail::FWatch>& Pair : Detail::GWatches)
	{
		Detail::Unbind(Pair.Value);
	}
	Detail::GWatches.Reset();
	if (Detail::GIsLogAttached && GLog != nullptr)
	{
		GLog->RemoveOutputDevice(&Detail::GLogTap);
		Detail::GIsLogAttached = false;
	}
}
