// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Events/GameTestEventWatch.h"

#include "Core/Events/GameTestEventListener.h"
#include "Core/Events/Sources/GameTestEventSource.h"
#include "Core/GameTestClock.h"
#include "Core/GameTestJson.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Internationalization/Regex.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Observe/Sources/GameTestReflectValue.h"
#include "Shot/GameTestShot.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

void UGameTestEventListener::OnFired()
{
	GameTestEventWatch::Note(WatchName, EventName);
}

void UGameTestEventListener::ProcessEvent(UFunction* InFunction, void* InParms)
{
	// 委托广播按函数名 ProcessEvent 到这里，InParms 是广播方按委托签名排好的参数块：
	// 按签名（不是 OnFired 的 0 参数）把参数读出来，任何签名的委托都能带着数据记（2.15.0）。
	if (InFunction == nullptr || InFunction->GetFName() != GET_FUNCTION_NAME_CHECKED(UGameTestEventListener, OnFired))
	{
		Super::ProcessEvent(InFunction, InParms);
		return;
	}
	TMap<FString, FGameTestValue> Fields;
	const UFunction* Sig = Signature.Get();
	if (Sig != nullptr && InParms != nullptr)
	{
		for (TFieldIterator<FProperty> It(Sig); It && (It->PropertyFlags & CPF_Parm); ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				continue;
			}
			Fields.Add(It->GetName(), GameTestReflectValue::FromProperty(*It, It->ContainerPtrToValuePtr<void>(InParms)));
		}
	}
	GameTestEventWatch::Note(WatchName, EventName, FGameTestValue::FromMap(MoveTemp(Fields)));
}

namespace GameTestEventWatchDetail
{
	/** 一卷最多留这么多条，免得每帧触发的事件把内存吃满。 */
	constexpr int32 GEventMaxKeep = 5000;
	/** 报告 / @events.X.items 带的最近条数。 */
	constexpr int32 GEventRecentItems = 20;

	struct FBinding
	{
		TWeakObjectPtr<UObject> Owner;
		FMulticastDelegateProperty* Property = nullptr;
		TStrongObjectPtr<UGameTestEventListener> Listener;
	};

	struct FWatch
	{
		FGameTestEventWatchOptions Options;
		TArray<FGameTestEventRecord> Records;
		int32 NextN = 1;
		int32 Dropped = 0;
		int32 Total = 0;
		TMap<FString, int32> Counts;
		/** 消费者 → 处理到的序号（空串是 events.wait 的默认游标，守护是 guard:<id>）。 */
		TMap<FString, int32> Cursors;
		TArray<FBinding> Bindings;
		TArray<FGameTestLogPattern> LogPatterns;
	};

	/** 日志从任意线程来：挂在 GLog 上，只碰下面加锁的表。 */
	class FEventLogTap final : public FOutputDevice
	{
	public:
		virtual void Serialize(const TCHAR* InData, ELogVerbosity::Type InVerbosity, const FName& InCategory) override;
		virtual bool CanBeUsedOnAnyThread() const override { return true; }
		virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
	};

	FCriticalSection GEventLock;
	TMap<FString, FWatch> GEventWatches;
	FEventLogTap GEventLogTap;
	bool GEventLogAttached = false;
	double GEventRunStart = 0.0;
	/** 正在跑的步骤（事件的 step 字段）。 */
	FString GEventStep;
	/** 步骤 → 最近一次开始的时刻（`from: step:<id>`）。 */
	TMap<FString, double> GEventStepStarts;

	void NoteLocked(FWatch& InWatch, const FString& InEvent, const FGameTestValue& InData)
	{
		FGameTestEventRecord Record;
		Record.N = InWatch.NextN++;
		Record.Name = InEvent;
		Record.At = GameTestClock::Now();
		Record.Frame = GFrameCounter;
		Record.Step = GEventStep;
		Record.Data = InData.IsNull() ? FGameTestValue::FromMap(TMap<FString, FGameTestValue>()) : InData;
		++InWatch.Total;
		InWatch.Counts.FindOrAdd(InEvent) += 1;
		InWatch.Records.Add(MoveTemp(Record));
		const int32 Keep = FMath::Clamp(InWatch.Options.Keep, 1, GEventMaxKeep);
		if (InWatch.Records.Num() > Keep)
		{
			const int32 Over = InWatch.Records.Num() - Keep;
			InWatch.Records.RemoveAt(0, Over);
			InWatch.Dropped += Over;
		}
	}

