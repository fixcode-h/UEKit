// 推送通道几个文件共用的小工具（拼一行 JSON、截断文字）和上限常量。
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace UELinkStream
{
	static constexpr int32 MaxSubscribers = 8;
	/** 每个订阅者的发送缓冲：客户端不读、攒过这么多就断开 */
	static constexpr int32 HardOutCap = 16 * 1024 * 1024;
	static constexpr int32 MaxTestMessageChars = 1000;
	static constexpr int32 MaxFinishedTests = 4000;
	static constexpr double TestIdleBeforeFirstSeconds = 90.0;
	static constexpr double TestIdleSeconds = 30.0;
	static constexpr int64 MaxConsoleTailBytes = 2 * 1024 * 1024;
	static constexpr int32 MaxConsoleTailLines = 4000;
	static constexpr int32 MaxMessageChars = 4000;
	/** livecoding.status 里留多少行编译输出 */
	static constexpr int32 MaxStatusOutputLines = 400;

	inline FString ToJson(const TSharedRef<FJsonObject>& Object)
	{
		FString Out;
		TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Object, Writer);
		return Out;
	}

	inline FString Result(bool bOk, const FString& Message = FString())
	{
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetBoolField(TEXT("ok"), bOk);
		if (!Message.IsEmpty())
		{
			Obj->SetStringField(TEXT("message"), Message);
		}
		return ToJson(Obj);
	}

	inline FString Clip(const FString& Text, int32 MaxChars)
	{
		return Text.Len() <= MaxChars ? Text : Text.Left(MaxChars) + TEXT("...");
	}

	inline TArray<TSharedPtr<FJsonValue>> StringValues(const TArray<FString>& Values)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		Out.Reserve(Values.Num());
		for (const FString& V : Values)
		{
			Out.Add(MakeShared<FJsonValueString>(V));
		}
		return Out;
	}
}
