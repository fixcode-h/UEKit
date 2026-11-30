// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "Blueprint/UserWidget.h"
#include "GameTestSelfTestScreen.generated.h"

class UBorder;
class UButton;
class UPanelWidget;
class UCheckBox;
class UEditableTextBox;
class UTextBlock;
class UVerticalBox;

/**
 * GameTest 自测界面（设计稿 P5，2.13.0）：插件自带的自测场景（`SelfTest/*.json`）的靶子，
 * 纯 C++ 搭控件树，不要 WBP、不要资产，`widget.add class=/Script/GameTestTests.GameTestSelfTestScreen` 直接生成。
 * 云端编不了 UE、跑不了真实 UMG，GameTest 自己的点击、等待、按键、乱点每版靠它在用户本机回归一遍。
 *
 * 控件（名字就是场景里写的 part）：
 * - `Btn_Add` 加一 → `Txt_Count` 计数；`Chk_Option` 复选 → `Txt_Option` 开 / 关；
 * - `Input_Name` + `Btn_Submit` → `Txt_Echo`；`Btn_Delayed` → 1 秒后 `Txt_Delayed` 出现；
 * - `Btn_OpenPopup` → `Popup`（`Btn_PopupOk` 或 Esc 关掉）；
 * - 乱点靶子：`Btn_Broken`（坏按钮，打一条 Error 日志）、`Btn_Danger`（删除存档，默认黑名单不该点，点了也打 Error）、
 *   `Btn_StuckPopup` → `StuckPopup`（Esc 关不掉，只有一个什么也不做的按钮，乱点该报「返回键退不出」）。
 *
 * 整块铺满视口、背景挡住下面的游戏界面：乱点不写 in 时也只点得到这里。Esc 一律自己接住（不交给编辑器，PIE 里 Esc 默认是停止）。
 */
UCLASS()
class GAMETESTTESTS_API UGameTestSelfTestScreen : public UUserWidget
{
	GENERATED_BODY()

public:
	/** 回到刚打开的样子（计数清零、关弹窗、清输入）：每份自测场景开头调一次，上一份留下的状态不影响下一份。 */
	UFUNCTION(BlueprintCallable, Category = "GameTest|SelfTest")
	void ResetScreen();

	/** 计数现在是几（断言用 obj.call 读，也可以读 Txt_Count 的文字）。 */
	UFUNCTION(BlueprintCallable, Category = "GameTest|SelfTest")
	int32 GetCount() const;

protected:
	//~ Begin UUserWidget interface
	virtual TSharedRef<SWidget> RebuildWidget() override;
	virtual void NativeConstruct() override;
	virtual void NativeTick(const FGeometry& InGeometry, float InDeltaTime) override;
	virtual FReply NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;
	//~ End UUserWidget interface

private:
	UFUNCTION()
	void HandleAdd();

	UFUNCTION()
	void HandleOption(bool bInChecked);

	UFUNCTION()
	void HandleSubmit();

	UFUNCTION()
	void HandleDelayed();

	UFUNCTION()
	void HandleOpenPopup();

	UFUNCTION()
	void HandlePopupOk();

	UFUNCTION()
	void HandleBroken();

	UFUNCTION()
	void HandleDanger();

	UFUNCTION()
	void HandleOpenStuck();

	UFUNCTION()
	void HandleStuckNoop();

	/** 一行横排的按钮 / 文字。 */
	UPanelWidget* AddRow(UVerticalBox* InParent, const TCHAR* InName);

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> CountText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> OptionText;

	UPROPERTY(Transient)
	TObjectPtr<UCheckBox> OptionCheck;

	UPROPERTY(Transient)
	TObjectPtr<UEditableTextBox> NameInput;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> EchoText;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> DelayedText;

	UPROPERTY(Transient)
	TObjectPtr<UBorder> Popup;

	UPROPERTY(Transient)
	TObjectPtr<UBorder> StuckPopup;

	int32 Count = 0;

	/** Btn_Delayed 点了以后还要等多久显示 Txt_Delayed（秒，<0 = 没在等）。 */
	float DelayedLeft = -1.f;
};
