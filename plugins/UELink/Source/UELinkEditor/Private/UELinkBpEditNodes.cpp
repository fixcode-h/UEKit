// bp.edit 的节点和连线操作（说明见 UELinkBpEdit.h）
#include "UELinkBpEdit.h"
#include "AgentPanelBridgeUtil.h"
#include "AgentPanelEditorShared.h"
#include "UELinkBpPins.h"
#include "UELinkBpSafety.h"
#include "UELinkBpSpawners.h"
#include "UELinkCompat.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_Event.h"
#include "K2Node_ExecutionSequence.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_Self.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

namespace UELinkBp
{
	/** 建一个节点：节点类和图对不上的先拦下，建好后节点自己再认一次 */
	template <typename T>
	static T* PlaceNode(UEdGraph* G, FString& Error, TFunctionRef<void(T*)> Setup)
	{
		if (!CheckNodeClass(T::StaticClass(), G, Error))
		{
			return nullptr;
		}
		FGraphNodeCreator<T> Creator(*G);
		T* N = Creator.CreateNode(false);
		Setup(N);
		Creator.Finalize();
		return CheckPlaced(N, G, Error) ? N : nullptr;
	}

	// ---------- 找节点和引脚 ----------
	UEdGraphNode* FEdit::ResolveNode(const FString& Ref, FString& Error)
	{
		if (UEdGraphNode* const* Found = Named.Find(Ref))
		{
			UEdGraphNode* N = *Found;
			const UEdGraph* In = N ? Cast<UEdGraph>(N->GetOuter()) : nullptr;
			if (!In || !In->Nodes.Contains(N))
			{
				Error = FString::Printf(TEXT("节点 %s 在这一批前面的步骤里已经删掉了"), *Ref);
				return nullptr;
			}
			return N;
		}
		return FindNode(BP, nullptr, Ref, Error);
	}

	UEdGraphPin* FEdit::ResolvePin(const FString& Ref, FString& Error)
	{
		FString NodeRef;
		FString PinName;
		if (!Ref.Split(TEXT("."), &NodeRef, &PinName))
		{
			Error = FString::Printf(TEXT("引脚要写成「节点.引脚名」，收到的是「%s」"), *Ref);
			return nullptr;
		}
		UEdGraphNode* N = ResolveNode(NodeRef, Error);
		return N ? FindPin(N, PinName, Error) : nullptr;
	}

	// ---------- 摆位置 ----------
	/** 没指定位置的新节点先排在图的下方一行，等连线时再挪到连接对象旁边 */
	void FEdit::DefaultPlace(UEdGraph* G, UEdGraphNode* N)
	{
		int32 MinX = 0;
		int32 MaxY = 0;
		bool bAny = false;
		for (UEdGraphNode* Other : G->Nodes)
		{
			if (Other && Other != N && !AutoPlaced.Contains(Other))
			{
				MinX = bAny ? FMath::Min(MinX, Other->NodePosX) : Other->NodePosX;
				MaxY = bAny ? FMath::Max(MaxY, Other->NodePosY) : Other->NodePosY;
				bAny = true;
			}
		}
		int32& Slot = NextSlot.FindOrAdd(G);
		N->NodePosX = MinX + Slot * 320;
		N->NodePosY = MaxY + 260;
		++Slot;
		AutoPlaced.Add(N);
	}

	/** 连线后摆位置：执行线下游的放在上游右边，数据提供者放在使用者左下方 */
	void FEdit::PlaceByLink(UEdGraphNode* Src, UEdGraphNode* Dst, bool bExec)
	{
		if (bExec)
		{
			if (AutoPlaced.Contains(Dst))
			{
				Dst->NodePosX = Src->NodePosX + 320;
				Dst->NodePosY = Src->NodePosY;
				AutoPlaced.Remove(Dst);
			}
		}
		else if (AutoPlaced.Contains(Src))
		{
			Src->NodePosX = Dst->NodePosX - 260;
			Src->NodePosY = Dst->NodePosY + 140;
			AutoPlaced.Remove(Src);
		}
	}