	/** 日志的值：数字转数字，true / false 转布尔，其余是字符串（去掉两边的引号和逗号）。 */
	FGameTestValue ParseScalar(const FString& InText)
	{
		FString Text = InText;
		Text.TrimStartAndEndInline();
		while (Text.EndsWith(TEXT(",")) || Text.EndsWith(TEXT(";")))
		{
			Text.LeftChopInline(1);
		}
		if (Text.Len() >= 2 && ((Text.StartsWith(TEXT("\"")) && Text.EndsWith(TEXT("\""))) || (Text.StartsWith(TEXT("'")) && Text.EndsWith(TEXT("'")))))
		{
			return FGameTestValue::FromString(Text.Mid(1, Text.Len() - 2));
		}
		if (Text.Equals(TEXT("true"), ESearchCase::IgnoreCase))
		{
			return FGameTestValue::FromBool(true);
		}
		if (Text.Equals(TEXT("false"), ESearchCase::IgnoreCase))
		{
			return FGameTestValue::FromBool(false);
		}
		if (!Text.IsEmpty() && Text.IsNumeric())
		{
			return FGameTestValue::FromNumber(FCString::Atod(*Text));
		}
		return FGameTestValue::FromString(Text);
	}

	bool IsKeyChar(TCHAR InChar)
	{
		return FChar::IsAlnum(InChar) || InChar == TEXT('_') || InChar == TEXT('.');
	}

	/** `State=PlayGame NPCInstanceID=99 Phase=RealRaise` → {State, NPCInstanceID, Phase}。键只认字母数字下划线点，值到下一个空白为止。 */
	TMap<FString, FGameTestValue> ParseKv(const FString& InLine)
	{
		TMap<FString, FGameTestValue> Out;
		TArray<FString> Tokens;
		InLine.ParseIntoArrayWS(Tokens);
		for (const FString& Token : Tokens)
		{
			int32 Eq = INDEX_NONE;
			if (!Token.FindChar(TEXT('='), Eq) || Eq <= 0)
			{
				continue;
			}
			const FString Key = Token.Left(Eq);
			bool bKey = true;
			for (const TCHAR Char : Key)
			{
				bKey = bKey && IsKeyChar(Char);
			}
			if (bKey)
			{
				Out.Add(Key, ParseScalar(Token.Mid(Eq + 1)));
			}
		}
		return Out;
	}

	TMap<FString, FGameTestValue> ParseRegex(const FString& InLine, const FGameTestLogPattern& InPattern)
	{
		TMap<FString, FGameTestValue> Out;
		const FRegexPattern Pattern(InPattern.Regex);
		FRegexMatcher Matcher(Pattern, InLine);
		if (!Matcher.FindNext())
		{
			return Out;
		}
		for (int32 Index = 0; Index < InPattern.Names.Num(); ++Index)
		{
			const int32 Group = Index + 1;
			if (Matcher.GetCaptureGroupBeginning(Group) == INDEX_NONE)
			{
				continue;
			}
			Out.Add(InPattern.Names[Index], ParseScalar(Matcher.GetCaptureGroup(Group)));
		}
		return Out;
	}

	/** GameTest、UELink 自己打的日志不算：挂监听时打出的那行（带着要盯的文字）会让计数多 1，以前要靠「基线变量」抵掉。 */
	bool IsOwnCategory(const FName& InCategory)
	{
		const FString Category = InCategory.ToString();
		return Category.StartsWith(TEXT("LogGameTest")) || Category.StartsWith(TEXT("LogAgentPanel")) || Category.StartsWith(TEXT("LogUELink"));
	}

