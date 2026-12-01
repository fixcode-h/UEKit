// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "GameTestEventListener.generated.h"

/**
 * events.watch（2.10.0）绑到项目委托上的接收者：一个委托一个。
 * OnFired 不带参数：动态多播委托按函数名 ProcessEvent，参数块按委托的签名排好，
 * 所以任何签名的委托都能绑，不用为每种签名生成一个函数。
 * 2.15.0 起重写 ProcessEvent：按委托的签名函数（Signature）把参数块读出来，随事件记进 data（委托带参数，X4）。
 * 由 GameTestEventWatch 用强引用持有（碰杯测试里弱引用回调被 GC 收掉，事件就丢了）。
 */
UCLASS(Transient)
class GAMETEST_API UGameTestEventListener : public UObject
{
	GENERATED_BODY()

public:
	/** 记到哪个监听、叫什么名字（events 里的名字）。 */
	FString WatchName;
	FString EventName;
	/** 委托的签名函数（FMulticastDelegateProperty::SignatureFunction）：按它读参数。 */
	TWeakObjectPtr<UFunction> Signature;

	UFUNCTION()
	void OnFired();

	virtual void ProcessEvent(UFunction* InFunction, void* InParms) override;
};
