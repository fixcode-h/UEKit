// 见 UELinkBpComponents.h
#include "UELinkBpComponents.h"
#include "AgentPanelEditorShared.h"

#include "Animation/AnimInstance.h"
#include "Blueprint/UserWidget.h"
#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/InheritableComponentHandler.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "GameFramework/Actor.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "UObject/Class.h"
#include "UObject/Interface.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"

using namespace AgentPanelEd;

namespace UELinkBp
{
	static UActorComponent* NativeComponent(UClass* Class, const FString& Name)
	{
		UObject* Cdo = Class && Class->IsChildOf(AActor::StaticClass()) ? Class->GetDefaultObject() : nullptr;
		// 太长的名字 SafeName 回空：直接做成 FName 引擎会断言
		const FName Key = AgentPanel::SafeName(Name);
		if (!Cdo || Key.IsNone())
		{
			return nullptr;
		}
		if (const FObjectProperty* Prop = FindFProperty<FObjectProperty>(Class, Key))
		{
			UActorComponent* Value = Cast<UActorComponent>(Prop->GetObjectPropertyValue_InContainer(Cdo));
			if (Value && Value->IsIn(Cdo))
			{
				return Value;
			}
		}
		return Cast<UActorComponent>(StaticFindObjectFast(UActorComponent::StaticClass(), Cdo, Key));
	}

	FComponentRef FindComponentRef(UBlueprint* BP, const FString& Name)
	{
		FComponentRef Out;
		const FName Key = AgentPanel::SafeName(Name);
		if (Key.IsNone())
		{
			return Out;
		}
		if (BP->SimpleConstructionScript)
		{
			Out.Own = BP->SimpleConstructionScript->FindSCSNode(Key);
		}
		UClass* Parent = BP->ParentClass;
		for (UClass* C = Parent; C && !Out.IsValid(); C = C->GetSuperClass())
		{
			const UBlueprintGeneratedClass* Gen = Cast<UBlueprintGeneratedClass>(C);
			if (Gen && Gen->SimpleConstructionScript)
			{
				Out.Inherited = Gen->SimpleConstructionScript->FindSCSNode(Key);
			}
		}
		if (!Out.IsValid())
		{
			Out.Native = NativeComponent(Parent, Name);
		}
		return Out;
	}

	UActorComponent* EditableTemplate(UBlueprint* BP, const FString& Name, bool bDryRun, FString& Error)
	{
		const FComponentRef Ref = FindComponentRef(BP, Name);
		UActorComponent* Found = nullptr;
		if (Ref.Own)
		{
			Found = Ref.Own->ComponentTemplate;
		}
		else if (Ref.Inherited)
		{
			UBlueprintGeneratedClass* Gen = Cast<UBlueprintGeneratedClass>(BP->GeneratedClass.Get());
			const FComponentKey Key(Ref.Inherited);
			if (Gen && bDryRun)
			{
				Found = Ref.Inherited->GetActualComponentTemplate(Gen);
			}
			else if (UInheritableComponentHandler* Handler = Gen && Key.IsValid() ? BP->GetInheritableComponentHandler(true) : nullptr)
			{
				Found = Handler->GetOverridenComponentTemplate(Key);
				if (!Found)
				{
					// 引擎建它时没标可撤销，不标的话失败回滚后覆盖模板会留下来
					Handler->SetFlags(RF_Transactional);
					Handler->Modify();
					Found = Handler->CreateOverridenComponentTemplate(Key);
				}
			}
		}
		else if (Ref.Native)
		{
			Found = NativeComponent(BP->GeneratedClass.Get(), Name);
		}
		else
		{
			Error = FString::Printf(TEXT("%s 和它的父类里都没有组件 %s"), *BP->GetName(), *Name);
			return nullptr;
		}
		if (!Found)
		{
			Error = FString::Printf(TEXT("组件 %s 没有可以改的模板对象：先编译这个蓝图再试"), *Name);
		}
		return Found;
	}