	void FEventLogTap::Serialize(const TCHAR* InData, ELogVerbosity::Type InVerbosity, const FName& InCategory)
	{
		if (InData == nullptr || IsOwnCategory(InCategory))
		{
			return;
		}
		const FString Line(InData);
		FScopeLock Guard(&GEventLock);
		for (TPair<FString, FWatch>& Pair : GEventWatches)
		{
			for (const FGameTestLogPattern& Pattern : Pair.Value.LogPatterns)
			{
				if (!Line.Contains(Pattern.Has, ESearchCase::IgnoreCase))
				{
					continue;
				}
				TMap<FString, FGameTestValue> Fields;
				if (Pattern.Fields == TEXT("kv"))
				{
					Fields = ParseKv(Line);
				}
				else if (Pattern.Fields == TEXT("regex") && !Pattern.Regex.IsEmpty())
				{
					Fields = ParseRegex(Line, Pattern);
				}
				// 原文也留着（截到 300 字）：没解析字段时断言、排查都靠它
				if (!Fields.Contains(TEXT("$line")))
				{
					Fields.Add(TEXT("$line"), FGameTestValue::FromString(Line.Left(300)));
				}
				NoteLocked(Pair.Value, Pattern.Name.IsEmpty() ? Pattern.Has : Pattern.Name, FGameTestValue::FromMap(MoveTemp(Fields)));
			}
		}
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

	FWatch* Find(const FString& InName)
	{
		return GEventWatches.Find(InName);
	}
}

void GameTestEventWatch::BeginRun(double InNowSeconds)
{
	namespace Detail = GameTestEventWatchDetail;
	Reset();
	FScopeLock Guard(&Detail::GEventLock);
	Detail::GEventRunStart = InNowSeconds;
	Detail::GEventStep.Reset();
	Detail::GEventStepStarts.Reset();
}

void GameTestEventWatch::Open(const FString& InName, const FGameTestEventWatchOptions& InOptions)
{
	namespace Detail = GameTestEventWatchDetail;
	GameTestEventSources::UnbindWatch(InName);
	FScopeLock Guard(&Detail::GEventLock);
	Detail::FWatch* Existing = Detail::Find(InName);
	if (Existing != nullptr)
	{
		Detail::Unbind(*Existing);
	}
	Detail::FWatch& Watch = Detail::GEventWatches.Add(InName);
	Watch.Options = InOptions;
	Watch.Options.Keep = FMath::Clamp(InOptions.Keep, 1, Detail::GEventMaxKeep);
	if (Detail::GEventRunStart <= 0.0)
	{
		Detail::GEventRunStart = GameTestClock::Now();
	}
}

bool GameTestEventWatch::Has(const FString& InName)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	return Detail::Find(InName) != nullptr;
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
			OutError = FString::Printf(TEXT("%s 上没有委托 %s（有：%s；Lua 里的事件改用 log 按日志记，或 luaFn 记 Lua 函数调用）"), *GetNameSafe(InObject), *Event,
				Have.Num() > 0 ? *FString::Join(Have, TEXT("、")) : TEXT("没有可绑的委托"));
			return false;
		}
		Properties.Add(Property);
	}
	FScopeLock Guard(&Detail::GEventLock);
	Detail::FWatch* Watch = Detail::Find(InName);
	if (Watch == nullptr)
	{
		OutError = FString::Printf(TEXT("监听 %s 还没开（内部错误：先 Open）"), *InName);
		return false;
	}
	for (int32 Index = 0; Index < Properties.Num(); ++Index)
	{
		UGameTestEventListener* Listener = NewObject<UGameTestEventListener>(GetTransientPackage());
		Listener->WatchName = InName;
		Listener->EventName = InEvents[Index];
		Listener->Signature = Properties[Index]->SignatureFunction.Get();
		FScriptDelegate Delegate;
		Delegate.BindUFunction(Listener, GET_FUNCTION_NAME_CHECKED(UGameTestEventListener, OnFired));
		Properties[Index]->AddDelegate(MoveTemp(Delegate), InObject);
		Detail::FBinding& Binding = Watch->Bindings.AddDefaulted_GetRef();
		Binding.Owner = InObject;
		Binding.Property = Properties[Index];
		Binding.Listener.Reset(Listener);
	}
	return true;
}

