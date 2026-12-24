// 写属性的唯一入口（2.29.0）：ue_set（set）和改蓝图（bp.edit 的 set_default / set_component）都走这里，
// 免得一边修了「值写到一半」「改了默认值子蓝图和实例不跟」这类问题，另一边还留着。
// UELinkCore 在游戏进程里也加载、不依赖 UnrealEd，所以事务和脏包比对由编辑器模块启动时填进 FEditHooks。
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UFunction;
class UObject;
class UPackage;

namespace AgentPanel
{
	/**
	 * 编辑器模块填进来的几件事（AgentPanelBridgeEditor.cpp 启动时填）；没填的进程（游戏、专用服务器）里是空的，调用前先看 IsBound。
	 * 事务：Begin 成功回事务 id（ue_undo 按它撤）；用户正在拖动或编辑（引擎里已经开着一个事务）时回空并写 Error，调用方就不要改
	 */
	struct FEditHooks
	{
		TFunction<FString(const FString& Summary, FString& Error)> BeginTx;
		/** bKeep=false 撤掉这一步，撤不掉返回 false 并写 Error */
		TFunction<bool(const FString& Id, bool bKeep, FString& Error)> EndTx;
		/** 标脏并记进「面板改过没保存」的列表 */
		TFunction<void(UObject* Obj)> NoteDirty;
		/** 现在所有没保存的包（内容包和关卡包） */
		TFunction<TSet<UPackage*>()> DirtyNow;
		/** 比 Before 多出来的脏包记进列表，包名写进 Out 的 dirtied */
		TFunction<void(const TSet<UPackage*>& Before, TSharedPtr<FJsonObject>& Out)> TrackNewDirty;
	};
	UELINKCORE_API FEditHooks& EditHooks();

	/** 一个对象改了会落到哪里：决定要不要事务、标脏、传给实例 */
	enum class EWriteScope : uint8
	{
		/** 磁盘上的资源（蓝图类默认值、组件模板、DataAsset……） */
		Asset,
		/** 编辑器里打开的关卡：要保存关卡才留下 */
		EditorLevel,
		/** PIE、游戏进程里的对象：停下就没了 */
		Runtime,
		/** 蓝图编辑器的预览场景、临时包：改了没有意义 */
		Preview
	};
	UELINKCORE_API EWriteScope WriteScopeOf(const UObject* Owner);

	/** 引擎自带的内容（/Engine 和引擎目录里的插件）：改了会影响本机所有项目。只认包名，不要求已加载 */
	UELINKCORE_API bool IsEnginePackage(const FString& PackageName);
	/** Obj 在引擎自带内容里时写 Error（说明先复制到 /Game）并返回 true */
	UELINKCORE_API bool RejectEngineContent(const UObject* Obj, FString& Error);

	/**
	 * 面板有专门操作的引擎函数（存盘、删除、改名、换地图……）不从 editor.call / call 直接调：返回改用什么；能调的返回空。
	 * 只在编辑器进程里拦，规则在 UELinkCallRules.cpp
	 */
	UELINKCORE_API FString UseInstead(const UFunction* Func);

	/** WriteProperty 的结果 */
	struct FWriteResult
	{
		TSharedPtr<FJsonValue> Prev;
		TSharedPtr<FJsonValue> Value;
		EWriteScope Scope = EWriteScope::Asset;
		/** 跟着改了几个（子蓝图的默认值、已放进关卡的实例），只在改类默认值和组件模板时有 */
		int32 Propagated = 0;
		/** 没跟着改的：自己改过这个值的，或者内嵌子对象不能直接照抄的。最多 10 个 */
		TArray<FString> NotPropagated;
	};

	/**
	 * 按路径写一个属性（资源和编辑器关卡里的对象；运行时对象仍走 set 里的 setter 那条路）。
	 * 先在临时值上转换，转换不了就什么都不动；值在的对象和 Target 不在同一个包里时拒绝（那是另一个资源，要直接改它）；
	 * 引擎自带内容拒绝。改类默认值、组件模板时，还等于旧值的子蓝图和实例一起改。
	 * 不开事务、不标脏、不编译：由调用方包在自己的事务里做，成功后调用方 NoteDirty。
	 * bDryRun 为真时只转换和回 Prev / Value，一个字节都不写。
	 */
	UELINKCORE_API bool WriteProperty(UObject* Target, const FString& Path, const TSharedPtr<FJsonValue>& Value, bool bDryRun, FWriteResult& Out, FString& Error);

	/**
	 * 传给实例的那一步单独给出来，容器增删、新建子对象这类不走 WriteProperty 的写法也用它：
	 * 写之前 Collect 记下「还等于旧值」的实例，写完 Apply 照抄新值并通知它们。只对类默认值和组件模板有效，别的对象是空操作
	 */
	class UELINKCORE_API FDefaultPropagator
	{
	public:
		FDefaultPropagator(UObject* InOwner, const FString& InOwnerPath);
		void Collect();
		void Apply(int32& OutCount, TArray<FString>& OutSkipped);

	private:
		TWeakObjectPtr<UObject> Owner;
		/** 从 Owner 起的属性路径（不含跨对象的那几段） */
		FString OwnerPath;
		TArray<TWeakObjectPtr<UObject>> Same;
		TArray<FString> Different;
	};
}
