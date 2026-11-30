// Copyright Epic Games, Inc. All Rights Reserved.

// 运行配置 uiLint（2.13.0）：run 里每个界面第一次出现时查一次界面规范，结果记进报告的 uiLint，不让 run 失败。

#include "Observe/Checks/Lint/GameTestUiLint.h"

#include "Core/Flow/GameTestFlow.h"
#include "Core/GameTestJson.h"
#include "Core/GameTestRunner.h"
#include "Core/GameTestTypes.h"
#include "Core/GameTestWorld.h"
#include "Core/Run/GameTestRunObserver.h"
#include "Observe/GameTestSnapshot.h"
#include "Observe/GameTestWidgetNode.h"
#include "Shot/GameTestShot.h"

#include "Components/Widget.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace GameTestUiLintAutoImpl
{
	/** 隔多久看一次屏上有没有新界面：采控件树不便宜，不每帧做。 */
	constexpr double GUiLintAutoEverySeconds = 0.5;
	/** 最多记这么多条；报告里列前 20 条，全部写进文件。 */
	constexpr int32 GUiLintAutoMaxIssues = 200;
	constexpr int32 GUiLintAutoInline = 20;

	TArray<FString> Strings(const FJsonObject& InObject, const TCHAR* InField)
	{
		TArray<FString> Out;
		const TArray<TSharedPtr<FJsonValue>>* List = GameTestJson::TryGetArray(InObject, InField);
		if (List != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Item : *List)
			{
				FString Text;
				if (Item.IsValid() && Item->TryGetString(Text) && !Text.IsEmpty())
				{
					Out.Add(Text);
				}
			}
		}
		return Out;
	}

	class FUiLintAutoObserver final : public IGameTestRunObserver
	{
	public:
		virtual FName GetKey() const override { return TEXT("uiLintAuto"); }

		virtual void OnRunBegin(const FGameTestRunRequest& InRequest, const FGameTestRunner& InRunner) override
		{
			bOn = InRequest.UiLint.IsValid();
			Rules = bOn ? Strings(*InRequest.UiLint, TEXT("rules")) : TArray<FString>();
			Ignore = bOn ? Strings(*InRequest.UiLint, TEXT("ignore")) : TArray<FString>();
			OutputDir = InRequest.OutputDir;
			Seen.Reset();
			Issues.Reset();
			NextAt = 0.0;
			Error.Reset();
		}

		virtual void OnFrame(const FGameTestRunner& InRunner, double InNowSeconds) override
		{
			const FGameTestFlow* Flow = InRunner.GetFlow();
			if (!bOn || InNowSeconds < NextAt || (Flow != nullptr && Flow->IsPaused()))
			{
				return;
			}
			NextAt = InNowSeconds + GUiLintAutoEverySeconds;
			UWorld* World = GameTestWorld::FindGameWorld();
			if (World == nullptr)
			{
				return;
			}
			TArray<TSharedPtr<FGameTestWidgetNode>> Screens;
			GameTestSnapshot::CaptureScreens(World, Screens, /*bInLight=*/true);
			for (const TSharedPtr<FGameTestWidgetNode>& Screen : Screens)
			{
				UWidget* Widget = Screen.IsValid() ? Screen->Widget.Get() : nullptr;
				if (Widget == nullptr || Seen.Contains(Screen->ClassName) || !GameTestUiLint::IsShown(*Widget))
				{
					continue;
				}
				Seen.Add(Screen->ClassName);
				TArray<FGameTestLintIssue> Found;
				TArray<FString> RuleNames;
				int32 Checked = 0;
				if (!GameTestUiLint::Run({ Screen }, Rules, Ignore, Found, RuleNames, Checked, Error))
				{
					bOn = false;
					return;
				}
				for (const FGameTestLintIssue& Issue : Found)
				{
					if (Issues.Num() < GUiLintAutoMaxIssues)
					{
						Issues.Add(Issue);
					}
				}
			}
		}

		virtual void OnRunEnd(FGameTestReport& InOutReport) override
		{
			if (Seen.Num() == 0 && Error.IsEmpty())
			{
				return;
			}
			const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
			Json->SetNumberField(TEXT("screens"), Seen.Num());
			Json->SetNumberField(TEXT("total"), Issues.Num());
			if (!Error.IsEmpty())
			{
				Json->SetStringField(TEXT("error"), Error);
			}
			TArray<TSharedPtr<FJsonValue>> All;
			TArray<TSharedPtr<FJsonValue>> Inline;
			for (const FGameTestLintIssue& Issue : Issues)
			{
				const TSharedRef<FJsonObject> One = GameTestUiLint::IssueToJson(Issue);
				All.Add(MakeShared<FJsonValueObject>(One));
				if (Inline.Num() < GUiLintAutoInline)
				{
					Inline.Add(MakeShared<FJsonValueObject>(One));
				}
			}
			if (Inline.Num() > 0)
			{
				Json->SetArrayField(TEXT("issues"), Inline);
			}
			if (All.Num() > Inline.Num() && !OutputDir.IsEmpty())
			{
				const FString Path = FPaths::Combine(OutputDir, TEXT("ui-lint.json"));
				if (FFileHelper::SaveStringToFile(GameTestJson::ToCompactString(All), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
				{
					Json->SetStringField(TEXT("file"), GameTestShot::ToProjectRelative(Path));
				}
			}
			InOutReport.UiLint = Json;
			bOn = false;
		}

	private:
		bool bOn = false;
		TArray<FString> Rules;
		TArray<FString> Ignore;
		FString OutputDir;
		TSet<FString> Seen;
		TArray<FGameTestLintIssue> Issues;
		double NextAt = 0.0;
		FString Error;
	};
}

namespace GameTestBuiltin
{
	void RegisterObserverUiLintAuto()
	{
		FGameTestRunObservers::Get().Register(MakeShared<GameTestUiLintAutoImpl::FUiLintAutoObserver>());
	}
}