	// ---------- 新建节点 ----------
	UEdGraphNode* FEdit::AddAccess(UEdGraph* G, bool bSet, const TSharedPtr<FJsonObject>& Op, FString& Error)
	{
		// 这一批里刚加的变量要等骨架类重新生成才认得
		FreshSkeleton();
		const FString Want = Str(Op, TEXT("variable"));
		const FName VarName = SafeName(Want);
		const UClass* Scope = BP->SkeletonGeneratedClass ? BP->SkeletonGeneratedClass.Get() : BP->GeneratedClass.Get();
		const FProperty* Prop = Scope && !VarName.IsNone() ? FindFProperty<FProperty>(Scope, VarName) : nullptr;
		if (!Prop)
		{
			Error = FString::Printf(TEXT("%s 上没有变量 %s（别的对象上的变量用 node_search 查到 spawner 再放）"), *BP->GetName(), *Want);
			return nullptr;
		}
		if (!Prop->HasAnyPropertyFlags(CPF_BlueprintVisible) || (bSet && Prop->HasAnyPropertyFlags(CPF_BlueprintReadOnly)))
		{
			Error = FString::Printf(TEXT("变量 %s %s"), *Want, bSet ? TEXT("在蓝图里是只读的，不能放 Set 节点") : TEXT("没有开放给蓝图，读不到"));
			return nullptr;
		}
		if (bSet)
		{
			return PlaceNode<UK2Node_VariableSet>(G, Error, [VarName](UK2Node_VariableSet* Made) { Made->VariableReference.SetSelfMember(VarName); });
		}
		return PlaceNode<UK2Node_VariableGet>(G, Error, [VarName](UK2Node_VariableGet* Made) { Made->VariableReference.SetSelfMember(VarName); });
	}

	UEdGraphNode* FEdit::AddMacro(UEdGraph* G, const TSharedPtr<FJsonObject>& Op, FString& Error)
	{
		const FString Want = Str(Op, TEXT("macro"));
		UEdGraph* Macro = FindStandardMacro(Want);
		for (UEdGraph* Own : BP->MacroGraphs)
		{
			if (!Macro && Own && Own->GetName().Equals(Want, ESearchCase::IgnoreCase))
			{
				Macro = Own;
			}
		}
		if (!Macro)
		{
			Error = FString::Printf(TEXT("找不到宏 %s（标准宏：ForEachLoop、ForLoop、WhileLoop、DoOnce、Gate、FlipFlop、IsValid…）"), *Want);
			return nullptr;
		}
		if (Macro == G)
		{
			Error = FString::Printf(TEXT("宏 %s 不能放进它自己里面"), *Want);
			return nullptr;
		}
		return PlaceNode<UK2Node_MacroInstance>(G, Error, [Macro](UK2Node_MacroInstance* Made) { Made->SetMacroGraph(Macro); });
	}

	UEdGraphNode* FEdit::AddCustomEvent(UEdGraph* G, const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Want = Str(Op, TEXT("name"), TEXT("CustomEvent"));
		if (!CheckNameText(Want, Error))
		{
			return nullptr;
		}
		FreshSkeleton();
		const FName EventName = FBlueprintEditorUtils::FindUniqueKismetName(BP, Want);
		UK2Node_CustomEvent* Event = PlaceNode<UK2Node_CustomEvent>(G, Error, [EventName](UK2Node_CustomEvent* Made) { Made->CustomFunctionName = EventName; });
		if (!Event || !AddPins(Event, Op, TEXT("inputs"), EGPD_Output, Error))
		{
			return nullptr;
		}
		Res->SetStringField(TEXT("name"), EventName.ToString());
		if (!EventName.ToString().Equals(Want, ESearchCase::IgnoreCase))
		{
			Res->SetStringField(TEXT("note"), FString::Printf(TEXT("%s 已经有人用了，事件实际叫 %s，后面按这个名字调"), *Want, *EventName.ToString()));
		}
		return Event;
	}

