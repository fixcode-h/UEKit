// PIE 开关和 Live Coding 触发（2.29.0 从 AgentPanelBridgeEditor.cpp 拆出来）。
// Live Coding 的跟踪（开始、结束、日志）在 UELinkStreamLiveCoding.cpp，结果用 livecoding.status 查（UELinkStreamOps.cpp）。
#include "AgentPanelBridge.h"
#include "AgentPanelBridgeUtil.h"
#include "AgentPanelEditorShared.h"
#include "UELinkStream.h"

#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "Engine/Blueprint.h"
#include "Engine/LevelScriptBlueprint.h"
#include "Settings/LevelEditorPlaySettings.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "UELinkCompat.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

// 不用匿名命名空间：单体编译时和别的文件的同名小函数会撞
namespace UELinkPlay
{
	/**
	 * 改过没编的蓝图先编一遍。引擎启动 PIE 时自己也会编（或弹框问要不要编，看编辑器设置），
	 * 但那是下一帧的事：编出错来当场弹框，游戏线程停住，后面的请求全超时。所以抢在前面编，有错就能马上告诉调用方
	 */
	void CompileDirtyBlueprints()
	{
		// 先收齐再编：编译会新建对象，不能边遍历边编
		TArray<TWeakObjectPtr<UBlueprint>> Dirty;
		for (TObjectIterator<UBlueprint> It; It; ++It)
		{
			// 状态不明的（没编译过就加载的，如已烘焙的蓝图）引擎启动 PIE 时也不编，不去碰
			if (IsValid(*It) && It->Status == BS_Dirty)
			{
				Dirty.Add(*It);
			}
		}
		for (const TWeakObjectPtr<UBlueprint>& Weak : Dirty)
		{
			// 编前面的蓝图时可能把依赖它的一起编了
			UBlueprint* BP = Weak.Get();
			if (BP && BP->Status == BS_Dirty)
			{
				CompileQuiet(BP);
			}
		}
	}

	/**
	 * 启动 PIE 时会让引擎弹「有蓝图编不过，是否继续」的蓝图：条件和引擎的一样（用户点过「是」的不再问）。
	 * 关卡蓝图不看那个标记：引擎每次启动 PIE 都重编它，一编标记又打开了，还是会弹
	 */
	TArray<UBlueprint*> BlueprintsThatPrompt()
	{
		TArray<UBlueprint*> Out;
		for (TObjectIterator<UBlueprint> It; It; ++It)
		{
			if (IsValid(*It) && It->Status == BS_Error && (It->bDisplayCompilePIEWarning || It->IsA<ULevelScriptBlueprint>()))
			{
				Out.Add(*It);
			}
		}
		return Out;
	}

	/**
	 * 编不过也照样启动：和人在引擎的框里点「是」一样，把「还要不要提醒」关掉（下次编译又会打开）。
	 * 框是下一帧才弹的，在这里压住对话框没有用；压住后默认答案也可能是「否」，PIE 就悄悄不启动了
	 */
	void DontPrompt(UBlueprint* BP)
	{
		BP->bDisplayCompilePIEWarning = false;
		if (!BP->IsA<ULevelScriptBlueprint>())
		{
			return;
		}
		// 关卡蓝图启动时会被引擎重编、标记又打开：等它编完再关一次，只管这一次
		const TSharedRef<FDelegateHandle> Handle = MakeShared<FDelegateHandle>();
		*Handle = BP->OnCompiled().AddLambda([Handle](UBlueprint* Compiled)
		{
			// 摘掉自己时这个 lambda 会被销毁，捕获的先拷出来
			const FDelegateHandle Mine = *Handle;
			if (Compiled)
			{
				Compiled->bDisplayCompilePIEWarning = false;
				Compiled->OnCompiled().Remove(Mine);
			}
		});
	}

	/** 启动 PIE 前的检查：没有事务开着、改过没编的先编一遍、没有编不过的蓝图。编不过时 Out 里列出 brokenBlueprints，bForce 时压住引擎的提醒放行。Hint 接在报错后面 */
	bool CheckBeforePlay(bool bForce, const TCHAR* Hint, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		// 下一帧就要换图：现在排上 PIE，两件事撞在一起，要么图没换成，要么 PIE 开在正在卸载的关卡上
		if (AgentPanelEd::MapLoading())
		{
			Error = TEXT("编辑器正在打开地图，没有启动 PIE：等打开完（editor.map status 里 loading 没了）再开");
			return false;
		}
		// 有事务开着时引擎会悄悄取消这次启动（只弹个通知），编译蓝图也会并进用户那一步
		if (!RequireNoActiveTx(Error))
		{
			return false;
		}
		CompileDirtyBlueprints();
		const TArray<UBlueprint*> Broken = BlueprintsThatPrompt();
		if (Broken.Num() > 0 && !bForce)
		{
			TArray<TSharedPtr<FJsonValue>> Paths;
			TArray<FString> Names;
			for (const UBlueprint* BP : Broken)
			{
				if (Paths.Num() < 50)
				{
					Paths.Add(JStr(BP->GetPathName()));
				}
				if (Names.Num() < 10)
				{
					Names.Add(BP->GetName());
				}
			}
			Out->SetArrayField(TEXT("brokenBlueprints"), Paths);
			Error = FString::Printf(TEXT("有 %d 个蓝图编不过，没有启动 PIE（%s%s）：先用 ue_compile 看错误、修好%s"),
				Broken.Num(), *FString::Join(Names, TEXT("、")), Broken.Num() > Names.Num() ? TEXT("……") : TEXT(""), Hint);
			return false;
		}
		for (UBlueprint* BP : Broken)
		{
			DontPrompt(BP);
		}
		return true;
	}
}

