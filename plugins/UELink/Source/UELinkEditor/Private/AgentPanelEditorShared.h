// 编辑器模块各组操作共用的东西：资源寻址（蓝图资源本身）、事务与演练、图表节点的 id 和查找、编译回读。
// 操作分文件登记：AgentPanelBridgeEditor.cpp（DataTable、保存、PIE）、AgentPanelAssetOps.cpp（资源通用层）、
// AgentPanelBlueprintRead.cpp（蓝图大纲、图表、搜节点）、AgentPanelBlueprintEdit.cpp（节点候选、操作列表、编译）、
// AgentPanelTextify.cpp（一版资源文件转文本，评审用）。
#pragma once

#include "AgentPanelBridge.h"
#include "AgentPanelBridgeUtil.h"
#include "CoreMinimal.h"

class UBlueprint;
class UEdGraph;
class UEdGraphNode;
class UEdGraphPin;
class UPackage;
class FCompilerResultsLog;
struct FEdGraphPinType;
struct FRequestPlaySessionParams;

namespace AgentPanelEd
{
	inline TSharedPtr<FJsonValue> JObj(const TSharedPtr<FJsonObject>& O) { return MakeShared<FJsonValueObject>(O); }
	inline TSharedPtr<FJsonValue> JStr(const FString& S) { return MakeShared<FJsonValueString>(S); }

	/** 标脏并记进「面板改过没保存」的列表 */
	void NoteDirty(UObject* Obj);
	/** 模块启动时调一次：把事务、标脏、脏包比对填进 AgentPanel::EditHooks()，UELinkCore 里的 set 靠它进事务（2.29.0） */
	void InstallEditHooks();
	/** 包对应的磁盘文件（面板保存前按它签出 / 添加） */
	FString PackageFile(UPackage* Pkg);
	/**
	 * 这次操作新弄脏的包都记进列表：改名、删除、蓝图编译会连带弄脏别的包。Before 是操作前已经脏的包。
	 * DirtyNow 内容包和关卡包都算（2.29.0 起；世界分区的外部 Actor 包也在里面），不含 /Temp 下没存过盘的
	 */
	TSet<UPackage*> DirtyNow();
	void TrackNewDirty(const TSet<UPackage*>& Before, TSharedPtr<FJsonObject>& Out);

	/** 按名字或路径找类：原生类名、/Script 路径、蓝图资源路径（取它生成的类） */
	UClass* FindClassByName(const FString& Name);
	/**
	 * 只写短名字时，已加载的类里还有别的同名类（两个目录各有一个 BP_Base）就写 Error 列出来并返回 true：FindClassByName 只取碰到的第一个，
	 * 拿它去换父类、加组件会改到别的类上。Picked 是 FindClassByName 找到的那个；写了完整路径的不会不清楚，返回 false
	 */
	bool AmbiguousClass(const FString& Name, const UClass* Picked, FString& Error);
	UScriptStruct* FindStructByName(const FString& Name);
	UEnum* FindEnumByName(const FString& Name);

	/** 资源本身（蓝图不换成类默认对象） */
	UObject* LoadAsset(const FString& Path, FString& Error);
	/** 蓝图资源：/Game/BP_Hero、/Game/BP_Hero.BP_Hero、/Game/BP_Hero.BP_Hero_C 都认 */
	UBlueprint* LoadBlueprint(const FString& Path, FString& Error);

	// ---------- 动手前的检查（2.29.0） ----------
	/**
	 * 正在 PIE（或已经排队要开）时返回 false 并写 Error：What 是要做的事（「改蓝图」「放弃改动」），提示先 ue_editor action=pie_stop。
	 * 重编、重载、删除运行中的世界正在用的类，编辑器可能直接崩
	 */
	bool RequireNoPIE(const TCHAR* What, FString& Error);
	/** 编辑器里已经开着一个事务（用户正按着鼠标拖 Gizmo 或滑条）时返回 false 并写 Error：这时改会并进用户那一步，回滚不了 */
	bool RequireNoActiveTx(FString& Error);
	/** 编译蓝图的唯一入口：不自动保存（SkipSave，用户开了「编译时保存」也不写盘）、不触发垃圾回收、不记进撤销栈。Log 可以为空 */
	void CompileQuiet(UBlueprint* BP, FCompilerResultsLog* Log = nullptr);

