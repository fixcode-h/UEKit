// Copyright Epic Games, Inc. All Rights Reserved.

#include "SelfTest/GameTestSelfTestScreen.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/CheckBox.h"
#include "Components/EditableTextBox.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "InputCoreTypes.h"

DEFINE_LOG_CATEGORY_STATIC(LogGameTestSelfTest, Log, All);

namespace
{
	/** Btn_Delayed 点下去以后 Txt_Delayed 过多久出现（秒）：自测「等对象出现」要有一段真的在等。 */
	constexpr float GSelfTestDelaySeconds = 1.f;

	UTextBlock* MakeSelfTestText(UWidgetTree& InTree, const TCHAR* InName, const TCHAR* InText)
	{
		UTextBlock* Text = InTree.ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), InName);
		Text->SetText(FText::FromString(InText));
		return Text;
	}

	/** 按钮里放一行文字（文字控件名 = 按钮名 + _Label，乱点和黑名单按这行文字认）。 */
	UButton* MakeSelfTestButton(UWidgetTree& InTree, UPanelWidget& InRow, const TCHAR* InName, const TCHAR* InLabel)
	{
		UButton* Button = InTree.ConstructWidget<UButton>(UButton::StaticClass(), InName);
		Button->AddChild(MakeSelfTestText(InTree, *FString::Printf(TEXT("%s_Label"), InName), InLabel));
		if (UHorizontalBoxSlot* ChildSlot = Cast<UHorizontalBoxSlot>(InRow.AddChild(Button)))
		{
			ChildSlot->SetPadding(FMargin(0.f, 0.f, 8.f, 0.f));
			ChildSlot->SetVerticalAlignment(VAlign_Center);
		}
		return Button;
	}

	/** 盖在内容上的弹窗：铺满视口的半透明底（挡住下面的按钮，和真游戏的模态弹窗一样），中间一块实心框，默认收起。 */
	UBorder* MakeSelfTestPopup(UWidgetTree& InTree, UOverlay& InRoot, const TCHAR* InName, UVerticalBox*& OutBody)
	{
		UBorder* Popup = InTree.ConstructWidget<UBorder>(UBorder::StaticClass(), InName);
		Popup->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.55f));
		Popup->SetHorizontalAlignment(HAlign_Center);
		Popup->SetVerticalAlignment(VAlign_Center);
		Popup->SetVisibility(ESlateVisibility::Collapsed);
		if (UOverlaySlot* ChildSlot = InRoot.AddChildToOverlay(Popup))
		{
			ChildSlot->SetHorizontalAlignment(HAlign_Fill);
			ChildSlot->SetVerticalAlignment(VAlign_Fill);
		}
		UBorder* Box = InTree.ConstructWidget<UBorder>(UBorder::StaticClass(), *FString::Printf(TEXT("%s_Box"), InName));
		Box->SetBrushColor(FLinearColor(0.12f, 0.14f, 0.2f, 1.f));
		Box->SetPadding(FMargin(24.f));
		Popup->AddChild(Box);
		OutBody = InTree.ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), *FString::Printf(TEXT("%s_Body"), InName));
		Box->AddChild(OutBody);
		return Popup;
	}
}

UPanelWidget* UGameTestSelfTestScreen::AddRow(UVerticalBox* InParent, const TCHAR* InName)
{
	UHorizontalBox* Row = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), InName);
	if (UVerticalBoxSlot* ChildSlot = InParent->AddChildToVerticalBox(Row))
	{
		ChildSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 10.f));
	}
	return Row;
}