bool GameTestEventWatch::WatchLog(const FString& InName, const TArray<FGameTestLogPattern>& InPatterns, FString& OutError)
{
	namespace Detail = GameTestEventWatchDetail;
	if (InPatterns.Num() == 0)
	{
		OutError = TEXT("log 至少写一段文字");
		return false;
	}
	for (const FGameTestLogPattern& Pattern : InPatterns)
	{
		if (Pattern.Has.IsEmpty())
		{
			OutError = TEXT("log 的每一项都要写 has（日志行里包含的文字）");
			return false;
		}
		if (!Pattern.Fields.IsEmpty() && Pattern.Fields != TEXT("kv") && Pattern.Fields != TEXT("regex"))
		{
			OutError = FString::Printf(TEXT("log 的 fields 只能是 kv 或 regex，写的是 %s"), *Pattern.Fields);
			return false;
		}
		if (Pattern.Fields == TEXT("regex") && (Pattern.Regex.IsEmpty() || Pattern.Names.Num() == 0))
		{
			OutError = TEXT("fields: regex 要同时写 regex（带捕获组）和 names（每个捕获组的字段名）");
			return false;
		}
	}
	{
		FScopeLock Guard(&Detail::GEventLock);
		Detail::FWatch* Watch = Detail::Find(InName);
		if (Watch == nullptr)
		{
			OutError = FString::Printf(TEXT("监听 %s 还没开（内部错误：先 Open）"), *InName);
			return false;
		}
		Watch->LogPatterns = InPatterns;
	}
	// 出了自己的锁再挂日志设备（2.21.0，和 FGameTestLogTap、UELink 的 FAgentPanelLog 一样）：摘挂要动 GLog 的设备表，
	// 别的线程正在写日志时它占着设备表、在 Serialize 里等 GEventLock；我们握着 GEventLock 去等设备表，两边就互等，编辑器再也不响应。
	// 挂上之前打出来的行收不到，和以前一样：监听从这一刻开始算。
	if (!Detail::GEventLogAttached && GLog != nullptr)
	{
		GLog->AddOutputDevice(&Detail::GEventLogTap);
		Detail::GEventLogAttached = true;
	}
	return true;
}

void GameTestEventWatch::Note(const FString& InName, const FString& InEvent, const FGameTestValue& InData)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	if (Detail::FWatch* Watch = Detail::Find(InName))
	{
		Detail::NoteLocked(*Watch, InEvent, InData);
	}
}

void GameTestEventWatch::Note(const FString& InName, const FString& InEvent)
{
	Note(InName, InEvent, FGameTestValue::Null());
}

void GameTestEventWatch::NoteStepStart(const FString& InStepKey, double InNowSeconds)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	Detail::GEventStep = InStepKey;
	if (!InStepKey.IsEmpty())
	{
		Detail::GEventStepStarts.Add(InStepKey, InNowSeconds);
	}
}

bool GameTestEventWatch::StepStartedAt(const FString& InStepKey, double& OutSeconds)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	const double* Found = Detail::GEventStepStarts.Find(InStepKey);
	if (Found == nullptr)
	{
		return false;
	}
	OutSeconds = *Found;
	return true;
}

TSharedRef<FJsonObject> GameTestEventWatch::RecordToJson(const FGameTestEventRecord& InRecord)
{
	namespace Detail = GameTestEventWatchDetail;
	const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetNumberField(TEXT("n"), InRecord.N);
	Json->SetStringField(TEXT("name"), InRecord.Name);
	Json->SetNumberField(TEXT("atMs"), FMath::RoundToDouble((InRecord.At - Detail::GEventRunStart) * 1000.0));
	Json->SetNumberField(TEXT("frame"), static_cast<double>(InRecord.Frame));
	if (!InRecord.Step.IsEmpty())
	{
		Json->SetStringField(TEXT("step"), InRecord.Step);
	}
	const TSharedPtr<FJsonValue> Data = InRecord.Data.ToTypedJson(30, 3);
	if (Data.IsValid())
	{
		Json->SetField(TEXT("data"), Data);
	}
	return Json;
}

