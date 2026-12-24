#include "AgentPanelCommandlet.h"
#include "AgentPanelBridge.h"
#include "AgentPanelEditorShared.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Containers/Ticker.h"
#include "Async/TaskGraphInterfaces.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Parse.h"
#include "UObject/Package.h"

/** 闲置退出前把没保存的包另存一份，结果写进日志：进程一没，内存里的改动就全没了，后台编辑器又没有自动保存 */
static void RescueBeforeIdleExit()
{
	FString Dir;
	TArray<TPair<FString, FString>> Files;
	FString Error;
	const bool bOk = AgentPanelEd::RescueDirty(TArray<FString>(), Dir, Files, Error);
	for (const TPair<FString, FString>& F : Files)
	{
		UE_LOG(LogTemp, Warning, TEXT("AgentPanel: 没保存的 %s 另存到 %s"), *F.Key, *F.Value);
	}
	if (!bOk)
	{
		UE_LOG(LogTemp, Error, TEXT("AgentPanel: 退出前%s"), *Error);
	}
}

UAgentPanelCommandlet::UAgentPanelCommandlet()
{
	IsClient = false;
	IsEditor = true;
	IsServer = false;
	LogToConsole = true;
}

int32 UAgentPanelCommandlet::Main(const FString& Params)
{
	// commandlet 在引擎初始化完之前就跑，运行时模块等的 OnPostEngineInit 不会来，这里自己起服务
	int32 IdleMinutes = 10;
	FParse::Value(*Params, TEXT("AgentPanelIdle="), IdleMinutes);
	if (IdleMinutes <= 0)
	{
		IdleMinutes = 10;
	}

	// 先把资源注册表扫完：按名字前缀搜资源、按类列资源都靠它
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	Registry.SearchAllAssets(true);

	FAgentPanelBridge& Bridge = FAgentPanelBridge::Get();
	if (!Bridge.Start(TEXT("background")))
	{
		UE_LOG(LogTemp, Error, TEXT("AgentPanel: 后台编辑器的桥接服务没起来（端口 30110-30199 都被占了？）"));
		return 1;
	}
	UE_LOG(LogTemp, Display, TEXT("AgentPanel: 后台编辑器已就绪，闲置 %d 分钟后退出"), IdleMinutes);

	const double IdleSeconds = IdleMinutes * 60.0;
	const double Started = FPlatformTime::Seconds();
	double Last = Started;
	// 闲置到点时还有没保存的包：从这个时刻起再等一轮，给面板和用户存盘的机会；0 表示还没到过点
	double ExtendedAt = 0;
	while (!IsEngineExitRequested())
	{
		const double Now = FPlatformTime::Seconds();
		// HTTP 服务挂在核心 Ticker 上，请求的处理排在游戏线程：两样都要自己泵
		FTSTicker::GetCoreTicker().Tick(static_cast<float>(Now - Last));
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		Last = Now;

		const double Since = FMath::Max(Bridge.LastRequestTime(), Started);
		if (Since > ExtendedAt)
		{
			// 等的这一轮里又有请求进来：重新算闲置
			ExtendedAt = 0;
		}
		if (Now - FMath::Max(Since, ExtendedAt) > IdleSeconds)
		{
			const TSet<UPackage*> Unsaved = AgentPanelEd::DirtyNow();
			if (Unsaved.Num() > 0 && ExtendedAt <= 0)
			{
				ExtendedAt = Now;
				TArray<FString> Names;
				for (const UPackage* Pkg : Unsaved)
				{
					if (Names.Num() >= 20)
					{
						break;
					}
					Names.Add(Pkg->GetName());
				}
				UE_LOG(LogTemp, Warning, TEXT("AgentPanel: 闲置 %d 分钟，但有 %d 个包改了没保存，再等一轮：%s"), IdleMinutes, Unsaved.Num(), *FString::Join(Names, TEXT("、")));
			}
			else
			{
				if (Unsaved.Num() > 0)
				{
					RescueBeforeIdleExit();
				}
				UE_LOG(LogTemp, Display, TEXT("AgentPanel: 闲置 %d 分钟，后台编辑器退出"), IdleMinutes);
				break;
			}
		}
		FPlatformProcess::Sleep(0.02f);
	}
	Bridge.Stop();
	return 0;
}
