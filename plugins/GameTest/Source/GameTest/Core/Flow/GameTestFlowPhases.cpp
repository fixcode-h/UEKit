// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Flow/GameTestFlow.h"
#include "Core/Flow/GameTestNode.h"
#include "Dom/JsonObject.h"

/**
 * 三段（执行前 setup / 执行 steps / 执行后 teardown，2.8.0）的进度和调用层级：给 gt.job、推送事件和记录用。
 * 和主循环分开放：这里只读帧和记录，不改流程状态。
 */

TArray<FString> FGameTestFlow::CurrentCalls() const
{
	TArray<FString> Calls;
	for (const FFrame& Frame : Frames)
	{
		if (Frame.Kind == EFrameKind::Block && Frame.Node != nullptr && Frame.Node->Action == FName(TEXT("call")))
		{
			Calls.Add(Frame.Node->Key());
		}
	}
	return Calls;
}

void FGameTestFlow::StampPhase(FGameTestStep& InOutStep) const
{
	// 从栈顶往下找最近的一段：子脚本自己的列表不是这份脚本的三段，跳过去接着找调用它的那一段。
	// 以前只有段的直接子步骤带标记，面板把预备段 group 里跑的步骤算进了开始段（用户 2026-11-30）
	for (int32 Index = Frames.Num() - 1; Index >= 0; --Index)
	{
		const FFrame& Frame = Frames[Index];
		if (Frame.Kind != EFrameKind::List || Frame.List == nullptr)
		{
			continue;
		}
		if (Frame.List == &Script->Setup)
		{
			InOutStep.bSetup = true;
			return;
		}
		if (Frame.List == &Script->Teardown)
		{
			InOutStep.bTeardown = true;
			return;
		}
		if (Frame.List == &Script->Steps)
		{
			return;
		}
	}
}

const TCHAR* FGameTestFlow::GetPhase() const
{
	if (bInTeardown)
	{
		return TEXT("teardown");
	}
	return bSetupDone ? TEXT("steps") : TEXT("setup");
}

TSharedPtr<FJsonObject> FGameTestFlow::PhaseCounts() const
{
	// 顶层节点跑完一个（不管通过、失败、跳过、禁用）算一步：子脚本里的（有 calls）、块里的不数，同一个节点只数一次。
	// 按路径认顶层（`setup.1`，附带 GM 外面那层 `setup.1#hooks` 和主步骤算一个）：块自己的记录 bNested 也是 true，
	// 2.9.5 前按 bNested 排除，group 这类块永远不算，预备段两个 group 跑完了还显示 0 步
	TSet<FString> Setup;
	TSet<FString> Steps;
	TSet<FString> Teardown;
	for (const FGameTestStepRecord& Record : Report.Steps)
	{
		if (Record.Calls.Num() > 0 || Record.Step.Path.IsEmpty())
		{
			continue;
		}
		FString Path = Record.Step.Path;
		int32 Hash = INDEX_NONE;
		if (Path.FindChar(TEXT('#'), Hash))
		{
			Path.LeftInline(Hash);
		}
		int32 Dot = INDEX_NONE;
		if (!Path.FindLastChar(TEXT('.'), Dot) || !Path.Mid(Dot + 1).IsNumeric())
		{
			continue;
		}
		const FString ListKey = Path.Left(Dot);
		TSet<FString>* Into = ListKey == TEXT("setup") || ListKey == TEXT("_settings.setup") || ListKey == TEXT("_pie.setup") ? &Setup
			: ListKey == TEXT("steps") ? &Steps
			: ListKey == TEXT("teardown") ? &Teardown
			: nullptr;
		if (Into != nullptr)
		{
			Into->Add(Path);
		}
	}
	const TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	const auto Add = [&Out](const TCHAR* InName, int32 InDone, int32 InTotal)
	{
		const TSharedPtr<FJsonObject> Phase = MakeShared<FJsonObject>();
		Phase->SetNumberField(TEXT("done"), FMath::Min(InDone, InTotal));
		Phase->SetNumberField(TEXT("total"), InTotal);
		Out->SetObjectField(InName, Phase);
	};
	Add(TEXT("setup"), Setup.Num(), Script->Setup.Nodes.Num());
	Add(TEXT("steps"), Steps.Num(), Script->Steps.Nodes.Num());
	Add(TEXT("teardown"), Teardown.Num(), Script->Teardown.Nodes.Num());
	return Out;
}
