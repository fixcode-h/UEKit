// 编辑器模块的入口和几个小操作：DataTable 改行（做法在 UELinkTableMulti.cpp）、在编辑器里打开资源、编辑器视口截图。
// 列出没保存的 / 保存 / 放弃改动在 UELinkAssetSave.cpp，改名 / 删除 / 撤回在 UELinkAssetMove.cpp，PIE 和 Live Coding 在 UELinkPlayOps.cpp。
// 推送通道（扩展和 UELink 的实时事件）、自动化测试和 Live Coding 的跟踪在 UELinkStream*.cpp，HTTP 操作在 UELinkStreamOps.cpp。
// 资源通用层和蓝图读写在同目录的 AgentPanelAssetOps.cpp、AgentPanelBlueprint*.cpp（共用的东西在 AgentPanelEditorShared.h）。
// 后台编辑器（-run=AgentPanel，见 AgentPanelCommandlet）也加载这个模块，所以资源写入在编辑器没开时同样可用。
#include "AgentPanelBridge.h"
#include "AgentPanelBridgeUtil.h"
#include "AgentPanelEditorShared.h"
#include "UELinkAssetMove.h"
#include "UELinkAssetPaths.h"
#include "UELinkAssetSave.h"
#include "UELinkLuaDecl.h"
#include "UELinkTableMulti.h"
#include "UELinkStream.h"
#include "UELinkWrite.h"

#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "LevelEditorViewport.h"
#include "Engine/CompositeDataTable.h"
#include "Engine/DataTable.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "Misc/CoreDelegates.h"
#include "Runtime/Launch/Resources/Version.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "UnrealClient.h"

#include "UELinkCompat.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

namespace
{
	/** 要改的 DataTable；引擎自带内容里的不给改（只有两个写操作用它） */
	UDataTable* LoadTable(const TSharedPtr<FJsonObject>& A, FString& Error)
	{
		UDataTable* DT = Cast<UDataTable>(FindObjectByPath(Str(A, TEXT("path")), true, Error));
		if (!DT && Error.IsEmpty())
		{
			Error = TEXT("这不是 DataTable");
		}
		if (DT && DT->IsA<UCompositeDataTable>())
		{
			// 组合表的行是加载时从父表拼出来的，写在它身上重开就没了，看着却像改成了
			Error = FString::Printf(TEXT("%s 是组合表（Composite DataTable），行来自它的父表，改在这里重开编辑器就没了：去改 ParentTables 里的那张表"), *DT->GetName());
			return nullptr;
		}
		return DT && !RejectEngineContent(DT, Error) ? DT : nullptr;
	}
}

static void RegisterEditorOps()
{
	FAgentPanelBridge& B = FAgentPanelBridge::Get();

	// ---------- DataTable 行编辑（改动先标脏，保存另走 asset.save） ----------
	B.AddOp(TEXT("datatable.set"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UDataTable* DT = LoadTable(A, Error);
		if (!DT)
		{
			return false;
		}
		// 2.14：row 给数组 / 通配符、或带 where 时一次改多行（UELinkTableMulti.cpp）
		return IsMultiRowSet(A) ? SetTableRows(DT, A, Out, Error) : SetTableCell(DT, A, Out, Error);
	});

	B.AddOp(TEXT("datatable.rows"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UDataTable* DT = LoadTable(A, Error);
		return DT && EditTableRows(DT, A, Out, Error);
	});

	B.AddOp(TEXT("asset.open"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		if (!GEditor || IsRunningCommandlet())
		{
			Error = TEXT("后台编辑器里不能打开资源编辑器");
			return false;
		}
		// 地图走 editor.map：从资源编辑器那个入口开，当前关卡有没保存的改动时会弹框问要不要存，没人点编辑器就一直卡着
		const FString Path = Str(A, TEXT("path"));
		const FString Package = UELinkAssetPaths::PackageNameOf(Path);
		int32 Colon = INDEX_NONE;
		if (!Path.FindChar(TEXT(':'), Colon) && UELinkAssetPaths::CanLookUp(Package) && UELinkAssetPaths::FileOf(Package).EndsWith(FPackageName::GetMapPackageExtension()))
		{
			const TSharedPtr<FJsonObject> MapArgs = MakeShared<FJsonObject>();
			MapArgs->SetStringField(TEXT("action"), TEXT("open"));
			MapArgs->SetStringField(TEXT("map"), Package);
			return FAgentPanelBridge::Get().CallOp(TEXT("editor.map"), MapArgs, Out, Error);
		}
		// 走统一的找法：以前只写包名时找到的是包本身，什么都没打开却回成功
		UObject* Obj = LoadAsset(Path, Error);
		if (!Obj)
		{
			return false;
		}
		UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		if (!Editors)
		{
			Error = TEXT("编辑器还没准备好，等启动完再开");
			return false;
		}
		Editors->OpenEditorForAsset(Obj);
		return true;
	});

	// ---------- 编辑器视口截图：编辑器世界用关卡编辑器当前的视口，其他世界交给运行时的做法 ----------
	B.AddOp(TEXT("screenshot"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		UWorld* World = FAgentPanelBridge::ResolveWorld(Str(A, TEXT("world")), Error);
		if (!World)
		{
			return false;
		}
		FViewport* VP = nullptr;
		if (World->WorldType == EWorldType::Editor)
		{
			// 2.23（复盘 2026-11-25 A6）：换图时活动视口是空的，以前只回「这个世界没有视口」，Agent 以为截图坏了
			if (AgentPanelEd::MapLoading())
			{
				Error = TEXT("编辑器正在加载地图，加载完再截：等 ue_editor action=open_map 返回后再调");
				return false;
			}
			VP = GEditor ? GEditor->GetActiveViewport() : nullptr;
			// 焦点不在关卡视口上（内容浏览器、细节面板）时活动视口可能是空的：退回第一个关卡视口
			if (!VP && GEditor)
			{
				for (FLevelEditorViewportClient* Client : GEditor->GetLevelViewportClients())
				{
					if (Client && Client->Viewport)
					{
						VP = Client->Viewport;
						break;
					}
				}
			}
		}
		else
		{
			// 2.24：PIE / 游戏世界默认截含 UMG 的游戏视口（UELinkCore 的 AgentPanelCaptureGameView），ui=false 只要场景
			Out->SetStringField(TEXT("world"), FAgentPanelBridge::WorldId(World));
			return AgentPanelCaptureGameView(World, Int(A, TEXT("maxWidth"), 1280), Bool(A, TEXT("ui"), true), Out, Error);
		}
		Out->SetStringField(TEXT("world"), FAgentPanelBridge::WorldId(World));
		return AgentPanelCaptureViewport(VP, Int(A, TEXT("maxWidth"), 1280), Out, Error);
	});
}