	/** 重写父类的事件（ReceiveBeginPlay、ReceiveTick…）；已经有了就返回原来那个，bExisting 为真 */
	UEdGraphNode* FEdit::AddEvent(UEdGraph* G, const TSharedPtr<FJsonObject>& Op, bool& bExisting, FString& Error)
	{
		const FString Want = Str(Op, TEXT("name"));
		const UClass* Parent = BP->ParentClass;
		UFunction* F = nullptr;
		if (Parent && !Want.IsEmpty())
		{
			F = Parent->FindFunctionByName(SafeName(Want));
			if (!F || !UEdGraphSchema_K2::FunctionCanBePlacedAsEvent(F))
			{
				// BeginPlay、Tick 在蓝图里的函数名带 Receive 前缀
				UFunction* Prefixed = Parent->FindFunctionByName(SafeName(TEXT("Receive") + Want));
				F = Prefixed ? Prefixed : F;
			}
		}
		F = DeclaredFunction(F);
		if (!F)
		{
			Error = FString::Printf(TEXT("父类 %s 上没有可重写的事件 %s（接口的事件用 node_search 查到 spawner 再放；自己的事件用 custom_event）"), Parent ? *Parent->GetName() : TEXT("?"), *Want);
			return nullptr;
		}
		const FName FuncName = F->GetFName();
		UClass* Owner = F->GetOwnerClass();
		if (UK2Node_Event* Placed = FBlueprintEditorUtils::FindOverrideForFunction(BP, Owner, FuncName))
		{
			bExisting = true;
			return Placed;
		}
		if (!UEdGraphSchema_K2::FunctionCanBePlacedAsEvent(F))
		{
			if (UEdGraphSchema_K2::CanKismetOverrideFunction(F))
			{
				Error = FString::Printf(TEXT("%s 有返回值，不能当事件放：用 add_function name=%s 重写它"), *FuncName.ToString(), *FuncName.ToString());
			}
			else
			{
				Error = FString::Printf(TEXT("%s 是普通函数，不是能在蓝图里重写的事件：要调它用 kind=call"), *FuncName.ToString());
			}
			return nullptr;
		}
		for (const UEdGraph* Own : BP->FunctionGraphs)
		{
			if (Own && Own->GetFName() == FuncName)
			{
				Error = FString::Printf(TEXT("%s 已经用函数图重写了，直接在那张图里改"), *FuncName.ToString());
				return nullptr;
			}
		}
		return PlaceNode<UK2Node_Event>(G, Error, [Owner, FuncName](UK2Node_Event* Made)
		{
			Made->EventReference.SetExternalMember(FuncName, Owner);
			Made->bOverrideFunction = true;
		});
	}

	UEdGraphNode* FEdit::AddKind(UEdGraph* G, const FString& Kind, const TSharedPtr<FJsonObject>& Op, FString& Error)
	{
		if (Kind == TEXT("call"))
		{
			// 同一批里刚加的函数、刚加的参数，要重新生成骨架类才查得到
			FreshSkeleton();
			UFunction* F = FindFunction(BP, Str(Op, TEXT("function")), Error);
			return F ? SpawnCall(G, F, Error) : nullptr;
		}
		if (Kind == TEXT("get") || Kind == TEXT("set"))
		{
			return AddAccess(G, Kind == TEXT("set"), Op, Error);
		}
		if (Kind == TEXT("branch"))
		{
			return PlaceNode<UK2Node_IfThenElse>(G, Error, [](UK2Node_IfThenElse*) {});
		}
		if (Kind == TEXT("sequence"))
		{
			return PlaceNode<UK2Node_ExecutionSequence>(G, Error, [](UK2Node_ExecutionSequence*) {});
		}
		if (Kind == TEXT("self"))
		{
			return PlaceNode<UK2Node_Self>(G, Error, [](UK2Node_Self*) {});
		}
		if (Kind == TEXT("cast"))
		{
			UClass* C = FindClassByName(Str(Op, TEXT("class")));
			if (!C)
			{
				Error = FString::Printf(TEXT("找不到类 %s"), *Str(Op, TEXT("class")));
				return nullptr;
			}
			if (AmbiguousClass(Str(Op, TEXT("class")), C, Error))
			{
				return nullptr;
			}
			return PlaceNode<UK2Node_DynamicCast>(G, Error, [C](UK2Node_DynamicCast* Made) { Made->TargetType = C; });
		}
		if (Kind == TEXT("macro"))
		{
			return AddMacro(G, Op, Error);
		}
		Error = FString::Printf(TEXT("add_node 要给 spawner（node_search 查到的键）或 kind：call / get / set / branch / sequence / cast / self / event / custom_event / macro；收到的 kind 是「%s」"), *Kind);
		return nullptr;
	}

	/** 已经有的节点：说清楚它的执行输出现在接着谁，Agent 才不会直接从它重新接一条把原来的顶掉 */
	static void DescribeExisting(const UEdGraphNode* N, const UEdGraph* Asked, TSharedPtr<FJsonObject>& Res)
	{
		Res->SetBoolField(TEXT("existing"), true);
		const UEdGraph* In = N->GetGraph();
		if (In && In != Asked)
		{
			Res->SetStringField(TEXT("graph"), In->GetName());
		}
		for (const UEdGraphPin* P : N->Pins)
		{
			if (!P || P->Direction != EGPD_Output || !IsExec(P))
			{
				continue;
			}
			for (const UEdGraphPin* L : P->LinkedTo)
			{
				const UEdGraphNode* Next = L ? L->GetOwningNodeUnchecked() : nullptr;
				if (Next)
				{
					Res->SetStringField(TEXT("then"), FString::Printf(TEXT("%s %s"), *NodeId(Next), *NodeTitle(Next)));
					return;
				}
			}
		}
	}

