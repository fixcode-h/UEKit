// Copyright Epic Games, Inc. All Rights Reserved.

// events.watch 的 track（2.15.0，X2）：每帧读一个值，变了就记一条 {from, to}。
// 等待只能看「现在」，2 秒的瞬态（Opening）夹在两次检查之间就漏了；采样跟着帧走，每次变化都进录像带。

#include "Core/Events/GameTestEventWatch.h"
#include "Core/Events/Sources/GameTestEventSource.h"
#include "Core/Expr/GameTestExpr.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace GameTestEventTrackDetail
{
	struct FTrack
	{
		FString Name;
		/** 表达式（不带 `=`）：`@luaMod.Game.Clink.State`、`@sub.UQuestSubsystem.Stage`。 */
		FString Expr;
		int32 EveryMs = 0;
		double NextAt = 0.0;
		bool bHas = false;
		FGameTestValue Last;
		/** 读不到时的原因（变了才记一条）。 */
		FString LastError;
	};

	bool ParseOne(const TSharedPtr<FJsonValue>& InItem, FTrack& OutTrack, FString& OutError)
	{
		FString Text;
		if (InItem.IsValid() && InItem->TryGetString(Text))
		{
			OutTrack.Expr = Text;
		}
		else
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (!InItem.IsValid() || !InItem->TryGetObject(Object) || Object == nullptr || !Object->IsValid())
			{
				OutError = TEXT("track 的每一项写成表达式字符串（\"@luaMod.Game.Clink.State\"），或 {name, value, everyMs}");
				return false;
			}
			for (const auto& Pair : (*Object)->Values)
			{
				if (Pair.Key != TEXT("name") && Pair.Key != TEXT("value") && Pair.Key != TEXT("everyMs"))
				{
					OutError = FString::Printf(TEXT("track 的项只认 name、value、everyMs，多写了 %s"), *Pair.Key);
					return false;
				}
			}
			(*Object)->TryGetStringField(TEXT("value"), OutTrack.Expr);
			(*Object)->TryGetStringField(TEXT("name"), OutTrack.Name);
			double Every = 0.0;
			if ((*Object)->TryGetNumberField(TEXT("everyMs"), Every))
			{
				OutTrack.EveryMs = FMath::Clamp(static_cast<int32>(Every), 0, 60000);
			}
		}
		OutTrack.Expr.TrimStartAndEndInline();
		OutTrack.Expr.RemoveFromStart(TEXT("="));
		if (OutTrack.Expr.IsEmpty())
		{
			OutError = TEXT("track 的 value 要写要盯的值（表达式，如 @luaMod.Game.Clink.State）");
			return false;
		}
		FString ParseError;
		if (!GameTestExprCache::Get(OutTrack.Expr, ParseError).IsValid())
		{
			OutError = FString::Printf(TEXT("track 的 %s 解析不了：%s"), *OutTrack.Expr, *ParseError);
			return false;
		}
		if (OutTrack.Name.IsEmpty())
		{
			OutTrack.Name = OutTrack.Expr;
		}
		return true;
	}

	bool ParseAll(const TSharedPtr<FJsonValue>& InJson, TArray<FTrack>& OutTracks, FString& OutError)
	{
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (InJson.IsValid() && InJson->TryGetArray(List) && List != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Item : *List)
			{
				if (!ParseOne(Item, OutTracks.AddDefaulted_GetRef(), OutError))
				{
					return false;
				}
			}
		}
		else if (!ParseOne(InJson, OutTracks.AddDefaulted_GetRef(), OutError))
		{
			return false;
		}
		if (OutTracks.Num() == 0)
		{
			OutError = TEXT("track 至少写一个要盯的值");
			return false;
		}
		return true;
	}

	class FTrackSource final : public IGameTestEventSource
	{
	public:
		virtual FName GetKey() const override { return TEXT("track"); }
		virtual FString GetSummary() const override { return TEXT("每帧读一个值，变了记一条 {from, to}（第一次读到记 initial）"); }

		virtual bool Start(const FString& InWatch, const TSharedPtr<FJsonValue>& InJson, FGameTestFlowContext& InContext, FString& OutSummary, FString& OutError) override
		{
			TArray<FTrack> Parsed;
			if (!ParseAll(InJson, Parsed, OutError))
			{
				return false;
			}
			TArray<FString> Names;
			for (const FTrack& Track : Parsed)
			{
				Names.Add(Track.Name);
			}
			Watches.Add(InWatch, MoveTemp(Parsed));
			// 挂上就读一次：初值进录像带，后面的变化从它算
			SampleWatch(InWatch, Watches[InWatch], InContext, 0.0);
			OutSummary = FString::Printf(TEXT("每帧盯 %s"), *FString::Join(Names, TEXT("、")));
			return true;
		}

		virtual void Tick(FGameTestFlowContext& InContext, double InNowSeconds) override
		{
			for (TPair<FString, TArray<FTrack>>& Pair : Watches)
			{
				SampleWatch(Pair.Key, Pair.Value, InContext, InNowSeconds);
			}
		}

		virtual void Stop(const FString& InWatch) override { Watches.Remove(InWatch); }
		virtual void StopAll() override { Watches.Reset(); }

		virtual void Validate(const TSharedPtr<FJsonValue>& InJson, FGameTestDiagSink& InSink) const override
		{
			TArray<FTrack> Parsed;
			FString Error;
			if (!ParseAll(InJson, Parsed, Error))
			{
				InSink.Error(TEXT("bad_type"), Error);
			}
		}

	private:
		TMap<FString, TArray<FTrack>> Watches;

		static void SampleWatch(const FString& InWatch, TArray<FTrack>& InTracks, FGameTestFlowContext& InContext, double InNowSeconds)
		{
			FGameTestFlowContext::FReadOnlyScope ReadOnly(InContext);
			for (FTrack& Track : InTracks)
			{
				if (InNowSeconds > 0.0 && InNowSeconds < Track.NextAt)
				{
					continue;
				}
				Track.NextAt = InNowSeconds + Track.EveryMs / 1000.0;
				const FGameTestValue Value = GameTestExprCache::Eval(Track.Expr, InContext);
				TMap<FString, FGameTestValue> Data;
				if (Value.IsUnresolved())
				{
					// 读不到也是一种状态（对象还没创建、PIE 刚停）：原因变了才记，不每帧刷
					if (Track.LastError == Value.GetString())
					{
						continue;
					}
					Track.LastError = Value.GetString();
					Data.Add(TEXT("from"), Track.bHas ? Track.Last : FGameTestValue::Null());
					Data.Add(TEXT("to"), FGameTestValue::Null());
					Data.Add(TEXT("err"), FGameTestValue::FromString(Value.GetString()));
					Track.bHas = false;
					GameTestEventWatch::Note(InWatch, Track.Name, FGameTestValue::FromMap(MoveTemp(Data)));
					continue;
				}
				const bool bFirst = !Track.bHas && Track.LastError.IsEmpty();
				if (Track.bHas && Track.Last.LooseEquals(Value) && Track.Last.TypeName() == Value.TypeName())
				{
					continue;
				}
				Data.Add(TEXT("from"), Track.bHas ? Track.Last : FGameTestValue::Null());
				Data.Add(TEXT("to"), Value);
				if (bFirst)
				{
					Data.Add(TEXT("initial"), FGameTestValue::FromBool(true));
				}
				Track.Last = Value;
				Track.bHas = true;
				Track.LastError.Reset();
				GameTestEventWatch::Note(InWatch, Track.Name, FGameTestValue::FromMap(MoveTemp(Data)));
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterEventSourceTrack()
	{
		GameTestEventSources::Get().Register(MakeShared<GameTestEventTrackDetail::FTrackSource>());
	}
}
