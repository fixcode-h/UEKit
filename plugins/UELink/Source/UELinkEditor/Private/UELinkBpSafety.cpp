// 见 UELinkBpSafety.h
#include "UELinkBpSafety.h"
#include "AgentPanelEditorShared.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/MemberReference.h"
#include "K2Node_BaseMCDelegate.h"
#include "K2Node_CallFunction.h"
#include "K2Node_ComponentBoundEvent.h"
#include "K2Node_CreateDelegate.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_FunctionResult.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_Variable.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/Kismet2NameValidators.h"
#include "UObject/Class.h"
#include "UObject/UObjectHash.h"

using namespace AgentPanelEd;

namespace UELinkBp
{
	// ---------- 名字 ----------
	bool CheckNameText(const FString& Name, FString& Error)
	{
		if (Name.TrimStartAndEnd().IsEmpty())
		{
			Error = TEXT("没有给名字（name / rename）");
			return false;
		}
		if (Name != Name.TrimStartAndEnd())
		{
			Error = FString::Printf(TEXT("名字「%s」首尾有空格"), *Name.Left(200));
			return false;
		}
		// 太长的名字做成 FName 引擎会直接断言；这么长多半是把别的内容填到了名字里
		if (Name.Len() > 200)
		{
			Error = FString::Printf(TEXT("名字太长了（%d 字，最多 200）：%s…"), Name.Len(), *Name.Left(60));
			return false;
		}
		for (const TCHAR C : Name)
		{
			// 点、冒号、斜杠是对象路径的分隔符，引号和逗号会让默认值文本读错；空格、问号这类编辑器里也能用，不拦
			if (C < 32 || FCString::Strchr(TEXT("\"',./\\:|"), C))
			{
				Error = FString::Printf(TEXT("名字「%s」里有不能用的字符：不能有引号、逗号、点、冒号、斜杠、竖线和换行"), *Name);
				return false;
			}
		}
		return true;
	}

	bool CheckNewName(UBlueprint* BP, const FString& New, const FName Old, FString& Error)
	{
		if (!CheckNameText(New, Error))
		{
			return false;
		}
		FKismetNameValidator Validator(BP, Old);
		switch (Validator.IsValid(New, false))
		{
		case EValidatorResult::Ok:
		case EValidatorResult::ExistingName:
			return true;
		case EValidatorResult::EmptyName:
			Error = TEXT("名字是空的");
			return false;
		case EValidatorResult::TooLong:
			Error = FString::Printf(TEXT("名字「%s」太长了"), *New.Left(120));
			return false;
		case EValidatorResult::ContainsInvalidCharacters:
			Error = FString::Printf(TEXT("名字「%s」里有编辑器不认的字符"), *New);
			return false;
		default:
			Error = FString::Printf(TEXT("%s 这个名字已经有人用了（本蓝图或父类的变量、函数、组件、事件），换一个"), *New);
			return false;
		}
	}

	// ---------- 图和节点 ----------
	bool CheckGraphEditable(UBlueprint* BP, UEdGraph* G, FString& Error)
	{
		if (BP->DelegateSignatureGraphs.Contains(G))
		{
			Error = FString::Printf(TEXT("%s 是事件分发器的签名图，不能在里面改：改了签名，所有绑定它的地方都会报错"), *G->GetName());
			return false;
		}
		if (FBlueprintEditorUtils::IsGraphReadOnly(G))
		{
			Error = FString::Printf(TEXT("图 %s 是只读的（接口蓝图、数学表达式这类），不能改里面的节点"), *G->GetName());
			return false;
		}
		return true;
	}

	bool CheckNodeClass(const UClass* NodeClass, const UEdGraph* G, FString& Error)
	{
		const UEdGraphSchema* Schema = G->GetSchema();
		const UEdGraphNode* Def = NodeClass ? Cast<UEdGraphNode>(NodeClass->GetDefaultObject()) : nullptr;
		if (!Def || !Schema || !Def->CanCreateUnderSpecifiedSchema(Schema))
		{
			Error = FString::Printf(TEXT("%s 不是给图 %s 这种图用的，放不进去（动画、材质、AI 的节点只能放在各自的图里）"), NodeClass ? *NodeClass->GetName() : TEXT("这个节点"), *G->GetName());
			return false;
		}
		return true;
	}