double GameTestEventWatch::RunStartSeconds()
{
	namespace Detail = GameTestEventWatchDetail;
	return Detail::GEventRunStart;
}

bool GameTestEventWatch::Read(const FString& InName, FGameTestValue& OutValue)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	const Detail::FWatch* Watch = Detail::Find(InName);
	if (Watch == nullptr)
	{
		return false;
	}
	TArray<FGameTestValue> Seq;
	for (const FGameTestEventRecord& Record : Watch->Records)
	{
		Seq.Add(FGameTestValue::FromString(Record.Name));
	}
	TMap<FString, FGameTestValue> Counts;
	for (const TPair<FString, int32>& Pair : Watch->Counts)
	{
		Counts.Add(Pair.Key, FGameTestValue::FromNumber(Pair.Value));
	}
	TArray<FGameTestValue> Items;
	for (int32 Index = FMath::Max(0, Watch->Records.Num() - Detail::GEventRecentItems); Index < Watch->Records.Num(); ++Index)
	{
		const FGameTestEventRecord& Record = Watch->Records[Index];
		TMap<FString, FGameTestValue> Item;
		Item.Add(TEXT("n"), FGameTestValue::FromNumber(Record.N));
		Item.Add(TEXT("name"), FGameTestValue::FromString(Record.Name));
		Item.Add(TEXT("atMs"), FGameTestValue::FromNumber(FMath::RoundToDouble((Record.At - Detail::GEventRunStart) * 1000.0)));
		Item.Add(TEXT("step"), FGameTestValue::FromString(Record.Step));
		Item.Add(TEXT("data"), Record.Data);
		Items.Add(FGameTestValue::FromMap(MoveTemp(Item)));
	}
	const int32* Cursor = Watch->Cursors.Find(FString());
	TMap<FString, FGameTestValue> Fields;
	Fields.Add(TEXT("count"), FGameTestValue::FromNumber(Watch->Total));
	Fields.Add(TEXT("seq"), FGameTestValue::FromArray(MoveTemp(Seq)));
	Fields.Add(TEXT("counts"), FGameTestValue::FromMap(MoveTemp(Counts)));
	Fields.Add(TEXT("last"), Watch->Records.Num() > 0 ? FGameTestValue::FromString(Watch->Records.Last().Name) : FGameTestValue::Null());
	Fields.Add(TEXT("lastData"), Watch->Records.Num() > 0 ? Watch->Records.Last().Data : FGameTestValue::Null());
	Fields.Add(TEXT("cursor"), FGameTestValue::FromNumber(Cursor != nullptr ? *Cursor : 0));
	Fields.Add(TEXT("dropped"), FGameTestValue::FromNumber(Watch->Dropped));
	Fields.Add(TEXT("items"), FGameTestValue::FromArray(MoveTemp(Items)));
	OutValue = FGameTestValue::FromMap(MoveTemp(Fields));
	return true;
}

bool GameTestEventWatch::Records(const FString& InName, int32 InFromN, TArray<FGameTestEventRecord>& OutRecords)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	const Detail::FWatch* Watch = Detail::Find(InName);
	if (Watch == nullptr)
	{
		return false;
	}
	OutRecords.Reset();
	for (const FGameTestEventRecord& Record : Watch->Records)
	{
		if (Record.N > InFromN)
		{
			OutRecords.Add(Record);
		}
	}
	return true;
}

int32 GameTestEventWatch::GetCursor(const FString& InName, const FString& InConsumer)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	const Detail::FWatch* Watch = Detail::Find(InName);
	if (Watch == nullptr)
	{
		return 0;
	}
	const int32* Cursor = Watch->Cursors.Find(InConsumer);
	return Cursor != nullptr ? *Cursor : 0;
}

void GameTestEventWatch::SetCursor(const FString& InName, int32 InN, const FString& InConsumer)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	if (Detail::FWatch* Watch = Detail::Find(InName))
	{
		int32& Cursor = Watch->Cursors.FindOrAdd(InConsumer);
		Cursor = FMath::Max(Cursor, InN);
	}
}

