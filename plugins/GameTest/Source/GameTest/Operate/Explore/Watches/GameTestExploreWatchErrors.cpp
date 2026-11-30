// Copyright Epic Games, Inc. All Rights Reserved.

// 乱点时盯错误日志：Lua 报错、Ensure、任何类别的 Error 都算（ensure 失败在日志里也是 Error 级）。

#include "Operate/Explore/Watches/GameTestExploreWatchBuiltins.h"

#include "Core/GameTestLogTap.h"
#include "Operate/Explore/GameTestExplore.h"

namespace
{
	class FGameTestExploreWatchErrors final : public IGameTestExploreWatch
	{
	public:
		virtual void Begin(const FGameTestExploreOptions& InOptions, const FGameTestExploreTick& InTick) override
		{
			Ignore = InOptions.IgnoreErrors;
			Seen = InTick.LogTap != nullptr ? InTick.LogTap->GetErrorSeq() : 0;
		}

		virtual bool Check(const FGameTestExploreTick& InTick, FGameTestExploreProblem& OutProblem) override
		{
			if (InTick.LogTap == nullptr)
			{
				return false;
			}
			const uint64 Now = InTick.LogTap->GetErrorSeq();
			if (Now == Seen)
			{
				return false;
			}
			// 一帧里来了几条错误时只拿得到最后一条：问题按「这一下之后出了错」记，原文给最后一条，完整的在日志里
			Seen = Now;
			const FString Line = InTick.LogTap->GetLastError();
			for (const FString& Word : Ignore)
			{
				if (Line.Contains(Word, ESearchCase::IgnoreCase))
				{
					return false;
				}
			}
			if (Line.Contains(TEXT("Ensure condition failed")) || Line.Contains(TEXT("ensure(")))
			{
				OutProblem.Kind = TEXT("ensure");
			}
			else if (Line.Contains(TEXT("lua"), ESearchCase::IgnoreCase))
			{
				OutProblem.Kind = TEXT("lua");
			}
			else
			{
				OutProblem.Kind = TEXT("error");
			}
			OutProblem.Message = InTick.LastClick.IsEmpty()
				? FString::Printf(TEXT("出了错误日志：%s"), *Line.Left(300))
				: FString::Printf(TEXT("点了 %s 之后出了错误日志：%s"), *InTick.LastClick, *Line.Left(300));
			return true;
		}

	private:
		TArray<FString> Ignore;
		uint64 Seen = 0;
	};
}

namespace GameTestExploreBuiltinWatches
{
	TSharedRef<IGameTestExploreWatch> MakeErrors()
	{
		return MakeShared<FGameTestExploreWatchErrors>();
	}
}
