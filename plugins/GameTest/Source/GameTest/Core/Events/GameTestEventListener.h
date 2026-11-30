// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "GameTestEventListener.generated.h"

/**
 * events.watch（2.10.0）绑到项目委托上的接收者：一个委托一个。
 * OnFired 不带参数：动态多播委托按函数名 ProcessEvent，参数块按接收函数的大小拷贝（0 字节），
 * 所以任何签名的委托都能绑，不用为每种签名生成一个函数；我们只关心「什么时候触发了」，不读参数。
 * 由 GameTestEventWatch 用强引用持有（这次碰杯测试的弱引用回调被 GC 收掉，事件就丢了）。
 */
UCLASS(Transient)
class GAMETEST_API UGameTestEventListener : public UObject
{
	GENERATED_BODY()

public:
	/** 记到哪个监听、叫什么名字（events 里的名字）。 */
	FString WatchName;
	FString EventName;

	UFUNCTION()
	void OnFired();
};