	// ---------- 组件树 ----------
	static bool IsSceneNode(const USCS_Node* N)
	{
		return N && N->ComponentTemplate && N->ComponentTemplate->IsA<USceneComponent>();
	}

	/** 这个构造脚本自己的场景根：根节点里第一个没有指定上级的场景组件 */
	static USCS_Node* SceneRootOf(const USimpleConstructionScript* SCS)
	{
		for (USCS_Node* N : SCS->GetRootNodes())
		{
			if (IsSceneNode(N) && N->ParentComponentOrVariableName.IsNone())
			{
				return N;
			}
		}
		return nullptr;
	}

	/** 整个 Actor 的场景根：C++ 父类的、最上层父蓝图的、自己的，按这个顺序 */
	static FComponentRef SceneRoot(UBlueprint* BP)
	{
		FComponentRef Out;
		UClass* Parent = BP->ParentClass;
		const AActor* Cdo = Parent ? Cast<AActor>(Parent->GetDefaultObject()) : nullptr;
		Out.Native = Cdo ? Cdo->GetRootComponent() : nullptr;
		for (UClass* C = Out.Native ? nullptr : Parent; C; C = C->GetSuperClass())
		{
			const UBlueprintGeneratedClass* Gen = Cast<UBlueprintGeneratedClass>(C);
			USCS_Node* Root = Gen && Gen->SimpleConstructionScript ? SceneRootOf(Gen->SimpleConstructionScript) : nullptr;
			if (Root)
			{
				Out.Inherited = Root;
			}
		}
		if (!Out.IsValid() && BP->SimpleConstructionScript)
		{
			Out.Own = SceneRootOf(BP->SimpleConstructionScript);
		}
		return Out;
	}

	/** 在平表里、却从根走不到的全部节点 */
	static TSet<USCS_Node*> UnreachableNodes(const USimpleConstructionScript* SCS)
	{
		TSet<USCS_Node*> Seen;
		TArray<USCS_Node*> Todo(SCS->GetRootNodes());
		while (Todo.Num())
		{
			USCS_Node* N = Todo.Pop();
			if (!N || Seen.Contains(N))
			{
				continue;
			}
			Seen.Add(N);
			for (USCS_Node* Child : N->GetChildNodes())
			{
				Todo.Add(Child);
			}
		}
		TSet<USCS_Node*> Out;
		for (USCS_Node* N : SCS->GetAllNodes())
		{
			if (N && !Seen.Contains(N))
			{
				Out.Add(N);
			}
		}
		return Out;
	}

	TArray<USCS_Node*> OrphanComponents(const USimpleConstructionScript* SCS)
	{
		const TSet<USCS_Node*> Lost = UnreachableNodes(SCS);
		TSet<USCS_Node*> Children;
		for (USCS_Node* N : Lost)
		{
			for (USCS_Node* Child : N->GetChildNodes())
			{
				Children.Add(Child);
			}
		}
		TArray<USCS_Node*> Out;
		for (USCS_Node* N : Lost)
		{
			if (!Children.Contains(N))
			{
				Out.Add(N);
			}
		}
		return Out;
	}

	/** 动完组件树核对一遍：没有新脱落的。有就让这一步失败，整批回滚 */
	static bool CheckTree(const USimpleConstructionScript* SCS, const TSet<USCS_Node*>& LostBefore, FString& Error)
	{
		TArray<FString> Names;
		for (USCS_Node* N : UnreachableNodes(SCS))
		{
			if (!LostBefore.Contains(N))
			{
				Names.Add(N->GetVariableName().ToString());
			}
		}
		if (!Names.Num())
		{
			return true;
		}
		Error = FString::Printf(TEXT("做完以后这些组件从根上脱落了，运行时不会创建：%s"), *FString::Join(Names, TEXT("、")));
		return false;
	}

