// Copyright Epic Games, Inc. All Rights Reserved.

// explore 的参数：校验、默认值、默认黑名单（设计稿 T4，用户 2026-11-30 定 Q7：默认黑名单 + 只在指定界面里点）。

#include "Operate/Explore/GameTestExplore.h"

#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestJson.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "InputCoreTypes.h"

namespace
{
	/** 字符串数组字段：每项去掉首尾空白、空的不要；写成别的类型报错。 */
	bool ReadExploreStrings(const FJsonObject& InParams, const TCHAR* InField, TArray<FString>& OutValues, FString& OutError)
	{
		if (!InParams.HasField(InField))
		{
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* Values = GameTestJson::TryGetArray(InParams, InField);
		if (Values == nullptr)
		{
			OutError = FString::Printf(TEXT("explore 的 %s 要写成字符串数组，例如 [\"商城\", \"Shop\"]"), InField);
			return false;
		}
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			FString Text;
			if (!Value.IsValid() || !Value->TryGetString(Text))
			{
				OutError = FString::Printf(TEXT("explore 的 %s 里每一项都要是字符串"), InField);
				return false;
			}
			Text.TrimStartAndEndInline();
			if (!Text.IsEmpty())
			{
				OutValues.Add(Text);
			}
		}
		return true;
	}

	/** 整数字段：写了就要在 [InMin, InMax] 里，超范围报错并写出范围。 */
	bool ReadExploreInt(const FJsonObject& InParams, const TCHAR* InField, int32 InMin, int32 InMax, int32& InOutValue, FString& OutError)
	{
		if (!InParams.HasField(InField))
		{
			return true;
		}
		double Number = 0.0;
		if (!GameTestJson::TryGetNumber(InParams, InField, Number))
		{
			OutError = FString::Printf(TEXT("explore 的 %s 要写数字"), InField);
			return false;
		}
		if (Number < InMin || Number > InMax)
		{
			OutError = FString::Printf(TEXT("explore 的 %s 要在 %d 到 %d 之间，收到 %s"), InField, InMin, InMax, *FString::SanitizeFloat(Number));
			return false;
		}
		InOutValue = static_cast<int32>(Number);
		return true;
	}
}

const TArray<FString>& FGameTestExploreOptions::DefaultDeny()
{
	// 点了收不回（花钱、删东西）或会离开游戏（退出、注销）的字样；中英文都列，按子串、不分大小写比
	static const TArray<FString> Deny = {
		TEXT("购买"), TEXT("支付"), TEXT("充值"), TEXT("付费"), TEXT("删除"), TEXT("退出"), TEXT("注销"), TEXT("登出"),
		TEXT("Buy"), TEXT("Purchase"), TEXT("Pay"), TEXT("Recharge"), TEXT("TopUp"), TEXT("Delete"), TEXT("Quit"), TEXT("Exit"), TEXT("Logout"), TEXT("LogOut"),
	};
	return Deny;
}

bool FGameTestExploreOptions::Parse(const FJsonObject& InParams, FGameTestExploreOptions& OutOptions, FString& OutError)
{
	OutOptions = FGameTestExploreOptions();

	if (!GameTestHandlers::TargetText(InParams, TEXT("in"), OutOptions.Scope, OutError))
	{
		return false;
	}

	if (!ReadExploreInt(InParams, TEXT("clicks"), 0, 10000, OutOptions.Clicks, OutError))
	{
		return false;
	}
	if (InParams.HasField(TEXT("seconds")))
	{
		double Seconds = 0.0;
		if (!GameTestJson::TryGetNumber(InParams, TEXT("seconds"), Seconds) || Seconds < 0.0 || Seconds > 3600.0)
		{
			OutError = TEXT("explore 的 seconds 要写 0 到 3600 之间的秒数（0 = 不按时间停）");
			return false;
		}
		OutOptions.Seconds = Seconds;
	}
	if (OutOptions.Clicks == 0 && OutOptions.Seconds <= 0.0)
	{
		OutError = TEXT("explore 的 clicks 和 seconds 不能都是 0：至少给一个上限，不然会一直点下去");
		return false;
	}
	if (!ReadExploreInt(InParams, TEXT("intervalMs"), 0, 10000, OutOptions.IntervalMs, OutError)
		|| !ReadExploreInt(InParams, TEXT("backWaitMs"), 100, 30000, OutOptions.BackWaitMs, OutError)
		|| !ReadExploreInt(InParams, TEXT("depth"), 1, 100, OutOptions.Depth, OutError)
		|| !ReadExploreInt(InParams, TEXT("hitchMs"), 100, 60000, OutOptions.HitchMs, OutError))
	{
		return false;
	}
	if (InParams.HasField(TEXT("seed")))
	{
		if (!ReadExploreInt(InParams, TEXT("seed"), 0, MAX_int32, OutOptions.Seed, OutError))
		{
			return false;
		}
		OutOptions.bSeedGiven = true;
	}

	bool bDefaultDeny = true;
	GameTestJson::TryGetBool(InParams, TEXT("defaultDeny"), bDefaultDeny);
	if (bDefaultDeny)
	{
		OutOptions.Deny = DefaultDeny();
	}
	if (!ReadExploreStrings(InParams, TEXT("deny"), OutOptions.Deny, OutError)
		|| !ReadExploreStrings(InParams, TEXT("ignoreErrors"), OutOptions.IgnoreErrors, OutError))
	{
		return false;
	}

	if (InParams.HasField(TEXT("backKey")))
	{
		if (!GameTestJson::TryGetString(InParams, TEXT("backKey"), OutOptions.BackKey))
		{
			OutError = TEXT("explore 的 backKey 要写 UE 键名（Escape、Android_Back、Gamepad_FaceButton_Right），写空串表示不按返回键");
			return false;
		}
		OutOptions.BackKey.TrimStartAndEndInline();
	}
	if (!OutOptions.BackKey.IsEmpty())
	{
		const FKey Key = FKey(FName(*OutOptions.BackKey));
		if (!Key.IsValid())
		{
			OutError = FString::Printf(TEXT("explore 的 backKey「%s」不是 UE 认识的键名（常用 Escape、Android_Back、Gamepad_FaceButton_Right；写空串表示不按返回键）"), *OutOptions.BackKey);
			return false;
		}
	}

	GameTestJson::TryGetBool(InParams, TEXT("stopOnProblem"), OutOptions.bStopOnProblem);
	GameTestJson::TryGetBool(InParams, TEXT("failOnProblem"), OutOptions.bFailOnProblem);
	GameTestJson::TryGetString(InParams, TEXT("saveAs"), OutOptions.SaveAs);
	return true;
}