	bool CheckPlaced(UEdGraphNode* N, UEdGraph* G, FString& Error)
	{
		if (N->IsCompatibleWithGraph(G))
		{
			return true;
		}
		Error = FString::Printf(TEXT("%s 不能放进图 %s：事件只能放在事件图里，延迟节点不能放在函数里"), *NodeTitle(N), *G->GetName());
		N->BreakAllNodeLinks();
		G->RemoveNode(N);
		return false;
	}

	bool CheckCallable(const UFunction* F, const UEdGraph* G, FString& Error)
	{
		if (!UEdGraphSchema_K2::CanUserKismetCallFunction(F))
		{
			Error = FString::Printf(TEXT("%s 不能在蓝图里直接调（没有开放给蓝图、已经弃用，或只给引擎内部用）：用 node_search 找对应的节点"), *F->GetName());
			return false;
		}
		const UEdGraphSchema_K2* K2 = Cast<UEdGraphSchema_K2>(G->GetSchema());
		if (!K2)
		{
			Error = FString::Printf(TEXT("图 %s 不是蓝图图表，放不了函数调用"), *G->GetName());
			return false;
		}
		const EGraphType Kind = K2->GetGraphType(G);
		if (F->HasMetaData(FBlueprintMetadata::MD_Latent) && Kind != GT_Ubergraph && Kind != GT_Macro)
		{
			Error = FString::Printf(TEXT("%s 是要等一段时间的延迟节点，只能放在事件图里，不能放进 %s"), *F->GetName(), *G->GetName());
			return false;
		}
		if (!F->HasAnyFunctionFlags(FUNC_BlueprintPure | FUNC_Const) && !K2->DoesGraphSupportImpureFunctions(G))
		{
			Error = FString::Printf(TEXT("图 %s 里只能调纯函数，%s 会改东西"), *G->GetName(), *F->GetName());
			return false;
		}
		return true;
	}

	UFunction* DeclaredFunction(UFunction* F)
	{
		while (F && F->GetSuperFunction())
		{
			F = F->GetSuperFunction();
		}
		return F;
	}

	// ---------- 连线 ----------
	FString PinRef(const UEdGraphPin* Pin)
	{
		return FString::Printf(TEXT("%s.%s"), *NodeId(Pin->GetOwningNodeUnchecked()), *Pin->PinName.ToString());
	}