	/** 本蓝图和子蓝图对继承来的组件的覆盖：父类里少了组件，编译时引擎会清掉对不上的，先记进事务，撤的时候才回得来 */
	static void RecordOverrides(UBlueprint* BP)
	{
		TArray<UBlueprint*> All;
		All.Add(BP);
		TArray<UClass*> Derived;
		if (BP->GeneratedClass)
		{
			GetDerivedClasses(BP->GeneratedClass, Derived, true);
		}
		for (UClass* C : Derived)
		{
			All.Add(UBlueprint::GetBlueprintFromClass(C));
		}
		for (UBlueprint* One : All)
		{
			UInheritableComponentHandler* Handler = One ? One->GetInheritableComponentHandler(false) : nullptr;
			if (Handler && !Handler->IsEmpty())
			{
				Handler->SetFlags(RF_Transactional);
				// 只是记一份，不把子蓝图标成改过
				Handler->Modify(false);
			}
		}
	}

	/** 不用了的组件模板改个别的名字：同名再加组件时不会撞上它。子蓝图里照名字覆盖它的模板一起改 */
	static void RetireTemplate(UBlueprint* BP, UObject* Template, const FString& VarName)
	{
		const FName Old = Template->GetFName();
		const FString Retired = VarName + TEXT("_REMOVED_") + FGuid::NewGuid().ToString();
		Template->Modify();
		Template->Rename(*Retired, nullptr, REN_DontCreateRedirectors);
		TArray<UClass*> Derived;
		if (BP->GeneratedClass)
		{
			GetDerivedClasses(BP->GeneratedClass, Derived, true);
		}
		for (UClass* C : Derived)
		{
			UObject* Copy = Cast<UBlueprintGeneratedClass>(C) ? StaticFindObjectFast(UActorComponent::StaticClass(), C, Old) : nullptr;
			if (Copy)
			{
				Copy->Modify();
				Copy->Rename(*Retired, nullptr, REN_DontCreateRedirectors);
			}
		}
	}