	// ---------- 谁改的（2.29.0） ----------
	/**
	 * 桥接第一次动某个包之前它就已经是脏的，那里面有用户手动做的、没保存的修改。写操作动手前调一次，把这些包记下来；
	 * FTx 的构造函数已经调了，不开事务的操作（改名、删除、导入、执行脚本）自己调
	 */
	void RememberOthersDirty();
	/** 这个包里有没有不是桥接做的、没保存的修改：动手前就脏，或撤销栈里还有别人（标题不是 AgentPanel 开头）动过这个包的事务 */
	bool OthersEdited(const FString& PackageName);
	/** 保存或放弃改动成功后调：清掉「面板改过」和「别人改过」两份记录，撤销栈里在这之前的事务不再算没保存 */
	void ForgetEdits(const FString& PackageName);

	/**
	 * 一次写入包在一个编辑器事务里：编辑器里 Ctrl+Z 能撤，ue_undo 按 Id 撤同一步。
	 * Finish(false) 取消：把事务撤掉，不留改动（失败回滚和演练都走这里）。
	 * 构造前先 RequireNoActiveTx：引擎里已经开着事务时这里不会再开（bOpen 为 false），调用方不能接着改。
	 */
	struct FTx
	{
		FString Id;
		int32 Index = INDEX_NONE;
		bool bOpen = false;

		explicit FTx(const FString& Summary);
		~FTx();
		FTx(const FTx&) = delete;
		FTx& operator=(const FTx&) = delete;
		bool IsValid() const { return bOpen; }
		/**
		 * bKeep=false 时撤掉；撤不掉返回 false 并写 Error。
		 * bKeep=true 而撤销记录没留下来（什么都没变，或中途被编辑器清掉）时 Id 变空：调用方就不要给用户一个撤不回的 tx
		 */
		bool Finish(bool bKeep, FString& Error);
		/**
		 * 编译蓝图前先 Pause，编译完再 Resume：编译会重建场上的实例，记进事务里撤的时候会把关卡里的对象换回已经废弃的旧对象。
		 * 分成几段的算同一步（标题里是同一个 Id），Finish(false) 和 UndoTx 会一起撤。Resume 开不了返回 false，调用方要停下来
		 */
		void Pause();
		bool Resume();

	private:
		FString Title;
		/** 开这一段之前的栈顶，和这一段自己的 id：结束时靠它们分清「记下了」「什么都没变」「撤销记录被清掉了」 */
		FGuid PrevTop;
		FGuid Segment;
		int32 Kept = 0;
		bool bEver = false;
		bool bLost = false;
	};

	/** 撤掉栈顶的事务，前提是它就是 TxId 那一步（后面又有别的修改时拒绝，免得撤错）；分成几段记的一起撤 */
	bool UndoTx(const FString& TxId, FString& Error);
	/** 接在「用放弃改动丢掉」后面的提醒：放弃是整个资源一起丢，用户自己没保存的修改也没了 */
	const TCHAR* DiscardWarning();

	/** 桥接的一步现在在撤销栈里的样子：分成几段记的可能只撤了一部分 */
	struct FPanelTxState
	{
		/** 有还生效的（没撤） */
		bool bApplied = false;
		/** 有撤掉、还能重做的 */
		bool bUndone = false;
	};
	/** 撤销栈里桥接开的每一步，键是 tx id；已经被挤出去或被新的修改冲掉的不在里面 */
	TMap<FString, FPanelTxState> PanelTxStates();
	/** 用户按 Ctrl+Z / Ctrl+Y 一次只动一段：把同一步剩下的几段也撤掉（bUndone）或重做，免得蓝图停在半截。做不完返回 false */
	bool FinishPanelTx(const FString& TxId, bool bUndone);

