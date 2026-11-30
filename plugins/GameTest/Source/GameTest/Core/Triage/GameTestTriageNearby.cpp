// Copyright Epic Games, Inc. All Rights Reserved.

#include "Core/Triage/GameTestTriageNearby.h"

#include "Core/GameTestJson.h"
#include "Core/GameTestTypes.h"
#include "Core/GameTestWorld.h"
#include "Core/Run/GameTestRunObserver.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Core/Triage/GameTestLocateCandidates.h"
#include "Observe/GameTestHitTest.h"
#include "Observe/GameTestSnapshot.h"
#include "Shot/GameTestShot.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/PanelWidget.h"
#include "Components/TextBlock.h"
#include "Components/Widget.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/UObjectIterator.h"

namespace GameTestTriageNearbyImpl
{
	FString VisibilityName(const UWidget& InWidget)
	{
		return StaticEnum<ESlateVisibility>()->GetNameStringByValue(static_cast<int64>(InWidget.GetVisibility()));
	}

	TSharedRef<FJsonObject> Describe(UWidget& InWidget, const UWidget* InSubject)
	{
		const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("name"), InWidget.GetName());
		Item->SetStringField(TEXT("class"), GameTestSnapshot::FriendlyClassName(InWidget.GetClass()));
		Item->SetStringField(TEXT("visibility"), VisibilityName(InWidget));
		if (!InWidget.GetIsEnabled())
		{
			Item->SetBoolField(TEXT("disabled"), true);
		}
		if (const UTextBlock* Text = Cast<UTextBlock>(&InWidget))
		{
			const FString Value = Text->GetText().ToString();
			if (!Value.IsEmpty())
			{
				Item->SetStringField(TEXT("text"), Value.Left(80));
			}
		}
		if (&InWidget == InSubject)
		{
			Item->SetBoolField(TEXT("self"), true);
		}
		return Item;
	}

	/** 这一步用到的控件：解析到了就用它（payload.ref.path）；没解析到就找屏上要求的那个界面。 */
	UWidget* FindSubject(const FGameTestStepRecord& InRecord, const FGameTestStepFailure& InFailure, UWorld* InWorld)
	{
		if (InRecord.Payload.IsValid())
		{
			if (const TSharedPtr<FJsonObject> Ref = GameTestJson::TryGetObject(*InRecord.Payload, TEXT("ref")))
			{
				FString Path;
				if (GameTestJson::TryGetString(*Ref, TEXT("path"), Path) && !Path.IsEmpty())
				{
					if (UWidget* Widget = FindObject<UWidget>(nullptr, *Path))
					{
						return Widget;
					}
				}
			}
		}
		FGameTestLocateWant Want;
		if (!GameTestLocateCandidates::ReadWant(InRecord, InFailure.Flow, Want) || Want.Class.IsEmpty())
		{
			return nullptr;
		}
		for (TObjectIterator<UUserWidget> It; It; ++It)
		{
			UUserWidget* Screen = *It;
			if (IsValid(Screen) && !Screen->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject) && Screen->GetWorld() == InWorld
				&& Screen->GetCachedWidget().IsValid() && GameTestSnapshot::FriendlyClassName(Screen->GetClass()).Equals(Want.Class, ESearchCase::IgnoreCase))
			{
				return Screen;
			}
		}
		return nullptr;
	}
}

TSharedPtr<FJsonObject> GameTestTriageNearby::Capture(const FGameTestStepRecord& InRecord, const FGameTestStepFailure& InFailure)
{
	using namespace GameTestTriageNearbyImpl;
	UWorld* World = InFailure.Flow != nullptr && InFailure.Flow->World != nullptr ? InFailure.Flow->World : GameTestWorld::FindGameWorld();
	if (World == nullptr || !IsValid(World) || World->bIsTearingDown || InFailure.StepDir.IsEmpty())
	{
		return nullptr;
	}
	UWidget* Subject = FindSubject(InRecord, InFailure, World);
	if (Subject == nullptr)
	{
		return nullptr;
	}

	// 界面本身：列它里面有名字的控件；普通控件：列它的兄弟（同一个父面板里的）
	TArray<TSharedPtr<FJsonValue>> Items;
	UUserWidget* AsScreen = Cast<UUserWidget>(Subject);
	if (AsScreen != nullptr && AsScreen->WidgetTree != nullptr)
	{
		AsScreen->WidgetTree->ForEachWidget([&Items, Subject](UWidget* InWidget)
		{
			if (InWidget != nullptr && Items.Num() < MaxItems)
			{
				Items.Add(MakeShared<FJsonValueObject>(Describe(*InWidget, Subject)));
			}
		});
	}
	else if (UPanelWidget* Parent = Subject->GetParent())
	{
		for (UWidget* Child : Parent->GetAllChildren())
		{
			if (Child != nullptr && Items.Num() < MaxItems)
			{
				Items.Add(MakeShared<FJsonValueObject>(Describe(*Child, Subject)));
			}
		}
	}

	const TSharedPtr<FJsonObject> Summary = MakeShared<FJsonObject>();
	Summary->SetStringField(TEXT("subject"), FString::Printf(TEXT("%s（%s）"), *Subject->GetName(), *GameTestSnapshot::FriendlyClassName(Subject->GetClass())));
	Summary->SetNumberField(TEXT("count"), Items.Num());
	if (!Subject->GetIsEnabled())
	{
		Summary->SetBoolField(TEXT("disabled"), true);
	}
	if (!Subject->IsVisible())
	{
		Summary->SetStringField(TEXT("hidden"), VisibilityName(*Subject));
	}
	else
	{
		// 「在，但被挡住」：中心点命中测试命中的不是它（和真实鼠标同一套 hittest）
		GameTestHitTest::FResult Hit;
		FString Error;
		if (GameTestHitTest::Probe(*Subject, FVector2D(0.5, 0.5), Hit, Error) && !Hit.bTargetHit && !Hit.TopDescription.IsEmpty())
		{
			Summary->SetStringField(TEXT("covered"), Hit.TopDescription.Left(200));
		}
	}

	const TSharedPtr<FJsonObject> File = MakeShared<FJsonObject>(*Summary);
	File->SetArrayField(TEXT("items"), Items);
	const FString Path = FPaths::Combine(InFailure.StepDir, TEXT("nearby.json"));
	if (FFileHelper::SaveStringToFile(GameTestJson::ToPrettyString(File), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		Summary->SetStringField(TEXT("file"), GameTestShot::ToProjectRelative(Path));
	}
	return Summary;
}