	bool AddComponent(UBlueprint* BP, UClass* Class, const FString& Name, const FString& ParentName, bool bAsRoot, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		USimpleConstructionScript* SCS = BP->SimpleConstructionScript;
		if (!SCS || !BP->GeneratedClass)
		{
			Error = TEXT("这个蓝图不能加组件（父类不是 Actor，或者还没编译出类）");
			return false;
		}
		const bool bScene = Class->IsChildOf(USceneComponent::StaticClass());
		if (bAsRoot && (!bScene || !ParentName.IsEmpty()))
		{
			Error = bScene ? TEXT("asRoot 和 parent 只能给一个") : TEXT("只有场景组件（有位置的）才能当根，去掉 asRoot");
			return false;
		}
		FComponentRef Parent;
		if (!ParentName.IsEmpty())
		{
			Parent = FindComponentRef(BP, ParentName);
			if (!Parent.IsValid())
			{
				Error = FString::Printf(TEXT("%s 和它的父类里都没有组件 %s，不能挂在它下面（outline 看组件树）"), *BP->GetName(), *ParentName);
				return false;
			}
			const USCS_Node* ParentNode = Parent.Own ? Parent.Own : Parent.Inherited;
			if (ParentNode ? !IsSceneNode(ParentNode) : !Parent.Native->IsA<USceneComponent>())
			{
				Error = FString::Printf(TEXT("%s 不是场景组件，下面不能挂东西"), *ParentName);
				return false;
			}
		}
		const FComponentRef Root = SceneRoot(BP);
		if (bAsRoot && (Root.Native || Root.Inherited))
		{
			Error = TEXT("场景根是父类里的，在这个蓝图里换不了：去掉 asRoot，挂在它下面");
			return false;
		}
		if (!Name.IsEmpty())
		{
			// 删过的同名组件的模板可能还留在生成的类下面：同名不同类再建，引擎会直接崩
			const FName TemplateName(*(Name + TEXT("_GEN_VARIABLE")));
			if (UObject* Residual = StaticFindObjectFast(UObject::StaticClass(), BP->GeneratedClass.Get(), TemplateName))
			{
				const USCS_Node* DefaultRoot = SCS->GetDefaultSceneRootNode();
				bool bUsed = DefaultRoot && DefaultRoot->ComponentTemplate.Get() == Residual;
				for (const USCS_Node* N : SCS->GetAllNodes())
				{
					bUsed = bUsed || (N && N->ComponentTemplate.Get() == Residual);
				}
				if (bUsed)
				{
					Error = FString::Printf(TEXT("组件名 %s 对应的模板还有别的组件在用，换一个名字"), *Name);
					return false;
				}
				RetireTemplate(BP, Residual, Name);
			}
		}

		const TSet<USCS_Node*> LostBefore = UnreachableNodes(SCS);
		SCS->Modify();
		USCS_Node* N = SCS->CreateNode(Class, Name.IsEmpty() ? FName() : FName(*Name));
		if (!N || !N->ComponentTemplate)
		{
			Error = FString::Printf(TEXT("组件 %s 没建出来"), *Class->GetName());
			return false;
		}
		if (!Name.IsEmpty() && N->GetVariableName() != FName(*Name))
		{
			Error = FString::Printf(TEXT("编辑器不接受组件名 %s（会变成 %s），换一个名字"), *Name, *N->GetVariableName().ToString());
			return false;
		}

		// 没写 parent 时和编辑器的「添加组件」一样挂到场景根下面。直接 AddNode 会把 DefaultSceneRoot 挤掉，它下面的组件全部脱落
		const FComponentRef Under = (Parent.IsValid() || bAsRoot || !bScene) ? Parent : Root;
		FString UnderName;
		if (!bScene)
		{
			SCS->AddNode(N);
			if (Parent.IsValid())
			{
				Res->SetStringField(TEXT("note"), FString::Printf(TEXT("%s 不是场景组件，没有挂接关系，parent 没有用上"), *Class->GetName()));
			}
		}
		else if (bAsRoot)
		{
			USCS_Node* OldRoot = Root.Own;
			if (OldRoot && OldRoot == SCS->GetDefaultSceneRootNode())
			{
				// 引擎自动给的根在有了别的根以后会被拿掉，先把它的子组件接过来
				OldRoot->Modify();
				const TArray<USCS_Node*> Kids(OldRoot->GetChildNodes());
				for (USCS_Node* Kid : Kids)
				{
					if (Kid)
					{
						SCS->RemoveNode(Kid, false);
						N->AddChildNode(Kid, true);
					}
				}
				SCS->AddNode(N);
			}
			else if (OldRoot)
			{
				OldRoot->Modify();
				SCS->RemoveNode(OldRoot, false);
				SCS->AddNode(N);
				N->AddChildNode(OldRoot, true);
			}
			else
			{
				SCS->AddNode(N);
			}
		}
		else if (Under.Own)
		{
			Under.Own->Modify();
			Under.Own->AddChildNode(N, true);
			UnderName = Under.Own->GetVariableName().ToString();
		}
		else if (Under.Inherited)
		{
			N->SetParent(Under.Inherited);
			SCS->AddNode(N);
			UnderName = Under.Inherited->GetVariableName().ToString();
		}
		else if (const USceneComponent* NativeParent = Cast<USceneComponent>(Under.Native))
		{
			N->SetParent(NativeParent);
			SCS->AddNode(N);
			UnderName = NativeParent->GetName();
		}
		else
		{
			SCS->AddNode(N);
		}
		if (!SCS->GetAllNodes().Contains(N))
		{
			Error = FString::Printf(TEXT("组件 %s 没挂到组件树上"), *N->GetVariableName().ToString());
			return false;
		}
		if (!CheckTree(SCS, LostBefore, Error))
		{
			return false;
		}
		Res->SetStringField(TEXT("name"), N->GetVariableName().ToString());
		Res->SetStringField(TEXT("template"), N->ComponentTemplate->GetPathName());
		if (!UnderName.IsEmpty())
		{
			Res->SetStringField(TEXT("parent"), UnderName);
		}
		return true;
	}