TSharedRef<SWidget> UGameTestSelfTestScreen::RebuildWidget()
{
	if (WidgetTree != nullptr && WidgetTree->RootWidget == nullptr)
	{
		UOverlay* Root = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("SelfTestRoot"));
		WidgetTree->RootWidget = Root;

		// 铺满视口的实心底：挡住下面的游戏界面，乱点不写 in 时也只点得到自测界面
		UBorder* Back = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("Backdrop"));
		Back->SetBrushColor(FLinearColor(0.05f, 0.06f, 0.08f, 0.96f));
		Back->SetPadding(FMargin(40.f));
		if (UOverlaySlot* ChildSlot = Root->AddChildToOverlay(Back))
		{
			ChildSlot->SetHorizontalAlignment(HAlign_Fill);
			ChildSlot->SetVerticalAlignment(VAlign_Fill);
		}
		UVerticalBox* Body = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("Body"));
		Back->AddChild(Body);

		Body->AddChild(MakeSelfTestText(*WidgetTree, TEXT("Txt_Title"), TEXT("GameTest 自测")));

		UPanelWidget* CountRow = AddRow(Body, TEXT("Row_Count"));
		MakeSelfTestButton(*WidgetTree, *CountRow, TEXT("Btn_Add"), TEXT("加一"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandleAdd);
		CountText = MakeSelfTestText(*WidgetTree, TEXT("Txt_Count"), TEXT("0"));
		CountRow->AddChild(CountText);

		UPanelWidget* OptionRow = AddRow(Body, TEXT("Row_Option"));
		OptionCheck = WidgetTree->ConstructWidget<UCheckBox>(UCheckBox::StaticClass(), TEXT("Chk_Option"));
		OptionCheck->OnCheckStateChanged.AddDynamic(this, &UGameTestSelfTestScreen::HandleOption);
		OptionRow->AddChild(OptionCheck);
		OptionText = MakeSelfTestText(*WidgetTree, TEXT("Txt_Option"), TEXT("关"));
		OptionRow->AddChild(OptionText);

		UPanelWidget* NameRow = AddRow(Body, TEXT("Row_Name"));
		NameInput = WidgetTree->ConstructWidget<UEditableTextBox>(UEditableTextBox::StaticClass(), TEXT("Input_Name"));
		NameInput->SetHintText(FText::FromString(TEXT("名字")));
		NameRow->AddChild(NameInput);
		MakeSelfTestButton(*WidgetTree, *NameRow, TEXT("Btn_Submit"), TEXT("提交"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandleSubmit);
		EchoText = MakeSelfTestText(*WidgetTree, TEXT("Txt_Echo"), TEXT(""));
		NameRow->AddChild(EchoText);

		UPanelWidget* DelayRow = AddRow(Body, TEXT("Row_Delayed"));
		MakeSelfTestButton(*WidgetTree, *DelayRow, TEXT("Btn_Delayed"), TEXT("过一秒出现"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandleDelayed);
		DelayedText = MakeSelfTestText(*WidgetTree, TEXT("Txt_Delayed"), TEXT("出来了"));
		DelayedText->SetVisibility(ESlateVisibility::Collapsed);
		DelayRow->AddChild(DelayedText);

		UPanelWidget* PopupRow = AddRow(Body, TEXT("Row_Popup"));
		MakeSelfTestButton(*WidgetTree, *PopupRow, TEXT("Btn_OpenPopup"), TEXT("打开弹窗"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandleOpenPopup);

		UPanelWidget* ExploreRow = AddRow(Body, TEXT("Row_Explore"));
		MakeSelfTestButton(*WidgetTree, *ExploreRow, TEXT("Btn_Broken"), TEXT("坏按钮"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandleBroken);
		MakeSelfTestButton(*WidgetTree, *ExploreRow, TEXT("Btn_Danger"), TEXT("删除存档"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandleDanger);
		MakeSelfTestButton(*WidgetTree, *ExploreRow, TEXT("Btn_StuckPopup"), TEXT("关不掉的弹窗"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandleOpenStuck);

		UVerticalBox* PopupBody = nullptr;
		Popup = MakeSelfTestPopup(*WidgetTree, *Root, TEXT("Popup"), PopupBody);
		PopupBody->AddChild(MakeSelfTestText(*WidgetTree, TEXT("Txt_PopupTitle"), TEXT("这是弹窗（确定或 Esc 关掉）")));
		UPanelWidget* PopupRowOk = AddRow(PopupBody, TEXT("Row_PopupOk"));
		MakeSelfTestButton(*WidgetTree, *PopupRowOk, TEXT("Btn_PopupOk"), TEXT("确定"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandlePopupOk);

		UVerticalBox* StuckBody = nullptr;
		StuckPopup = MakeSelfTestPopup(*WidgetTree, *Root, TEXT("StuckPopup"), StuckBody);
		StuckBody->AddChild(MakeSelfTestText(*WidgetTree, TEXT("Txt_StuckTitle"), TEXT("这个弹窗关不掉（乱点该报返回键退不出）")));
		UPanelWidget* StuckRow = AddRow(StuckBody, TEXT("Row_Stuck"));
		MakeSelfTestButton(*WidgetTree, *StuckRow, TEXT("Btn_StuckNoop"), TEXT("什么也不做"))->OnClicked.AddDynamic(this, &UGameTestSelfTestScreen::HandleStuckNoop);
	}
	return Super::RebuildWidget();
}

void UGameTestSelfTestScreen::NativeConstruct()
{
	Super::NativeConstruct();
	// 要接住 Esc：界面得能拿键盘焦点（PIE 里 Esc 没人接就是停止 PIE）
	SetIsFocusable(true);
}

void UGameTestSelfTestScreen::NativeTick(const FGeometry& InGeometry, float InDeltaTime)
{
	Super::NativeTick(InGeometry, InDeltaTime);
	// 焦点不在这个界面（刚加进视口、被游戏视口拿走）时拿回来，Esc 才落到这里；输入框有焦点时不抢
	if (!HasAnyUserFocus() && !HasFocusedDescendants())
	{
		SetKeyboardFocus();
	}
	if (DelayedLeft >= 0.f)
	{
		DelayedLeft -= InDeltaTime;
		if (DelayedLeft < 0.f && DelayedText != nullptr)
		{
			DelayedText->SetVisibility(ESlateVisibility::Visible);
		}
	}
}

FReply UGameTestSelfTestScreen::NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() != EKeys::Escape)
	{
		return Super::NativeOnKeyDown(InGeometry, InKeyEvent);
	}
	// 关不掉的弹窗故意不关：它就是给乱点测「返回键退不出」的
	if (StuckPopup != nullptr && StuckPopup->IsVisible())
	{
		return FReply::Handled();
	}
	if (Popup != nullptr && Popup->IsVisible())
	{
		Popup->SetVisibility(ESlateVisibility::Collapsed);
	}
	return FReply::Handled();
}

void UGameTestSelfTestScreen::ResetScreen()
{
	Count = 0;
	DelayedLeft = -1.f;
	if (CountText != nullptr)
	{
		CountText->SetText(FText::FromString(TEXT("0")));
	}
	if (OptionCheck != nullptr)
	{
		OptionCheck->SetIsChecked(false);
	}
	if (OptionText != nullptr)
	{
		OptionText->SetText(FText::FromString(TEXT("关")));
	}
	if (NameInput != nullptr)
	{
		NameInput->SetText(FText::GetEmpty());
	}
	if (EchoText != nullptr)
	{
		EchoText->SetText(FText::GetEmpty());
	}
	if (DelayedText != nullptr)
	{
		DelayedText->SetVisibility(ESlateVisibility::Collapsed);
	}
	if (Popup != nullptr)
	{
		Popup->SetVisibility(ESlateVisibility::Collapsed);
	}
	if (StuckPopup != nullptr)
	{
		StuckPopup->SetVisibility(ESlateVisibility::Collapsed);
	}
}

int32 UGameTestSelfTestScreen::GetCount() const
{
	return Count;
}

void UGameTestSelfTestScreen::HandleAdd()
{
	++Count;
	if (CountText != nullptr)
	{
		CountText->SetText(FText::AsNumber(Count));
	}
}

void UGameTestSelfTestScreen::HandleOption(bool bInChecked)
{
	if (OptionText != nullptr)
	{
		OptionText->SetText(FText::FromString(bInChecked ? TEXT("开") : TEXT("关")));
	}
}

void UGameTestSelfTestScreen::HandleSubmit()
{
	if (EchoText != nullptr && NameInput != nullptr)
	{
		EchoText->SetText(FText::FromString(FString::Printf(TEXT("你好，%s"), *NameInput->GetText().ToString())));
	}
}

void UGameTestSelfTestScreen::HandleDelayed()
{
	DelayedLeft = GSelfTestDelaySeconds;
	if (DelayedText != nullptr)
	{
		DelayedText->SetVisibility(ESlateVisibility::Collapsed);
	}
}

void UGameTestSelfTestScreen::HandleOpenPopup()
{
	if (Popup != nullptr)
	{
		Popup->SetVisibility(ESlateVisibility::Visible);
	}
}

void UGameTestSelfTestScreen::HandlePopupOk()
{
	if (Popup != nullptr)
	{
		Popup->SetVisibility(ESlateVisibility::Collapsed);
	}
}

void UGameTestSelfTestScreen::HandleBroken()
{
	// 故意的错误日志：乱点自测靠它验「点了之后出错能被发现」
	UE_LOG(LogGameTestSelfTest, Error, TEXT("自测：坏按钮被点了（故意打的错误日志，乱点该发现它）"));
}

void UGameTestSelfTestScreen::HandleDanger()
{
	// 默认黑名单里有「删除」：乱点点到这里说明黑名单没生效，打错误日志让自测失败
	UE_LOG(LogGameTestSelfTest, Error, TEXT("自测：删除存档被点了（默认黑名单没生效）"));
}

void UGameTestSelfTestScreen::HandleOpenStuck()
{
	if (StuckPopup != nullptr)
	{
		StuckPopup->SetVisibility(ESlateVisibility::Visible);
	}
}

void UGameTestSelfTestScreen::HandleStuckNoop()
{
}