/**
 * 2.14：编辑器里能批量（paths / items）的操作，展开和回滚在 UELinkCore 的 UELinkBatch.cpp。
 * 让新操作支持批量只在这里加一行：读的照抄 Read；改的写清楚认不认 dryRun、怎么回滚
 */
static void RegisterEditorBatchOps()
{
	FAgentPanelBridge& B = FAgentPanelBridge::Get();
	const FAgentPanelBatchInfo Read;
	for (const TCHAR* Op : {TEXT("bp.outline"), TEXT("bp.graph"), TEXT("bp.compile"), TEXT("asset.describe"), TEXT("asset.refs"), TEXT("asset.export")})
	{
		B.AddBatchOp(Op, Read);
	}
	FAgentPanelBatchInfo Edit;
	Edit.bWrite = true;
	Edit.bDryRun = true;
	Edit.bCompile = true;
	Edit.Undo = TEXT("tx");
	B.AddBatchOp(TEXT("bp.edit"), Edit);
	// 复制、改名、删除：能演练，但没有事务，回滚不了（失败时结果里写明哪些已经做了）。演练结果里 blocked 为真算失败，
	// 免得真做到一半才停；删除还会收到整批路径 batchPaths，互相引用的一组才删得掉
	FAgentPanelBatchInfo Structural;
	Structural.bWrite = true;
	Structural.bDryRun = true;
	for (const TCHAR* Op : {TEXT("asset.duplicate"), TEXT("asset.rename"), TEXT("asset.delete")})
	{
		B.AddBatchOp(Op, Structural);
	}
	// DataTable 改单元格：同一张表可以在一批里出现多次（每项改不同的行和列）
	FAgentPanelBatchInfo Cell;
	Cell.bWrite = true;
	Cell.bDryRun = true;
	Cell.Undo = TEXT("tx");
	Cell.bRepeatPaths = true;
	B.AddBatchOp(TEXT("datatable.set"), Cell);
	// 撤回本身也能批量：客户端撤回一整批时把每个资源的 tx 一次交过来
	FAgentPanelBatchInfo Undo;
	Undo.bWrite = true;
	B.AddBatchOp(TEXT("asset.undo"), Undo);
}

class FAgentPanelBridgeEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// 运行时模块的服务在引擎初始化后起；编辑器的操作先登记好，起服务时一起可用
		InstallEditHooks();
		RegisterEditorOps();
		RegisterAssetOps();
		UELinkAssetSave::RegisterOps();
		UELinkAssetMove::RegisterOps();
		RegisterBlueprintReadOps();
		RegisterBlueprintEditOps();
		RegisterTraceOps();
		RegisterTextifyOps();
		RegisterSnapshotOps();
		RegisterStreamOps();
		RegisterSelectionOps();
		RegisterEditorToolsOps();
		RegisterMapOps();
		RegisterImportCallOps();
		RegisterPlayOps();
		RegisterSafetyOps();
		RegisterEditorBatchOps();
		RegisterUmgViewOps();
		RegisterAssetPreviewOps();
		// 2.7：编辑器就绪。ready: false 要在第一次写名片前记下，所以在模块启动时就放进名片字段
		RegisterEditorReadyOps();
		PresetEditorReady();
		// 2.5：后台增量生成 UE 反射的 Lua 声明（UELinkLuaDecl.cpp），默认关闭
		UELinkLuaDecl::RegisterOps();
		// 推送通道等引擎初始化完再起（和运行时模块的 HTTP 服务同一时机）；commandlet、游戏进程里 Start 自己会跳过
		PostInit = UELINK_POST_ENGINE_INIT.AddLambda([]()
		{
			FUELinkStream::Get().Start();
			StartOutlinerPush();
			StartSelectionPush();
			UELinkLuaDecl::Start();
			StartEditorReady();
		});
	}

	virtual void ShutdownModule() override
	{
		UELINK_POST_ENGINE_INIT.Remove(PostInit);
		ShutdownTraceOps();
		StopOutlinerPush();
		StopSelectionPush();
		UELinkLuaDecl::Stop();
		StopEditorReady();
		FUELinkStream::Get().Stop();
	}

private:
	FDelegateHandle PostInit;
};

IMPLEMENT_MODULE(FAgentPanelBridgeEditorModule, UELinkEditor)
