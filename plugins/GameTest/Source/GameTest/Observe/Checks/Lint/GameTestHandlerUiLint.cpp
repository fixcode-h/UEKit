// Copyright Epic Games, Inc. All Rights Reserved.

// ui.lint（2.13.0，设计稿 T5）：查屏上界面的规范问题——文字溢出、没翻译的本地化键、超出视口、被挡住、叠在一起。

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Core/GameTestAction.h"
#include "Core/GameTestHandlerShared.h"
#include "Core/GameTestJson.h"
#include "Observe/GameTestSnapshot.h"
#include "Observe/GameTestWidgetNode.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Shot/GameTestShot.h"

namespace GameTestUiLintHandlerImpl
{
	/** payload 里最多列这么多条，再多写进文件（面板 ADR 0067：返回不超过 4000 字）。 */
	constexpr int32 GUiLintMaxInline = 20;

	TArray<FString> ReadStringList(const FJsonObject& InParams, const TCHAR* InField)
	{
		TArray<FString> Out;
		const TArray<TSharedPtr<FJsonValue>>* List = GameTestJson::TryGetArray(InParams, InField);
		if (List == nullptr)
		{
			return Out;
		}
		for (const TSharedPtr<FJsonValue>& Item : *List)
		{
			FString Text;
			if (Item.IsValid() && Item->TryGetString(Text) && !Text.TrimStartAndEnd().IsEmpty())
			{
				Out.Add(Text.TrimStartAndEnd());
			}
		}
		return Out;
	}

	EGameTestStepStatus HandleUiLint(FGameTestStepContext& InContext)
	{
		const FJsonObject& Params = *InContext.Step->Params;

		const TArray<FString> Wanted = ReadStringList(Params, TEXT("rules"));
		const TArray<FString> Ignore = ReadStringList(Params, TEXT("ignore"));
		int32 Allow = 0;
		GameTestJson::TryGetInt(Params, TEXT("allow"), Allow);

		// 查哪里：给 target 就只查那棵子树，否则屏上全部界面
		TArray<TSharedPtr<FGameTestWidgetNode>> Roots;
		if (!InContext.Step->Target.IsEmpty())
		{
			TSharedPtr<FGameTestWidgetNode> Node;
			FString Error;
			if (!GameTestHandlers::TryResolveStepTarget(InContext, Node, Error) || !Node.IsValid())
			{
				InContext.Message = Error;
				return GameTestHandlers::StepFailed;
			}
			Roots.Add(Node);
		}
		else
		{
			if (InContext.World == nullptr)
			{
				InContext.Message = TEXT("没有正在跑的游戏世界（先确保游戏在跑）");
				return GameTestHandlers::StepFailed;
			}
			GameTestSnapshot::CaptureScreens(InContext.World, Roots, /*bInLight=*/true);
		}

		TArray<FGameTestLintIssue> Issues;
		TArray<FString> RuleList;
		int32 Checked = 0;
		FString RunError;
		if (!GameTestUiLint::Run(Roots, Wanted, Ignore, Issues, RuleList, Checked, RunError))
		{
			InContext.Message = RunError;
			return GameTestHandlers::StepFailed;
		}

		TMap<FString, int32> Counts;
		TArray<TSharedPtr<FJsonValue>> Inline;
		TArray<TSharedPtr<FJsonValue>> All;
		for (const FGameTestLintIssue& Issue : Issues)
		{
			++Counts.FindOrAdd(Issue.Rule.ToString());
			const TSharedRef<FJsonObject> Json = GameTestUiLint::IssueToJson(Issue);
			All.Add(MakeShared<FJsonValueObject>(Json));
			if (Inline.Num() < GUiLintMaxInline)
			{
				Inline.Add(MakeShared<FJsonValueObject>(Json));
			}
		}
		const TSharedRef<FJsonObject> CountJson = MakeShared<FJsonObject>();
		for (const TPair<FString, int32>& Pair : Counts)
		{
			CountJson->SetNumberField(Pair.Key, Pair.Value);
		}
		TArray<TSharedPtr<FJsonValue>> RuleNames;
		for (const FString& Rule : RuleList)
		{
			RuleNames.Add(MakeShared<FJsonValueString>(Rule));
		}
		FJsonObject& Payload = *InContext.Payload;
		Payload.SetArrayField(TEXT("rules"), RuleNames);
		Payload.SetNumberField(TEXT("checked"), Checked);
		Payload.SetNumberField(TEXT("total"), Issues.Num());
		Payload.SetObjectField(TEXT("counts"), CountJson);
		if (Inline.Num() > 0)
		{
			Payload.SetArrayField(TEXT("issues"), Inline);
		}
		if (All.Num() > Inline.Num() && !InContext.OutputDir.IsEmpty())
		{
			const FString Path = FPaths::Combine(InContext.OutputDir, FString::Printf(TEXT("%02d-ui-lint.json"), InContext.Step->Index));
			if (FFileHelper::SaveStringToFile(GameTestJson::ToCompactString(All), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				Payload.SetStringField(TEXT("file"), GameTestShot::ToProjectRelative(Path));
			}
		}

		if (Issues.Num() <= Allow)
		{
			InContext.Message = Issues.Num() == 0 ? FString::Printf(TEXT("界面规范检查通过（看了 %d 个控件）"), Checked)
				: FString::Printf(TEXT("界面规范有 %d 处问题，没超过 allow=%d"), Issues.Num(), Allow);
			return GameTestHandlers::StepSucceeded;
		}
		TArray<FString> Parts;
		for (int32 Index = 0; Index < FMath::Min(Issues.Num(), 3); ++Index)
		{
			Parts.Add(Issues[Index].Message);
		}
		InContext.Message = FString::Printf(TEXT("界面规范有 %d 处问题：%s%s"), Issues.Num(), *FString::Join(Parts, TEXT("；")), Issues.Num() > 3 ? TEXT("……（全部在 payload.issues）") : TEXT(""));
		return GameTestHandlers::StepFailed;
	}
}

namespace GameTestBuiltin
{
	void RegisterActionsUiLint()
	{
		GameTestActions::Register({ TEXT("ui.lint"), TEXT("rules,ignore,allow"), false, false,
			TEXT("界面规范检查：查屏上看得见的文字、按钮、图片（给 target 只查那个界面）。规则 overflow（文字溢出 / 被截断）、lockey（显示的是没翻译的本地化键）、offscreen（超出视口）、occluded（可点的控件被挡住）、overlap（两个可点的控件叠在一起）默认都查，empty（空文本）要在 rules 里写才查；ignore 是要跳过的控件名 / 路径 / 界面类名里的字；问题数超过 allow（默认 0）就失败。payload.issues 列出前 20 条（规则、界面、控件、说明、矩形），更多写进文件"),
			&GameTestUiLintHandlerImpl::HandleUiLint });
	}
}