	UEdGraphNode* FEdit::AddNode(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		UEdGraph* G = FindGraph(BP, Str(Op, TEXT("graph")), Error);
		if (!G || !CheckGraphEditable(BP, G, Error))
		{
			return nullptr;
		}
		// 不在这里标脏：要的事件可能本来就有
		G->Modify(false);
		const FString Kind = Str(Op, TEXT("kind")).ToLower();
		const FString Key = Str(Op, TEXT("spawner"));
		bool bExisting = false;
		UEdGraphNode* N = nullptr;
		if (!Key.IsEmpty())
		{
			FreshSkeleton();
			N = SpawnByKey(BP, G, Key.ToLower(), bExisting, Error);
		}
		else if (Kind == TEXT("event"))
		{
			N = AddEvent(G, Op, bExisting, Error);
		}
		else if (Kind == TEXT("custom_event"))
		{
			N = AddCustomEvent(G, Op, Res, Error);
		}
		else
		{
			N = AddKind(G, Kind, Op, Error);
		}
		if (!N)
		{
			return nullptr;
		}
		if (bExisting)
		{
			// 用户原来的节点：位置、注释都不动
			DescribeExisting(N, G, Res);
		}
		else
		{
			if (Op->HasField(TEXT("x")) || Op->HasField(TEXT("y")))
			{
				N->NodePosX = Int(Op, TEXT("x"), 0);
				N->NodePosY = Int(Op, TEXT("y"), 0);
			}
			else
			{
				DefaultPlace(G, N);
			}
			if (!N->NodeGuid.IsValid())
			{
				N->CreateNewGuid();
			}
			const FString Comment = Str(Op, TEXT("comment"));
			if (!Comment.IsEmpty())
			{
				N->NodeComment = Comment;
				N->bCommentBubbleVisible = true;
			}
			if (!Key.IsEmpty() || N->IsA<UK2Node_Event>())
			{
				// 事件会在类上多一个函数；spawner 放的可能是时间轴、委托绑定这类也会动结构的节点
				Structural(true);
			}
		}
		bool bWrote = !bExisting;
		// 顺手设引脚默认值：pins: { 引脚名: 值 }
		const TSharedPtr<FJsonObject>* Defaults = nullptr;
		if (Op->TryGetObjectField(TEXT("pins"), Defaults) && Defaults && Defaults->IsValid())
		{
			const TSharedPtr<FJsonObject> Written = MakeShared<FJsonObject>();
			for (const auto& Pair : (*Defaults)->Values)
			{
				const FString PinName = UELINK_JSON_KEY(Pair.Key);
				UEdGraphPin* P = FindPin(N, PinName, Error);
				FString Text;
				bool bSame = false;
				if (!P || !SetPinDefault(P, Pair.Value, Text, bSame, Error))
				{
					return nullptr;
				}
				bWrote = bWrote || !bSame;
				Written->SetStringField(PinName, Text);
			}
			if (Written->Values.Num())
			{
				Res->SetObjectField(TEXT("defaults"), Written);
			}
		}
		if (!bWrote)
		{
			Res->SetBoolField(TEXT("unchanged"), true);
		}
		return N;
	}

	bool FEdit::OpAddNode(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		UEdGraphNode* N = AddNode(Op, Res, Error);
		if (!N)
		{
			return false;
		}
		const FString As = Str(Op, TEXT("as"));
		if (!As.IsEmpty())
		{
			Named.Add(As, N);
			Res->SetStringField(TEXT("as"), As);
		}
		Res->SetStringField(TEXT("node"), NodeId(N));
		Res->SetStringField(TEXT("title"), NodeTitle(N));
		TArray<TSharedPtr<FJsonValue>> Listed;
		for (const UEdGraphPin* P : N->Pins)
		{
			if (P && !P->bHidden)
			{
				const FString Type = IsExec(P) ? FString(TEXT("exec")) : PinTypeText(P->PinType);
				Listed.Add(JStr(FString::Printf(TEXT("%s %s: %s"), P->Direction == EGPD_Input ? TEXT("in") : TEXT("out"), *P->PinName.ToString(), *Type)));
			}
		}
		Res->SetArrayField(TEXT("pins"), Listed);
		return true;
	}