	// ---------- 蓝图图表 ----------
	/** 节点 id：节点 GUID 的前 8 位（小写十六进制）；同一张图里撞了就加长 */
	FString NodeId(const UEdGraphNode* Node);
	FString NodeTitle(const UEdGraphNode* Node);
	FString PinTypeText(const FEdGraphPinType& Type);
	/** 蓝图里所有的图（事件图、函数、宏、接口函数、嵌套的子图） */
	TArray<UEdGraph*> AllGraphs(UBlueprint* BP);
	/** 图的种类：event / function / macro / delegate / interface / sub */
	FString GraphKind(UBlueprint* BP, const UEdGraph* Graph);
	UEdGraph* FindGraph(UBlueprint* BP, const FString& Name, FString& Error);
	/** 按 id 前缀找节点；Graph 为空时在整个蓝图里找。有多个对得上时报错让写长一点 */
	UEdGraphNode* FindNode(UBlueprint* BP, UEdGraph* Graph, const FString& Id, FString& Error);
	/** 引脚：先按名字，再不分大小写、按显示名；exec / then / self / return 这几个常用别名也认。找不到时 Error 里列出有哪些引脚 */
	UEdGraphPin* FindPin(UEdGraphNode* Node, const FString& Name, FString& Error);
	bool IsExec(const UEdGraphPin* Pin);

	/** 一张图的伪代码：沿执行线一行一句，数据引脚内联成表达式，行尾带节点 id（设计稿「蓝图读写 · 读」） */
	FString GraphPseudo(UBlueprint* BP, UEdGraph* Graph, int32 MaxLines, bool& bMore);

	/**
	 * 编译并回读：状态、错误和警告（带图名和节点 id）、受影响的子类和调用方蓝图的状态。
	 * bCompile=false 时只读上次编译留在节点上的信息
	 */
	TSharedPtr<FJsonObject> CompileReport(UBlueprint* BP, bool bCompile);
	FString StatusText(const UBlueprint* BP);