	bool RemoveComponent(UBlueprint* BP, USCS_Node* N, FString& Error)
	{
		USimpleConstructionScript* SCS = BP->SimpleConstructionScript;
		if (!SCS || !N)
		{
			Error = TEXT("这个蓝图没有组件树");
			return false;
		}
		if (N == SCS->GetDefaultSceneRootNode())
		{
			Error = FString::Printf(TEXT("%s 是引擎自动给的场景根，不能删：想换根就 add_component 带 asRoot:true"), *N->GetVariableName().ToString());
			return false;
		}
		const TSet<USCS_Node*> LostBefore = UnreachableNodes(SCS);
		const FString VarName = N->GetVariableName().ToString();
		RecordOverrides(BP);
		SCS->Modify();
		N->Modify();
		for (USCS_Node* Child : N->GetChildNodes())
		{
			if (Child)
			{
				Child->Modify();
			}
		}
		if (!SCS->GetRootNodes().Contains(N) && !SCS->FindParentNode(N))
		{
			// 本来就脱落了的：引擎删节点时默认它有上级，没有会断言，先接回根下面再删
			USCS_Node* Root = SceneRootOf(SCS);
			if (Root)
			{
				Root->Modify();
				Root->AddChildNode(N, false);
			}
			else
			{
				SCS->AddNode(N);
			}
		}
		SCS->RemoveNodeAndPromoteChildren(N);
		if (N->ComponentTemplate)
		{
			RetireTemplate(BP, N->ComponentTemplate, VarName);
		}
		return CheckTree(SCS, LostBefore, Error);
	}

	// ---------- 换父类 ----------
	/** 编译器按这几种类强转蓝图和默认对象，换到别的种类会断言（编辑器直接崩）；其他的回 nullptr */
	static const TCHAR* FamilyOf(const UClass* C)
	{
		if (C->IsChildOf(UUserWidget::StaticClass()))
		{
			return TEXT("控件");
		}
		if (C->IsChildOf(UAnimInstance::StaticClass()))
		{
			return TEXT("动画蓝图");
		}
		if (C->IsChildOf(AActor::StaticClass()))
		{
			return TEXT("Actor");
		}
		if (C->IsChildOf(UActorComponent::StaticClass()))
		{
			return TEXT("组件");
		}
		if (C->IsChildOf(UInterface::StaticClass()))
		{
			return TEXT("接口");
		}
		if (C->IsChildOf(UBlueprintFunctionLibrary::StaticClass()))
		{
			return TEXT("函数库");
		}
		return nullptr;
	}