	bool FEdit::OpRemoveNode(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		UEdGraphNode* N = ResolveNode(Str(Op, TEXT("node")), Error);
		UEdGraph* G = N ? N->GetGraph() : nullptr;
		if (!G || !CheckGraphEditable(BP, G, Error))
		{
			return false;
		}
		if (!N->CanUserDeleteNode())
		{
			Error = FString::Printf(TEXT("节点 %s（%s）不能删（函数入口这类节点跟着图走）"), *NodeId(N), *NodeTitle(N));
			return false;
		}
		// 同一条里一起删的（ExpandBlueprintOp 写进来的整组 id）互相连着不算有人在用
		TSet<const UEdGraphNode*> Group;
		const TArray<TSharedPtr<FJsonValue>>* Ids = nullptr;
		if (Op->TryGetArrayField(TEXT("_group"), Ids) && Ids)
		{
			for (const TSharedPtr<FJsonValue>& V : *Ids)
			{
				FString Id;
				FString Ignored;
				if (V.IsValid() && V->TryGetString(Id))
				{
					Group.Add(ResolveNode(Id, Ignored));
				}
			}
		}
		const FString Down = Downstream(N, Group);
		if (!Down.IsEmpty() && !Bool(Op, TEXT("force"), false))
		{
			Error = FString::Printf(TEXT("%s（%s）后面还接着节点：%s。要一起删就把它们都写进 node 数组；只删它就带 force:true（执行线一进一出时会自动把前后接上，别的线会断）"), *NodeTitle(N), *NodeId(N), *Down);
			return false;
		}
		// 自定义事件还有人在调：执行线上看不出来，删了以后调它的地方编不过
		if (const UK2Node_CustomEvent* Custom = Cast<UK2Node_CustomEvent>(N))
		{
			FUses Uses = EventUses(BP, Custom->CustomFunctionName);
			Uses.Mine.RemoveAll([&Group, N](const UEdGraphNode* One) { return One == N || Group.Contains(One); });
			if (Uses.Any() && !Bool(Op, TEXT("force"), false))
			{
				Error = FString::Printf(TEXT("自定义事件 %s 还有节点在用：%s。先改掉这些用处再来；确认只删它就带 force:true（那些节点会留着，编不过）"), *Custom->CustomFunctionName.ToString(), *Uses.Text());
				return false;
			}
			TArray<TSharedPtr<FJsonValue>> Still;
			for (const FString& Line : Uses.Lines())
			{
				if (Still.Num() < 20)
				{
					Still.Add(JStr(Line));
				}
			}
			if (Still.Num())
			{
				Res->SetArrayField(TEXT("stillUsedBy"), Still);
			}
		}
		const bool bEvent = N->IsA<UK2Node_Event>();
		const FGraphShot Shot(BP, nullptr, G);
		AutoPlaced.Remove(N);
		RemoveHealed(BP, N);
		Shot.Report(BP, Res);
		if (bEvent)
		{
			Structural(true);
		}
		return true;
	}

	// ---------- 引脚和连线 ----------
	bool FEdit::OpSetPin(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		UEdGraphPin* P = ResolvePin(Str(Op, TEXT("pin")), Error);
		if (!P || !CheckGraphEditable(BP, P->GetOwningNode()->GetGraph(), Error))
		{
			return false;
		}
		const bool bLinked = P->LinkedTo.Num() > 0;
		FString Text;
		bool bSame = false;
		if (!SetPinDefault(P, Op->TryGetField(TEXT("value")), Text, bSame, Error))
		{
			return false;
		}
		Res->SetStringField(TEXT("value"), Text);
		if (bSame)
		{
			Res->SetBoolField(TEXT("unchanged"), true);
		}
		if (bLinked)
		{
			Res->SetStringField(TEXT("note"), TEXT("这个引脚连着线，运行时用的是连过来的值，默认值断开以后才起作用"));
		}
		return true;
	}

	bool FEdit::OpConnect(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		UEdGraphPin* From = ResolvePin(Str(Op, TEXT("from")), Error);
		UEdGraphPin* To = From ? ResolvePin(Str(Op, TEXT("to")), Error) : nullptr;
		if (!From || !To || !CheckGraphEditable(BP, From->GetOwningNode()->GetGraph(), Error))
		{
			return false;
		}
		// 先记下来：连上线以后有的节点会重建引脚，From / To 可能已经失效
		const bool bForward = From->Direction == EGPD_Output;
		UEdGraphNode* Src = bForward ? From->GetOwningNode() : To->GetOwningNode();
		UEdGraphNode* Dst = bForward ? To->GetOwningNode() : From->GetOwningNode();
		const bool bExec = IsExec(From);
		if (!ConnectPins(From, To, Bool(Op, TEXT("replace"), false), FreshEntries, Res, Error))
		{
			return false;
		}
		PlaceByLink(Src, Dst, bExec);
		return true;
	}