	void RegisterAssetOps();
	void RegisterBlueprintReadOps();
	void RegisterBlueprintEditOps();
	/** 一版 .uasset 文件转成文本（AgentPanelTextify.cpp）：asset.textify，评审看二进制资产的差异用 */
	void RegisterTextifyOps();
	/**
	 * 一版资源文件（不在 Content 下的临时文件）挂到独立的临时挂载点加载，交给 Fn 处理，然后连脏的一起卸载、撤掉挂载点。
	 * Fn 拿到资源对象和临时包名、临时挂载根（结果里要换回 Original 包名）。加载不了或找不到资源对象时返回 false 写 Error（2.14 起 textify 和 snapshot 共用）
	 */
	bool WithTempAsset(const FString& File, const FString& Original, TFunctionRef<void(UObject* Asset, const FString& TempPkg, const FString& TempRoot)> Fn, FString& Error);
	/** 资源版本差异用的结构化快照（AgentPanelSnapshot.cpp）：asset.snapshot（2.14） */
	void RegisterSnapshotOps();
	/** trace 分析（AgentPanelTrace.cpp）：trace.query */
	void RegisterTraceOps();
	/** 放掉缓存的 trace 分析会话（引擎退出前、模块卸载时调） */
	void ShutdownTraceOps();
	/** 自动化测试和 Live Coding 结果的 HTTP 操作：tests.run、tests.status、livecoding.status（UELinkStreamOps.cpp） */
	void RegisterStreamOps();
	/** 编辑器小工具（UELinkEditorToolsOps.cpp）：asset.redirectors、editor.spawn、editor.destroy */
	void RegisterEditorToolsOps();
	/** 2.22：编辑器里打开 / 切换地图（UELinkMapOps.cpp）：editor.map */
	void RegisterMapOps();
	/** 地图名、包名、对象路径或 .umap 路径换成地图包名（按资源注册表找短名，同名多张时报候选）；找不到返回 false 写 Error */
	bool ResolveMapPackage(const FString& In, FString& OutPackage, FString& Error);
	/** 2.29.0：编辑器里正开着、从没存过盘的新关卡的脏包（/Temp/ 下的世界包和它的外部 Actor 包，UELinkMapOps.cpp）；DirtyNow 不含它们。没有就是空 */
	TArray<UPackage*> UnsavedNewLevels();
	/** 2.23：editor.map 正在打开地图（还没加载完）：截图这类操作直接说「正在加载」，不去碰没准备好的视口 */
	bool MapLoading();
	/** 2.16：导入外部文件、调编辑器函数库（UELinkImportCallOps.cpp）：asset.import、asset.reimport、editor.functions、editor.call */
	void RegisterImportCallOps();
	/** PIE 开关、触发 Live Coding（UELinkPlayOps.cpp）：pie、livecoding */
	void RegisterPlayOps();
	/** 2.29.0：不让改动丢的几个操作（UELinkSafetyOps.cpp）：asset.rescue（没保存的另存一份）、python.run（执行脚本并回报改脏了哪些包） */
	void RegisterSafetyOps();
	/** 没保存的包另存到 Saved/UELink/Rescue/<时间>/，不碰原文件、不清脏标记。Packages 为空存全部。后台编辑器闲置退出前也调它 */
	bool RescueDirty(const TArray<FString>& Packages, FString& OutDir, TArray<TPair<FString, FString>>& OutFiles, FString& Error);
	/** 世界里的 Actor 增删、挂接、换文件夹时推 uelink.outliner 事件（UELinkOutlinerPush.cpp），网页的大纲据此重读，不轮询 */
	void StartOutlinerPush();
	void StopOutlinerPush();
	/** 2.4：编辑器选中同步（UELinkSelectionOps.cpp）：editor.selection / editor.select，选中变化推 uelink.selection */
	void RegisterSelectionOps();
	void StartSelectionPush();
	void StopSelectionPush();
	/** 2.17：控件蓝图的设计树、动画和离屏预览（UELinkUmgView.cpp / UELinkUmgRender.cpp）：umg.design、umg.anims、umg.render */
	void RegisterUmgViewOps();
	/** 2.18：资源离屏预览（UELinkAssetPreview.cpp）：asset.preview */
	void RegisterAssetPreviewOps();
	/**
	 * 预览图写成 PNG：<项目>/Saved/UELink/preview/<资产名>-<路径 CRC>.png，同一个资产覆盖旧图（umg.render、asset.preview 共用）。
	 * Pixels 必须正好 Width*Height 个，否则返回 false 写 Error
	 */
	bool SavePreviewPng(const UObject* Asset, int32 Width, int32 Height, const TArray<FColor>& Pixels, FString& OutFile, FString& Error);
	/** 2.7：编辑器就绪（UELinkEditorReady.cpp）：名片 ready 字段、uelink.ready 事件、editor.ready 操作 */
	void PresetEditorReady();
	void RegisterEditorReadyOps();
	void StartEditorReady();
	void StopEditorReady();

	/**
	 * 2.24（UELinkPieViewport.cpp）：PIE 开进「选中的视口」——关卡编辑器当前活动的关卡视口，和工具栏 Play 菜单里
	 * 勾「选中的视口」一样。找不到看得见的关卡视口（关卡编辑器页签被关了、编辑器最小化）时不改 Params 并返回 false，
	 * 调用方照旧开新窗口并在回包里说明
	 */
	bool PieIntoSelectedViewport(FRequestPlaySessionParams& Params);
}