	static TSharedPtr<FJsonValue> UELinkLinkJson(const FString& From, const FString& To)
	{
		const TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("from"), From);
		O->SetStringField(TEXT("to"), To);
		return JObj(O);
	}

	/** 从 Start 顺着执行线往后走，能不能到 Want；Except 是马上要被顶掉的那个输出，不从它走 */
	static bool ExecReaches(UEdGraphNode* Start, const UEdGraphNode* Want, const UEdGraphPin* Except)
	{
		TSet<UEdGraphNode*> Seen;
		TArray<UEdGraphNode*> Todo;
		Todo.Add(Start);
		while (Todo.Num())
		{
			UEdGraphNode* N = Todo.Pop();
			if (!N || Seen.Contains(N))
			{
				continue;
			}
			if (N == Want)
			{
				return true;
			}
			Seen.Add(N);
			for (const UEdGraphPin* P : N->Pins)
			{
				if (!P || P == Except || P->Direction != EGPD_Output || !IsExec(P))
				{
					continue;
				}
				for (const UEdGraphPin* L : P->LinkedTo)
				{
					if (L)
					{
						Todo.Add(L->GetOwningNodeUnchecked());
					}
				}
			}
		}
		return false;
	}

	/** 连线前记下引脚原来接着谁。只记节点和引脚名：有的节点连上线会重建引脚，旧指针就失效了 */
	struct FUELinkOldLink
	{
		UEdGraphNode* Mine = nullptr;
		FName MyPin;
		EEdGraphPinDirection MyDir = EGPD_Input;
		UEdGraphNode* Other = nullptr;
		FName OtherPin;
		FString From;
		FString To;
	};

	static void CollectLinks(UEdGraphPin* Pin, TArray<FUELinkOldLink>& Out)
	{
		for (UEdGraphPin* L : Pin->LinkedTo)
		{
			if (!L || !L->GetOwningNodeUnchecked())
			{
				continue;
			}
			FUELinkOldLink O;
			O.Mine = Pin->GetOwningNode();
			O.MyPin = Pin->PinName;
			O.MyDir = Pin->Direction;
			O.Other = L->GetOwningNode();
			O.OtherPin = L->PinName;
			O.From = PinRef(Pin->Direction == EGPD_Output ? Pin : L);
			O.To = PinRef(Pin->Direction == EGPD_Output ? L : Pin);
			Out.Add(O);
		}
	}

	TArray<TSharedPtr<FJsonValue>> LinksOf(UEdGraphPin* Pin)
	{
		TArray<FUELinkOldLink> Links;
		CollectLinks(Pin, Links);
		TArray<TSharedPtr<FJsonValue>> Out;
		for (const FUELinkOldLink& O : Links)
		{
			Out.Add(UELinkLinkJson(O.From, O.To));
		}
		return Out;
	}

	bool ConnectPins(UEdGraphPin* From, UEdGraphPin* To, bool bReplace, const TSet<const UEdGraphNode*>& FreshEntries, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		UEdGraphNode* NodeA = From->GetOwningNode();
		UEdGraphNode* NodeB = To->GetOwningNode();
		if (NodeA->GetGraph() != NodeB->GetGraph())
		{
			Error = TEXT("两个引脚不在同一张图里，不能连");
			return false;
		}
		if (From->LinkedTo.Contains(To))
		{
			Res->SetBoolField(TEXT("unchanged"), true);
			return true;
		}
		const FString Label = PinRef(From) + TEXT(" → ") + PinRef(To);
		const UEdGraphSchema* Schema = NodeA->GetSchema();
		// 和手动拖线同一个判断：不让连时把编辑器给的原因原样返回
		const FPinConnectionResponse Response = Schema->CanCreateConnection(From, To);
		if (Response.Response == CONNECT_RESPONSE_DISALLOW)
		{
			Error = FString::Printf(TEXT("%s 连不上：%s"), *Label, *Response.Message.ToString());
			return false;
		}
		// 执行输出只能接一处，编辑器的做法是悄悄断掉原来那根再连
		const bool bBreakA = Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_A || Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_AB;
		const bool bBreakB = Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_B || Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_AB;
		UEdGraphPin* const Ends[2] = { From, To };
		const bool Breaks[2] = { bBreakA, bBreakB };
		for (int32 i = 0; i < 2 && !bReplace; ++i)
		{
			UEdGraphPin* Mine = Ends[i];
			if (!Breaks[i] || !IsExec(Mine))
			{
				continue;
			}
			UEdGraphNode* NewSide = Ends[1 - i]->GetOwningNode();
			for (UEdGraphPin* L : Mine->LinkedTo)
			{
				UEdGraphNode* Old = L ? L->GetOwningNodeUnchecked() : nullptr;
				if (!Old || (FreshEntries.Contains(Mine->GetOwningNode()) && Old->IsA<UK2Node_FunctionResult>()))
				{
					continue;
				}
				if (Mine->Direction == EGPD_Output && ExecReaches(NewSide, Old, Mine))
				{
					continue;
				}
				Error = FString::Printf(TEXT("%s 现在连着 %s（%s），直接连会断掉它，后面那段就没人执行了。要接在后面：从那条链的末尾连；要插在中间：先把新节点的输出接到 %s，再连这一根；确实不要原来那段才带 replace:true"), *PinRef(Mine), *NodeTitle(Old), *PinRef(L), *PinRef(L));
				return false;
			}
		}
		TArray<FUELinkOldLink> Before;
		CollectLinks(From, Before);
		CollectLinks(To, Before);
		NodeA->Modify();
		NodeB->Modify();
		if (!Schema->TryCreateConnection(From, To))
		{
			Error = FString::Printf(TEXT("%s 没连上：%s"), *Label, *Response.Message.ToString());
			return false;
		}
		TArray<TSharedPtr<FJsonValue>> Broke;
		for (const FUELinkOldLink& O : Before)
		{
			const UEdGraphPin* Now = O.Mine->FindPin(O.MyPin, O.MyDir);
			const bool bStill = Now && Now->LinkedTo.ContainsByPredicate([&O](const UEdGraphPin* L) { return L && L->GetOwningNodeUnchecked() == O.Other && L->PinName == O.OtherPin; });
			if (!bStill)
			{
				Broke.Add(UELinkLinkJson(O.From, O.To));
			}
		}
		if (Broke.Num())
		{
			Res->SetArrayField(TEXT("broke"), Broke);
		}
		if (Response.Response == CONNECT_RESPONSE_MAKE_WITH_CONVERSION_NODE || Response.Response == CONNECT_RESPONSE_MAKE_WITH_PROMOTION)
		{
			// 类型不完全一样时编辑器会自动插转换节点，告诉 Agent 图里多了东西
			Res->SetStringField(TEXT("note"), Response.Message.ToString());
		}
		return true;
	}

	// ---------- 谁在用 ----------
	static UClass* UELinkScopeClass(const UBlueprint* BP)
	{
		return BP->SkeletonGeneratedClass ? BP->SkeletonGeneratedClass.Get() : BP->GeneratedClass.Get();
	}

	static bool IsClassOf(const UClass* C, const UBlueprint* BP)
	{
		const UClass* Gen = BP->GeneratedClass.Get();
		const UClass* Skel = BP->SkeletonGeneratedClass.Get();
		return C && ((Gen && C->IsChildOf(Gen)) || (Skel && C->IsChildOf(Skel)));
	}

	static bool RefersTo(const FMemberReference& Ref, const FName Name, const UBlueprint* In, const UBlueprint* BP)
	{
		return Ref.GetMemberName() == Name && !Ref.IsLocalScope() && IsClassOf(Ref.GetMemberParentClass(UELinkScopeClass(In)), BP);
	}

	static bool UsesMember(const UEdGraphNode* N, const FName Name, const UBlueprint* In, const UBlueprint* BP)
	{
		if (const UK2Node_Variable* Variable = Cast<UK2Node_Variable>(N))
		{
			return RefersTo(Variable->VariableReference, Name, In, BP);
		}
		if (const UK2Node_BaseMCDelegate* Delegate = Cast<UK2Node_BaseMCDelegate>(N))
		{
			return RefersTo(Delegate->DelegateReference, Name, In, BP);
		}
		if (const UK2Node_ComponentBoundEvent* Bound = Cast<UK2Node_ComponentBoundEvent>(N))
		{
			return Bound->ComponentPropertyName == Name && IsClassOf(UELinkScopeClass(In), BP);
		}
		return false;
	}

	static bool UsesFunction(const UEdGraphNode* N, const FName Name, const UBlueprint* In, const UBlueprint* BP)
	{
		if (const UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(N))
		{
			return RefersTo(Call->FunctionReference, Name, In, BP);
		}
		if (const UK2Node_CreateDelegate* Create = Cast<UK2Node_CreateDelegate>(N))
		{
			return In == BP && Create->GetFunctionName() == Name;
		}
		// 子蓝图重写了它：父类里没了以后，重写的事件变成没人触发，重写的函数编不过
		if (In == BP)
		{
			return false;
		}
		if (const UK2Node_Event* Event = Cast<UK2Node_Event>(N))
		{
			return Event->bOverrideFunction && RefersTo(Event->EventReference, Name, In, BP);
		}
		const UK2Node_FunctionEntry* Entry = Cast<UK2Node_FunctionEntry>(N);
		return Entry && RefersTo(Entry->FunctionReference, Name, In, BP);
	}

	static bool UsesMacro(const UEdGraphNode* N, const UEdGraph* G)
	{
		const UK2Node_MacroInstance* Macro = Cast<UK2Node_MacroInstance>(N);
		return Macro && Macro->GetMacroGraph() == G;
	}

	/** 本蓝图和用到它的已加载蓝图都扫一遍。Skip 图里的不算（函数自己递归调自己） */
	static FUses CollectUses(UBlueprint* BP, const UEdGraph* Skip, TFunctionRef<bool(const UEdGraphNode* N, const UBlueprint* In)> Match)
	{
		FUses Out;
		TArray<UBlueprint*> All;
		FBlueprintEditorUtils::GetDependentBlueprints(BP, All);
		// 子蓝图能用父类的全部成员，引擎的「依赖它的蓝图」不一定列出来
		TArray<UClass*> Derived;
		if (BP->GeneratedClass)
		{
			GetDerivedClasses(BP->GeneratedClass, Derived, true);
		}
		for (UClass* C : Derived)
		{
			if (UBlueprint* Child = UBlueprint::GetBlueprintFromClass(C))
			{
				All.AddUnique(Child);
			}
		}
		All.Remove(BP);
		All.Insert(BP, 0);
		for (UBlueprint* In : All)
		{
			if (!In)
			{
				continue;
			}
			for (UEdGraph* G : AllGraphs(In))
			{
				if (!G || (Skip && (G == Skip || G->IsIn(Skip))))
				{
					continue;
				}
				for (UEdGraphNode* N : G->Nodes)
				{
					if (!N || !Match(N, In))
					{
						continue;
					}
					if (In == BP)
					{
						Out.Mine.AddUnique(N);
					}
					else
					{
						Out.Others.Add(FString::Printf(TEXT("%s 的 %s %s %s"), *In->GetOutermost()->GetName(), *G->GetName(), *NodeId(N), *NodeTitle(N)));
					}
				}
			}
		}
		return Out;
	}

	FUses MemberUses(UBlueprint* BP, const FName Name)
	{
		return CollectUses(BP, nullptr, [BP, Name](const UEdGraphNode* N, const UBlueprint* In) { return UsesMember(N, Name, In, BP); });
	}

	FUses GraphUses(UBlueprint* BP, UEdGraph* G)
	{
		if (BP->MacroGraphs.Contains(G))
		{
			return CollectUses(BP, G, [G](const UEdGraphNode* N, const UBlueprint* In) { return UsesMacro(N, G); });
		}
		return CollectUses(BP, G, [BP, G](const UEdGraphNode* N, const UBlueprint* In) { return UsesFunction(N, G->GetFName(), In, BP); });
	}

	FUses EventUses(UBlueprint* BP, const FName Name)
	{
		if (BP->ParentClass && BP->ParentClass->FindFunctionByName(Name))
		{
			return FUses();
		}
		return CollectUses(BP, nullptr, [BP, Name](const UEdGraphNode* N, const UBlueprint* In) { return UsesFunction(N, Name, In, BP); });
	}

	TArray<FString> FUses::Lines() const
	{
		TArray<FString> Out;
		for (const UEdGraphNode* N : Mine)
		{
			Out.Add(FString::Printf(TEXT("%s %s %s"), N->GetGraph() ? *N->GetGraph()->GetName() : TEXT("?"), *NodeId(N), *NodeTitle(N)));
		}
		Out.Append(Others);
		return Out;
	}

	FString FUses::Text() const
	{
		TArray<FString> All = Lines();
		const int32 Total = All.Num();
		if (Total > 20)
		{
			All.SetNum(20);
			return FString::Join(All, TEXT("；")) + FString::Printf(TEXT("；等 %d 处"), Total);
		}
		return FString::Join(All, TEXT("；"));
	}

	FString Downstream(const UEdGraphNode* N, const TSet<const UEdGraphNode*>& Group)
	{
		TArray<FString> Lines;
		for (const UEdGraphPin* P : N->Pins)
		{
			if (!P || P->Direction != EGPD_Output)
			{
				continue;
			}
			for (const UEdGraphPin* L : P->LinkedTo)
			{
				const UEdGraphNode* Other = L ? L->GetOwningNodeUnchecked() : nullptr;
				if (Other && Other != N && !Group.Contains(Other) && Lines.Num() < 20)
				{
					Lines.Add(FString::Printf(TEXT("%s → %s（%s）"), *P->PinName.ToString(), *PinRef(L), *NodeTitle(Other)));
				}
			}
		}
		return FString::Join(Lines, TEXT("；"));
	}

	void RemoveHealed(UBlueprint* BP, UEdGraphNode* N)
	{
		struct FEnd
		{
			UEdGraphNode* Node;
			FName Pin;
		};
		UEdGraphPin* In = nullptr;
		UEdGraphPin* OutPin = nullptr;
		int32 Ins = 0;
		int32 Outs = 0;
		for (UEdGraphPin* P : N->Pins)
		{
			if (!P || !IsExec(P))
			{
				continue;
			}
			if (P->Direction == EGPD_Input)
			{
				In = P;
				++Ins;
			}
			else
			{
				OutPin = P;
				++Outs;
			}
		}
		TArray<FEnd> Before;
		FEnd After = { nullptr, NAME_None };
		// 分支、序列这种一进多出的不替用户猜接哪一条，断开的线在结果里列出来
		if (Ins == 1 && Outs == 1 && OutPin->LinkedTo.Num() == 1 && OutPin->LinkedTo[0])
		{
			After = { OutPin->LinkedTo[0]->GetOwningNode(), OutPin->LinkedTo[0]->PinName };
			for (const UEdGraphPin* L : In->LinkedTo)
			{
				if (L && L->GetOwningNodeUnchecked() && L->GetOwningNodeUnchecked() != N)
				{
					Before.Add({ L->GetOwningNode(), L->PinName });
				}
			}
		}
		for (const UEdGraphPin* P : N->Pins)
		{
			if (!P)
			{
				continue;
			}
			for (const UEdGraphPin* L : P->LinkedTo)
			{
				if (L && L->GetOwningNodeUnchecked())
				{
					L->GetOwningNode()->Modify();
				}
			}
		}
		N->Modify();
		FBlueprintEditorUtils::RemoveNode(BP, N, true);
		if (!After.Node || After.Node == N)
		{
			return;
		}
		for (const FEnd& B : Before)
		{
			UEdGraphPin* A = B.Node->FindPin(B.Pin, EGPD_Output);
			UEdGraphPin* C = After.Node->FindPin(After.Pin, EGPD_Input);
			if (A && C && !A->LinkedTo.Num() && A->GetSchema())
			{
				A->GetSchema()->TryCreateConnection(A, C);
			}
		}
	}

	// ---------- 前后对比 ----------
	FGraphShot::FGraphShot(UBlueprint* BP, const UEdGraph* Skip, const UEdGraph* InOnly)
		: Only(InOnly)
	{
		for (UEdGraph* G : AllGraphs(BP))
		{
			if (!G || (Only && G != Only) || (Skip && (G == Skip || G->IsIn(Skip))))
			{
				continue;
			}
			for (const UEdGraphNode* N : G->Nodes)
			{
				if (!N)
				{
					continue;
				}
				FShotNode& Info = Nodes.Add(N);
				Info.Graph = G->GetName();
				Info.Id = NodeId(N);
				Info.Title = NodeTitle(N);
				for (const UEdGraphPin* P : N->Pins)
				{
					if (!P || P->Direction != EGPD_Output)
					{
						continue;
					}
					for (const UEdGraphPin* L : P->LinkedTo)
					{
						if (!L || !L->GetOwningNodeUnchecked())
						{
							continue;
						}
						FShotLink Link;
						Link.A = N;
						Link.B = L->GetOwningNodeUnchecked();
						Link.From = PinRef(P);
						Link.To = PinRef(L);
						// 键里带完整 guid：结果里用的 8 位短 id 在大蓝图里可能撞
						Links.Add(FString::Printf(TEXT("%s.%s>%s.%s"), *N->NodeGuid.ToString(), *P->PinName.ToString(), *Link.B->NodeGuid.ToString(), *L->PinName.ToString()), Link);
					}
				}
			}
		}
	}

	void FGraphShot::Report(UBlueprint* BP, TSharedPtr<FJsonObject>& Res) const
	{
		constexpr int32 GShotMax = 60;
		const FGraphShot Now(BP, nullptr, Only);
		TArray<TSharedPtr<FJsonValue>> Removed;
		TArray<TSharedPtr<FJsonValue>> Broken;
		TArray<TSharedPtr<FJsonValue>> Joined;
		for (const TPair<const UEdGraphNode*, FShotNode>& Pair : Nodes)
		{
			if (!Now.Nodes.Contains(Pair.Key) && Removed.Num() < GShotMax)
			{
				const TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
				O->SetStringField(TEXT("graph"), Pair.Value.Graph);
				O->SetStringField(TEXT("node"), Pair.Value.Id);
				O->SetStringField(TEXT("title"), Pair.Value.Title);
				Removed.Add(JObj(O));
			}
		}
		for (const TPair<FString, FShotLink>& Pair : Links)
		{
			// 两头都删了的线不用说
			if (!Now.Links.Contains(Pair.Key) && (Now.Nodes.Contains(Pair.Value.A) || Now.Nodes.Contains(Pair.Value.B)) && Broken.Num() < GShotMax)
			{
				Broken.Add(UELinkLinkJson(Pair.Value.From, Pair.Value.To));
			}
		}
		for (const TPair<FString, FShotLink>& Pair : Now.Links)
		{
			if (!Links.Contains(Pair.Key) && Nodes.Contains(Pair.Value.A) && Nodes.Contains(Pair.Value.B) && Joined.Num() < GShotMax)
			{
				Joined.Add(UELinkLinkJson(Pair.Value.From, Pair.Value.To));
			}
		}
		if (Removed.Num())
		{
			Res->SetArrayField(TEXT("removedNodes"), Removed);
		}
		if (Broken.Num())
		{
			Res->SetArrayField(TEXT("brokenLinks"), Broken);
		}
		if (Joined.Num())
		{
			Res->SetArrayField(TEXT("reconnected"), Joined);
		}
	}
}