int32 GameTestEventWatch::OldestN(const FString& InName)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	const Detail::FWatch* Watch = Detail::Find(InName);
	if (Watch == nullptr)
	{
		return 1;
	}
	return Watch->Records.Num() > 0 ? Watch->Records[0].N : Watch->NextN;
}

int32 GameTestEventWatch::LastN(const FString& InName)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	const Detail::FWatch* Watch = Detail::Find(InName);
	return Watch != nullptr ? Watch->NextN - 1 : 0;
}

bool GameTestEventWatch::GetOptions(const FString& InName, FGameTestEventWatchOptions& OutOptions)
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	const Detail::FWatch* Watch = Detail::Find(InName);
	if (Watch == nullptr)
	{
		return false;
	}
	OutOptions = Watch->Options;
	return true;
}

TArray<FString> GameTestEventWatch::Names()
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	TArray<FString> Out;
	Detail::GEventWatches.GetKeys(Out);
	return Out;
}

TSharedPtr<FJsonObject> GameTestEventWatch::FlushToFiles()
{
	namespace Detail = GameTestEventWatchDetail;
	FScopeLock Guard(&Detail::GEventLock);
	if (Detail::GEventWatches.Num() == 0)
	{
		return nullptr;
	}
	const TSharedRef<FJsonObject> Summary = MakeShared<FJsonObject>();
	for (const TPair<FString, Detail::FWatch>& Pair : Detail::GEventWatches)
	{
		const Detail::FWatch& Watch = Pair.Value;
		const TSharedRef<FJsonObject> One = MakeShared<FJsonObject>();
		One->SetNumberField(TEXT("count"), Watch.Total);
		if (Watch.Dropped > 0)
		{
			One->SetNumberField(TEXT("dropped"), Watch.Dropped);
		}
		if (!Watch.Options.Contract.IsEmpty())
		{
			One->SetStringField(TEXT("contract"), Watch.Options.Contract);
		}
		// 整卷写文件，报告只带路径和条数（面板 ADR 0067：长内容写文件只回路径）
		if (!Watch.Options.RunDir.IsEmpty() && Watch.Records.Num() > 0)
		{
			const FString Rel = FString::Printf(TEXT("events/%s.jsonl"), *FPaths::MakeValidFileName(Pair.Key, TEXT('_')));
			FString Text;
			for (const FGameTestEventRecord& Record : Watch.Records)
			{
				Text += GameTestJson::ToCompactString(GameTestEventWatch::RecordToJson(Record));
				Text += TEXT("\n");
			}
			const FString Path = FPaths::Combine(Watch.Options.RunDir, Rel);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
			if (FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				// 相对项目根：面板按它读文件画时间轴（和截图、性能曲线一样）
				One->SetStringField(TEXT("file"), GameTestShot::ToProjectRelative(Path));
			}
		}
		Summary->SetObjectField(Pair.Key, One);
	}
	return Summary;
}

void GameTestEventWatch::Reset()
{
	namespace Detail = GameTestEventWatchDetail;
	GameTestEventSources::UnbindAll();
	// 先摘日志设备、再拿自己的锁清表（2.21.0）：反过来会和正在写日志的线程互等，见 WatchLog。
	// 已经取到设备表的线程在摘掉以后还可能再调一次 Serialize：Tap 是静态对象，不会悬空；它要拿 GEventLock 才看得到监听表，
	// 清表之前到的记进马上要清掉的那一卷，清表之后到的看到空表，什么都不做。
	if (Detail::GEventLogAttached && GLog != nullptr)
	{
		GLog->RemoveOutputDevice(&Detail::GEventLogTap);
		Detail::GEventLogAttached = false;
	}
	FScopeLock Guard(&Detail::GEventLock);
	for (TPair<FString, Detail::FWatch>& Pair : Detail::GEventWatches)
	{
		Detail::Unbind(Pair.Value);
	}
	Detail::GEventWatches.Reset();
	Detail::GEventStep.Reset();
}
