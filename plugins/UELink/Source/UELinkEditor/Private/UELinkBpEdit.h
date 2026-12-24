// bp.edit 一批操作的执行环境（2.29.0 从 AgentPanelBlueprintEdit.cpp 拆出来）：每步一个 {op, ...}，在同一个编辑器事务里逐个做。
// 成员、类设置、组件在 UELinkBpEditMembers.cpp，节点和连线在 UELinkBpEditNodes.cpp；开事务、编译、回滚在 AgentPanelBlueprintEdit.cpp
#pragma once

#include "CoreMinimal.h"
#include "UELinkBpDefaults.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "EdGraph/EdGraphPin.h"

class UBlueprint;
class UEdGraph;
class UEdGraphNode;
class UK2Node_EditablePinBase;
struct FBPVariableDescription;

namespace AgentPanelEd
{
	struct FTx;
}

namespace UELinkBp
{
	struct FEdit
	{
		UBlueprint* BP = nullptr;
		/** 这一批的事务：中途编译前先收起来，编完接着记 */
		AgentPanelEd::FTx* Tx = nullptr;
		/** 演练：改属性只转换和核对，不往类默认值、组件模板上写，也就不会传给关卡里的实例 */
		bool bDryRun = false;
		/** 改了变量、函数、组件这些结构：读类默认值前要先编译，最后也要按结构变化处理 */
		bool bStructural = false;
		/** 有一步真的改了（跳过的、已经有的、新旧值一样的都不算）。假的时候调用方不标脏、不编译 */
		bool bChanged = false;
		/** 动过的默认值：整批撤掉并重新编译之后 Restore，不然会说「没有变化」其实值已经改了 */
		FDefaultsKept KeptDefaults;

		/** 做一步。结果写进 Res，做不成返回 false 并写 Error（调用方整批撤掉） */
		bool Run(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);

	private:
		using FOpFn = bool (FEdit::*)(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);

		bool bCompiledMidway = false;
		/** 骨架类落后于蓝图：查名字、找函数和变量之前要先重新生成 */
		bool bSkeletonStale = false;
		/** 这一批里新建的节点：临时名 → 节点，后面的操作用临时名引用 */
		TMap<FString, UEdGraphNode*> Named;
		/** 新建且没指定位置的节点：连线时按连到谁自动摆 */
		TSet<UEdGraphNode*> AutoPlaced;
		/** 这一批里新建的函数的入口：入口到返回节点那根线是引擎自动连的，connect 可以直接顶 */
		TSet<const UEdGraphNode*> FreshEntries;
		TMap<UEdGraph*, int32> NextSlot;

		// ---------- 共用（UELinkBpEditMembers.cpp） ----------
		void Structural(bool bStale);
		void FreshSkeleton();
		bool EnsureCompiled(FString& Error);
		/** ifMissing 用：要加的变量、函数、组件、接口是不是已经有了；不认识的操作返回 false（照常执行） */
		bool AlreadyHas(const FString& What, const TSharedPtr<FJsonObject>& Op);
		FBPVariableDescription* Var(const FName Name);
		/** 分类、可编辑、复制、生成时暴露：只写和现在不一样的，有改动返回 true */
		bool ApplyVarFlags(const TSharedPtr<FJsonObject>& Op, const FName Name);
		/** 新加的变量：默认值写进变量定义，编译时进类默认对象 */
		bool SetNewVarDefault(const FName Name, const TSharedPtr<FJsonValue>& Value, FString& Error);
		/** 本来就有的变量：直接改类默认值，和 set_default 同一条路 */
		bool SetVarDefault(const FName Name, const TSharedPtr<FJsonValue>& Value, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool AddPins(UK2Node_EditablePinBase* Owner, const TSharedPtr<FJsonObject>& Op, const TCHAR* Field, EEdGraphPinDirection Dir, FString& Error);
		/** bDry 时只转换和核对。新旧值一样时也不写，Res 里标 unchanged */
		bool SetProp(UObject* Target, const FString& Component, const TSharedPtr<FJsonObject>& Op, bool bDry, TSharedPtr<FJsonObject>& Res, FString& Error);

		// ---------- 成员、类设置、组件（UELinkBpEditMembers.cpp） ----------
		bool OpAddVariable(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpSetVariable(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpRemoveVariable(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpAddFunction(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpRemoveFunction(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpAddInterface(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpRemoveInterface(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpReparent(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpSetDefault(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpAddComponent(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpRemoveComponent(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpSetComponent(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);

		// ---------- 节点和连线（UELinkBpEditNodes.cpp） ----------
		UEdGraphNode* ResolveNode(const FString& Ref, FString& Error);
		/** 「节点.引脚」：节点是 id 或这一批里起的临时名；引脚名里可以有点，所以从第一个点拆 */
		UEdGraphPin* ResolvePin(const FString& Ref, FString& Error);
		void DefaultPlace(UEdGraph* G, UEdGraphNode* N);
		void PlaceByLink(UEdGraphNode* Src, UEdGraphNode* Dst, bool bExec);
		UEdGraphNode* AddNode(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		UEdGraphNode* AddKind(UEdGraph* G, const FString& Kind, const TSharedPtr<FJsonObject>& Op, FString& Error);
		UEdGraphNode* AddAccess(UEdGraph* G, bool bSet, const TSharedPtr<FJsonObject>& Op, FString& Error);
		UEdGraphNode* AddMacro(UEdGraph* G, const TSharedPtr<FJsonObject>& Op, FString& Error);
		UEdGraphNode* AddCustomEvent(UEdGraph* G, const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		UEdGraphNode* AddEvent(UEdGraph* G, const TSharedPtr<FJsonObject>& Op, bool& bExisting, FString& Error);
		bool OpAddNode(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpRemoveNode(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpSetPin(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpConnect(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpDisconnect(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpMove(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
		bool OpComment(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error);
	};
}
