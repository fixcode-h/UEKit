// bp.edit 的组件树和换父类（2.29.0）：挂到哪、换根、继承来的组件怎么改、换父类会丢什么。
// 组件挂不到根上时编译照样通过，运行时却不创建，所以每次动组件树都要核对「从根走得到」
#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

class UActorComponent;
class UBlueprint;
class USCS_Node;
class USimpleConstructionScript;

namespace UELinkBp
{
	/** 一个组件是哪来的，三个里最多一个非空 */
	struct FComponentRef
	{
		/** 本蓝图自己加的 */
		USCS_Node* Own = nullptr;
		/** 父蓝图加的 */
		USCS_Node* Inherited = nullptr;
		/** C++ 父类里建的（父类默认对象上的那个） */
		UActorComponent* Native = nullptr;
		bool IsValid() const { return Own || Inherited || Native; }
	};
	/** 按变量名找组件，C++ 组件也认对象名（Character 的 Mesh 和 CharacterMesh0 都行） */
	FComponentRef FindComponentRef(UBlueprint* BP, const FString& Name);
	/**
	 * set_component 要改的模板对象。继承来的也能改，只影响这个蓝图：父蓝图的组件取（没有就建）本蓝图的覆盖模板，C++ 组件取本蓝图类默认对象上的那个。
	 * bDryRun 时不建覆盖模板，给现在生效的那个（只用来读和核对值）。类要先编译过
	 */
	UActorComponent* EditableTemplate(UBlueprint* BP, const FString& Name, bool bDryRun, FString& Error);
	/** 加组件：ParentName 空的挂在场景根下面；bAsRoot 才换根（旧根连同它的子组件挂到新根下）。结果写 name、template、parent */
	bool AddComponent(UBlueprint* BP, UClass* Class, const FString& Name, const FString& ParentName, bool bAsRoot, TSharedPtr<FJsonObject>& Res, FString& Error);
	/** 删本蓝图的组件，子组件接到它的上级；旧模板改名让开，免得同名再加时撞上（类不同时引擎会直接崩） */
	bool RemoveComponent(UBlueprint* BP, USCS_Node* N, FString& Error);
	/** 从根节点走不到的组件（最上面的那些）：运行时不会创建 */
	TArray<USCS_Node*> OrphanComponents(const USimpleConstructionScript* SCS);

	/**
	 * 换父类之前的检查。种类不同（控件、动画、Actor……）一律不行；不是原父类的子类时要 bForce，
	 * 会丢的变量和组件写进 Lost（不管让不让换都写）
	 */
	bool CheckReparent(UBlueprint* BP, UClass* Parent, bool bForce, TArray<FString>& Lost, FString& Error);
	void DoReparent(UBlueprint* BP, UClass* Parent);
}