	bool CheckReparent(UBlueprint* BP, UClass* Parent, bool bForce, TArray<FString>& Lost, FString& Error)
	{
		if (BP->BlueprintType == BPTYPE_MacroLibrary || BP->BlueprintType == BPTYPE_Interface || BP->BlueprintType == BPTYPE_LevelScript || BP->BlueprintType == BPTYPE_FunctionLibrary)
		{
			Error = FString::Printf(TEXT("%s 是函数库、宏库、接口或关卡蓝图，不能换父类"), *BP->GetName());
			return false;
		}
		UClass* Old = BP->ParentClass;
		if (!Old && BP->GeneratedClass)
		{
			Old = BP->GeneratedClass->GetSuperClass();
		}
		if (!Old)
		{
			if (BP->GetClass() != UBlueprint::StaticClass() || (BP->SimpleConstructionScript != nullptr) != Parent->IsChildOf(AActor::StaticClass()))
			{
				Error = FString::Printf(TEXT("%s 原来的父类已经找不到了，看不出 %s 和它是不是同一种类，不能换"), *BP->GetName(), *Parent->GetName());
				return false;
			}
			if (!bForce)
			{
				Error = FString::Printf(TEXT("%s 原来的父类已经找不到了，继承来的变量和组件会丢哪些看不出来。确认要换就带 force:true"), *BP->GetName());
				return false;
			}
			return true;
		}
		const TCHAR* OldKind = FamilyOf(Old);
		const TCHAR* NewKind = FamilyOf(Parent);
		if (OldKind != NewKind && (!OldKind || !NewKind || FCString::Strcmp(OldKind, NewKind) != 0))
		{
			Error = FString::Printf(TEXT("%s 是%s，%s 是%s，种类对不上，不能当它的父类（强行换会让编辑器崩溃）"), *Old->GetName(), OldKind ? OldKind : TEXT("普通对象"), *Parent->GetName(), NewKind ? NewKind : TEXT("普通对象"));
			return false;
		}
		if (Parent->IsChildOf(Old))
		{
			return true;
		}
		if (BP->GetClass() != UBlueprint::StaticClass())
		{
			// 技能、控制绑定这类有自己资源类型的蓝图，编译器也按自己的基类强转：两个父类至少要有一个比 UObject 具体的共同祖先
			const UClass* Common = Old;
			while (Common && !Parent->IsChildOf(Common))
			{
				Common = Common->GetSuperClass();
			}
			if (!Common || Common == UObject::StaticClass())
			{
				Error = FString::Printf(TEXT("%s（%s）只能用它那一类的父类，%s 和原来的 %s 没有关系"), *BP->GetName(), *BP->GetClass()->GetName(), *Parent->GetName(), *Old->GetName());
				return false;
			}
		}
		for (TFieldIterator<FProperty> It(Old); It; ++It)
		{
			const UClass* Owner = It->GetOwnerClass();
			if (!Owner || Parent->IsChildOf(Owner) || !It->HasAnyPropertyFlags(CPF_Edit | CPF_BlueprintVisible | CPF_BlueprintAssignable))
			{
				continue;
			}
			const FProperty* Same = FindFProperty<FProperty>(Parent, It->GetFName());
			if (Same && Same->SameType(*It))
			{
				continue;
			}
			const FObjectProperty* Obj = CastField<FObjectProperty>(*It);
			const bool bComponent = Obj && Obj->PropertyClass && Obj->PropertyClass->IsChildOf(UActorComponent::StaticClass());
			Lost.Add(FString::Printf(TEXT("%s %s"), bComponent ? TEXT("组件") : TEXT("变量"), *It->GetName()));
		}
		if (bForce)
		{
			return true;
		}
		TArray<FString> Shown(Lost);
		if (Shown.Num() > 40)
		{
			Shown.SetNum(40);
			Shown.Add(FString::Printf(TEXT("等 %d 个"), Lost.Num()));
		}
		Error = FString::Printf(TEXT("%s 不是原来父类 %s 的子类，换过去%s%s；用到父类函数、事件的节点也可能失效。确认要换就带 force:true"), *Parent->GetName(), *Old->GetName(), Shown.Num() ? TEXT("会丢这些继承来的成员和给它们设过的值：") : TEXT("没有会丢的变量和组件"), *FString::Join(Shown, TEXT("、")));
		return false;
	}

	void DoReparent(UBlueprint* BP, UClass* Parent)
	{
		BP->Modify();
		RecordOverrides(BP);
		// 换父类会重建节点引脚、重选场景根：都先记进事务，撤的时候才回得来
		USimpleConstructionScript* SCS = BP->SimpleConstructionScript;
		if (SCS)
		{
			SCS->Modify();
			for (USCS_Node* N : SCS->GetAllNodes())
			{
				if (N)
				{
					N->Modify();
				}
			}
		}
		for (UEdGraph* G : AllGraphs(BP))
		{
			if (!G)
			{
				continue;
			}
			G->Modify();
			for (UEdGraphNode* N : G->Nodes)
			{
				if (N)
				{
					N->Modify();
				}
			}
		}
		BP->ParentClass = Parent;
		if (SCS)
		{
			SCS->ValidateSceneRootNodes();
		}
		FBlueprintEditorUtils::RefreshAllNodes(BP);
	}
}