	bool FEdit::OpDisconnect(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString FromRef = Str(Op, TEXT("from"));
		const FString ToRef = Str(Op, TEXT("to"));
		UEdGraphPin* From = ResolvePin(FromRef, Error);
		if (!From || !CheckGraphEditable(BP, From->GetOwningNode()->GetGraph(), Error))
		{
			return false;
		}
		const UEdGraphSchema* Schema = From->GetOwningNode()->GetSchema();
		if (ToRef.IsEmpty())
		{
			const TArray<TSharedPtr<FJsonValue>> Broke = LinksOf(From);
			if (!Broke.Num())
			{
				Res->SetBoolField(TEXT("unchanged"), true);
				return true;
			}
			Schema->BreakPinLinks(*From, true);
			Res->SetArrayField(TEXT("broke"), Broke);
			return true;
		}
		UEdGraphPin* To = ResolvePin(ToRef, Error);
		if (!To)
		{
			return false;
		}
		if (!From->LinkedTo.Contains(To))
		{
			Error = FString::Printf(TEXT("%s 和 %s 之间本来就没有连线"), *FromRef, *ToRef);
			return false;
		}
		Schema->BreakSinglePinLink(From, To);
		return true;
	}

	// ---------- 位置和注释 ----------
	bool FEdit::OpMove(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		UEdGraphNode* N = ResolveNode(Str(Op, TEXT("node")), Error);
		if (!N)
		{
			return false;
		}
		const int32 X = Int(Op, TEXT("x"), N->NodePosX);
		const int32 Y = Int(Op, TEXT("y"), N->NodePosY);
		AutoPlaced.Remove(N);
		if (X == N->NodePosX && Y == N->NodePosY)
		{
			Res->SetBoolField(TEXT("unchanged"), true);
			return true;
		}
		N->Modify();
		N->NodePosX = X;
		N->NodePosY = Y;
		return true;
	}

	bool FEdit::OpComment(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		UEdGraph* G = FindGraph(BP, Str(Op, TEXT("graph")), Error);
		if (!G || !CheckGraphEditable(BP, G, Error))
		{
			return false;
		}
		// 给了 nodes 就把注释框套在这些节点外面，否则按 x / y / w / h
		int32 X = Int(Op, TEXT("x"), 0);
		int32 Y = Int(Op, TEXT("y"), 0);
		int32 W = Int(Op, TEXT("w"), 400);
		int32 H = Int(Op, TEXT("h"), 200);
		const TArray<TSharedPtr<FJsonValue>>* Ids = nullptr;
		if (Op->TryGetArrayField(TEXT("nodes"), Ids) && Ids && Ids->Num())
		{
			int32 MinX = MAX_int32;
			int32 MinY = MAX_int32;
			int32 MaxX = MIN_int32;
			int32 MaxY = MIN_int32;
			for (const TSharedPtr<FJsonValue>& V : *Ids)
			{
				FString Id;
				if (!V.IsValid() || !V->TryGetString(Id))
				{
					Error = TEXT("nodes 的每一项要是节点 id 或这一批里起的名字");
					return false;
				}
				const UEdGraphNode* N = ResolveNode(Id, Error);
				if (!N)
				{
					return false;
				}
				MinX = FMath::Min(MinX, N->NodePosX);
				MinY = FMath::Min(MinY, N->NodePosY);
				MaxX = FMath::Max(MaxX, N->NodePosX + 280);
				MaxY = FMath::Max(MaxY, N->NodePosY + 140);
			}
			X = MinX - 40;
			Y = MinY - 70;
			W = MaxX - MinX + 80;
			H = MaxY - MinY + 110;
		}
		G->Modify();
		FGraphNodeCreator<UEdGraphNode_Comment> Creator(*G);
		UEdGraphNode_Comment* Box = Creator.CreateNode(false);
		Box->NodePosX = X;
		Box->NodePosY = Y;
		Box->NodeWidth = W;
		Box->NodeHeight = H;
		Box->NodeComment = Str(Op, TEXT("text"));
		Creator.Finalize();
		Res->SetStringField(TEXT("node"), NodeId(Box));
		return true;
	}
}