void AgentPanelEd::RegisterPlayOps()
{
	FAgentPanelBridge& B = FAgentPanelBridge::Get();

	// ---------- PIE ----------
	B.AddOp(TEXT("pie"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		if (!GEditor || IsRunningCommandlet())
		{
			Error = TEXT("只有编辑器能开 PIE");
			return false;
		}
		const FString Action = Str(A, TEXT("action"), TEXT("status"));
		if (Action == TEXT("start"))
		{
			if (GEditor->PlayWorld)
			{
				Error = TEXT("PIE 已经在运行");
				return false;
			}
			// 2.22：map 只在 PIE 里玩那张图（GlobalMapOverride，和 GameTest 的 pie.start 一样），不换编辑器里打开的图，
			// 不碰没保存的关卡改动；测试换图优先用它，要编辑器本身换图才用 editor.map
			FString MapPackage;
			const FString MapArg = Str(A, TEXT("map"));
			if (!MapArg.IsEmpty() && !ResolveMapPackage(MapArg, MapPackage, Error))
			{
				return false;
			}
			// 2.24：window=viewport（默认）开进选中的视口，new 开独立窗口；找不到可用的关卡视口时退回新窗口并说明
			const FString Window = Str(A, TEXT("window"), TEXT("viewport"));
			if (Window != TEXT("viewport") && Window != TEXT("new"))
			{
				Error = TEXT("window 只能是 viewport（选中的视口，默认）或 new（独立窗口）");
				return false;
			}
			// 检查里会编译：放在建启动参数之前，编一批蓝图万一触发垃圾回收，下面新建的设置对象没有引用拿着
			if (!UELinkPlay::CheckBeforePlay(Bool(A, TEXT("force"), false), TEXT("，或者带 force=true 照样启动"), Out, Error))
			{
				return false;
			}
			FRequestPlaySessionParams Params;
			if (!MapPackage.IsEmpty())
			{
				Params.GlobalMapOverride = MapPackage;
				Out->SetStringField(TEXT("map"), MapPackage);
			}
			ULevelEditorPlaySettings* Settings = DuplicateObject(GetDefault<ULevelEditorPlaySettings>(), GetTransientPackage());
			const int32 Players = FMath::Clamp(Int(A, TEXT("players"), 1), 1, 8);
			Settings->SetPlayNumberOfClients(Players);
			const FString Net = Str(A, TEXT("netMode"), TEXT("standalone"));
			Settings->SetPlayNetMode(Net == TEXT("listen") ? EPlayNetMode::PIE_ListenServer : Net == TEXT("client") ? EPlayNetMode::PIE_Client : EPlayNetMode::PIE_Standalone);
			// 编辑器设置里关着「自动重新编译蓝图」时，启动那一刻还脏着的蓝图会弹框问要不要编（互相依赖的蓝图编完可能又把对方弄脏）。
			// 这份设置只给这次启动用，不影响用户的
			Settings->AutoRecompileBlueprints = true;
			Params.EditorPlaySettings = Settings;
			Params.WorldType = EPlaySessionWorldType::PlayInEditor;
			const bool bInViewport = Window == TEXT("viewport") && AgentPanelEd::PieIntoSelectedViewport(Params);
			Out->SetStringField(TEXT("window"), bInViewport ? TEXT("viewport") : TEXT("new"));
			if (Window == TEXT("viewport") && !bInViewport)
			{
				Out->SetStringField(TEXT("note"), TEXT("没找到看得见的关卡视口（关卡编辑器页签关着或编辑器最小化），PIE 开在了独立窗口"));
			}
			GEditor->RequestPlaySession(Params);
		}
		else if (Action == TEXT("check"))
		{
			// 只查不启动：扩展插件自己开 PIE（GameTest 的 pie.start）前调它，和这里 start 用同一套规则。旧版不认 check，当成 status 回，等于没查
			if (!GEditor->PlayWorld && !GEditor->IsPlaySessionRequestQueued() && !UELinkPlay::CheckBeforePlay(false, TEXT(""), Out, Error))
			{
				return false;
			}
		}
		else if (Action == TEXT("stop"))
		{
			GEditor->RequestEndPlayMap();
		}
		Out->SetBoolField(TEXT("running"), GEditor->PlayWorld != nullptr || GEditor->IsPlaySessionRequestQueued());
		return true;
	});

	// ---------- Live Coding ----------
	B.AddOp(TEXT("livecoding"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		// 编译结果用 livecoding.status 查
		if (IsRunningCommandlet())
		{
			Error = TEXT("Live Coding 不可用（后台编辑器里没有）");
			return false;
		}
		FString Message;
		if (!FUELinkStream::Get().TriggerLiveCoding(Message, Error))
		{
			return false;
		}
		Out->SetBoolField(TEXT("started"), Message.IsEmpty());
		// 第几次编译：客户端等 livecoding.status 里同一个 serial 编完，免得把上一次的结果当成这一次的
		Out->SetNumberField(TEXT("serial"), FUELinkStream::Get().GetLiveCodingSerial());
		if (!Message.IsEmpty())
		{
			Out->SetStringField(TEXT("message"), Message);
		}
		return true;
	});
}
