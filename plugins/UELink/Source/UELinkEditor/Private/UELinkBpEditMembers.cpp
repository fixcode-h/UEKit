// bp.edit 的成员、类设置和组件操作，以及一批操作共用的部分（说明见 UELinkBpEdit.h）
#include "UELinkBpEdit.h"
#include "AgentPanelBridgeUtil.h"
#include "AgentPanelEditorShared.h"
#include "UELinkBpComponents.h"
#include "UELinkBpDefaults.h"
#include "UELinkBpPins.h"
#include "UELinkBpSafety.h"
#include "UELinkWrite.h"

#include "Components/ActorComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "K2Node_EditablePinBase.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_FunctionResult.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "UObject/Class.h"
#include "UObject/Interface.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

namespace UELinkBp
{
	/** 结果里的 prev / value 太长时只留开头：一批可能改很多个，全文会把上下文撑满 */
	static TSharedPtr<FJsonValue> ShortValue(const TSharedPtr<FJsonValue>& V, const FString& Text)
	{
		if (Text.Len() <= 2000)
		{
			return V;
		}
		const TSharedPtr<FJsonObject> Sum = MakeShared<FJsonObject>();
		Sum->SetBoolField(TEXT("_truncated"), true);
		Sum->SetNumberField(TEXT("_chars"), Text.Len());
		Sum->SetStringField(TEXT("_preview"), Text.Left(300));
		return JObj(Sum);
	}

	static void AddStrings(TSharedPtr<FJsonObject>& Res, const TCHAR* Field, const TArray<FString>& List, int32 Max)
	{
		TArray<TSharedPtr<FJsonValue>> Items;
		for (int32 i = 0; i < List.Num() && i < Max; ++i)
		{
			Items.Add(JStr(List[i]));
		}
		if (Items.Num())
		{
			Res->SetArrayField(Field, Items);
		}
	}

	/** 有人在用又没给 force：说清楚谁在用、怎么办 */
	static bool RefuseUsed(const FUses& Uses, const TSharedPtr<FJsonObject>& Op, const FString& What, FString& Error)
	{
		if (!Uses.Any() || Bool(Op, TEXT("force"), false))
		{
			return false;
		}
		Error = FString::Printf(TEXT("%s还有节点在用：%s。先改掉这些用处再来；确认要连着断掉就带 force:true%s"), *What, *Uses.Text(), Uses.Others.Num() ? TEXT("（别的蓝图里的不会跟着改，会编不过）") : TEXT(""));
		return true;
	}

	/** 别的蓝图还在用：force 也只改本蓝图，说一声让 Agent 去处理 */
	static void NoteOthers(const FUses& Uses, TSharedPtr<FJsonObject>& Res)
	{
		if (Uses.Others.Num())
		{
			AddStrings(Res, TEXT("stillUsedBy"), Uses.Others, 20);
		}
	}

	/** 这一步没有改动：条件对不上跳过的，或者本来就是这样 */
	static bool NoChange(const TSharedPtr<FJsonObject>& Res)
	{
		return Bool(Res, TEXT("skipped"), false) || Bool(Res, TEXT("unchanged"), false);
	}

	// ---------- 分派 ----------
	bool FEdit::Run(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		struct FEntry
		{
			const TCHAR* Name;
			FOpFn Fn;
		};
		static const FEntry GBpEditOps[] =
		{
			{ TEXT("add_variable"), &FEdit::OpAddVariable },
			{ TEXT("set_variable"), &FEdit::OpSetVariable },
			{ TEXT("remove_variable"), &FEdit::OpRemoveVariable },
			{ TEXT("add_function"), &FEdit::OpAddFunction },
			{ TEXT("remove_function"), &FEdit::OpRemoveFunction },
			{ TEXT("add_interface"), &FEdit::OpAddInterface },
			{ TEXT("remove_interface"), &FEdit::OpRemoveInterface },
			{ TEXT("reparent"), &FEdit::OpReparent },
			{ TEXT("set_default"), &FEdit::OpSetDefault },
			{ TEXT("add_component"), &FEdit::OpAddComponent },
			{ TEXT("remove_component"), &FEdit::OpRemoveComponent },
			{ TEXT("set_component"), &FEdit::OpSetComponent },
			{ TEXT("add_node"), &FEdit::OpAddNode },
			{ TEXT("remove_node"), &FEdit::OpRemoveNode },
			{ TEXT("set_pin"), &FEdit::OpSetPin },
			{ TEXT("connect"), &FEdit::OpConnect },
			{ TEXT("disconnect"), &FEdit::OpDisconnect },
			{ TEXT("move"), &FEdit::OpMove },
			{ TEXT("comment"), &FEdit::OpComment },
		};
		const FString What = Str(Op, TEXT("op"));
		// 2.14：ifMissing 的增加类操作，已经有了就跳过（批量重跑同一组操作时不因为「已经存在」失败）
		if (Bool(Op, TEXT("ifMissing"), false) && AlreadyHas(What, Op))
		{
			Res->SetBoolField(TEXT("skipped"), true);
			return true;
		}
		TArray<FString> Known;
		for (const FEntry& E : GBpEditOps)
		{
			if (What == E.Name)
			{
				// 中途编译会把事务分成几段，每一步都登记一次蓝图本身，撤的时候每段才能各自回到开头
				BP->Modify(false);
				if (!(this->*E.Fn)(Op, Res, Error))
				{
					return false;
				}
				bChanged = bChanged || !NoChange(Res);
				return true;
			}
			Known.Add(E.Name);
		}
		Error = FString::Printf(TEXT("不认识的操作 %s。能用的：%s"), *What, *FString::Join(Known, TEXT("、")));
		return false;
	}

	// ---------- 共用 ----------
	void FEdit::Structural(bool bStale)
	{
		bStructural = true;
		bCompiledMidway = false;
		bSkeletonStale = bSkeletonStale || bStale;
	}

	void FEdit::FreshSkeleton()
	{
		if (bSkeletonStale)
		{
			FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
			bSkeletonStale = false;
		}
	}

	/** 读写类默认值、继承来的组件前：这一批里改过结构的话先编译一次，新加的变量才在生成的类上 */
	bool FEdit::EnsureCompiled(FString& Error)
	{
		if (!bStructural || bCompiledMidway)
		{
			return true;
		}
		FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
		bSkeletonStale = false;
		if (Tx)
		{
			Tx->Pause();
		}
		CompileQuiet(BP);
		bCompiledMidway = true;
		if (Tx && !Tx->Resume())
		{
			Error = TEXT("中途编译以后编辑器不再记撤销步骤，没法接着改：再试一次，或把这批操作拆成两批");
			return false;
		}
		BP->Modify(false);
		return true;
	}

	bool FEdit::AlreadyHas(const FString& What, const TSharedPtr<FJsonObject>& Op)
	{
		const FString Name = Str(Op, TEXT("name"));
		if (What == TEXT("add_variable"))
		{
			return Var(SafeName(Name)) != nullptr;
		}
		if (What == TEXT("add_function"))
		{
			for (const UEdGraph* G : AllGraphs(BP))
			{
				if (G && G->GetName().Equals(Name, ESearchCase::IgnoreCase))
				{
					return true;
				}
			}
			return false;
		}
		if (What == TEXT("add_component"))
		{
			return FindComponentRef(BP, Name).IsValid();
		}
		if (What == TEXT("add_interface"))
		{
			const UClass* I = FindClassByName(Str(Op, TEXT("interface")));
			for (const FBPInterfaceDescription& D : BP->ImplementedInterfaces)
			{
				if (I && D.Interface.Get() == I)
				{
					return true;
				}
			}
			return false;
		}
		return false;
	}

	FBPVariableDescription* FEdit::Var(const FName Name)
	{
		for (FBPVariableDescription& V : BP->NewVariables)
		{
			if (V.VarName == Name)
			{
				return &V;
			}
		}
		return nullptr;
	}

	bool FEdit::ApplyVarFlags(const TSharedPtr<FJsonObject>& Op, const FName Name)
	{
		FBPVariableDescription* V = Var(Name);
		if (!V)
		{
			return false;
		}
		bool bDid = false;
		FString S;
		if (Op->TryGetStringField(TEXT("category"), S))
		{
			const FString Was = V->Category.ToString();
			if (!Was.Equals(S, ESearchCase::CaseSensitive))
			{
				FBlueprintEditorUtils::SetBlueprintVariableCategory(BP, Name, nullptr, FText::FromString(S));
				// 空的会被引擎换成默认分类，写完再比一遍才知道变没变
				bDid = !V->Category.ToString().Equals(Was, ESearchCase::CaseSensitive);
			}
		}
		bool bFlag = false;
		if (Op->TryGetBoolField(TEXT("instanceEditable"), bFlag) && bFlag != !(V->PropertyFlags & CPF_DisableEditOnInstance))
		{
			FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(BP, Name, !bFlag);
			bDid = true;
		}
		if (Op->TryGetBoolField(TEXT("replicated"), bFlag))
		{
			const uint64 Want = bFlag ? (V->PropertyFlags | CPF_Net) : (V->PropertyFlags & ~(CPF_Net | CPF_RepNotify));
			bDid = bDid || Want != V->PropertyFlags;
			V->PropertyFlags = Want;
		}
		if (Op->TryGetBoolField(TEXT("exposeOnSpawn"), bFlag) && (bFlag != !!(V->PropertyFlags & CPF_ExposeOnSpawn) || bFlag != V->HasMetaData(FBlueprintMetadata::MD_ExposeOnSpawn)))
		{
			bDid = true;
			V->PropertyFlags = bFlag ? (V->PropertyFlags | CPF_ExposeOnSpawn) : (V->PropertyFlags & ~CPF_ExposeOnSpawn);
			if (bFlag)
			{
				FBlueprintEditorUtils::SetBlueprintVariableMetaData(BP, Name, nullptr, FBlueprintMetadata::MD_ExposeOnSpawn, TEXT("true"));
			}
			else
			{
				FBlueprintEditorUtils::RemoveBlueprintVariableMetaData(BP, Name, nullptr, FBlueprintMetadata::MD_ExposeOnSpawn);
			}
		}
		return bDid;
	}

	bool FEdit::SetNewVarDefault(const FName Name, const TSharedPtr<FJsonValue>& Value, FString& Error)
	{
		FreshSkeleton();
		FString Text;
		if (!VariableDefaultText(BP, Name, Value, Text, Error))
		{
			return false;
		}
		FBPVariableDescription* V = Var(Name);
		if (!V)
		{
			Error = FString::Printf(TEXT("没有变量 %s"), *Name.ToString());
			return false;
		}
		// 定义里的默认值是 UE 的文本格式；编译后进类默认对象
		V->DefaultValue = Text;
		return true;
	}

	bool FEdit::SetVarDefault(const FName Name, const TSharedPtr<FJsonValue>& Value, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		// 不写进变量定义：编译器遇到空文本会跳过（清空字符串、数组就没反应），而且编译完会把定义里的清掉，撤的时候退不回去
		if (BP->Status == BS_Dirty || BP->Status == BS_Unknown)
		{
			// 用户在编辑器里加了还没编译的变量，类上没有
			Structural(false);
		}
		if (!EnsureCompiled(Error))
		{
			return false;
		}
		UObject* CDO = BP->GeneratedClass ? BP->GeneratedClass->GetDefaultObject() : nullptr;
		FProperty* Prop = CDO ? FindFProperty<FProperty>(CDO->GetClass(), Name) : nullptr;
		if (!Prop)
		{
			Error = FString::Printf(TEXT("变量 %s 还没进生成的类，默认值写不进去：先编译通过再设"), *Name.ToString());
			return false;
		}
		TSharedPtr<FJsonValue> Want = Value;
		if (!Want.IsValid() || Want->Type == EJson::Null)
		{
			// null 是清空：写这个类型的零值
			void* Zero = Prop->AllocateAndInitializeValue();
			Want = ToJson(Prop, Zero, 0);
			Prop->DestroyAndFreeValue(Zero);
		}
		const TSharedPtr<FJsonObject> Set = MakeShared<FJsonObject>();
		Set->SetStringField(TEXT("prop"), Name.ToString());
		Set->SetField(TEXT("value"), Want);
		return SetProp(CDO, FString(), Set, bDryRun, Res, Error);
	}

	bool FEdit::AddPins(UK2Node_EditablePinBase* Owner, const TSharedPtr<FJsonObject>& Op, const TCHAR* Field, EEdGraphPinDirection Dir, FString& Error)
	{
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (!Op->TryGetArrayField(Field, List) || !List)
		{
			return true;
		}
		for (const TSharedPtr<FJsonValue>& V : *List)
		{
			const TSharedPtr<FJsonObject>* P = nullptr;
			if (!V.IsValid() || !V->TryGetObject(P) || !P || !P->IsValid())
			{
				Error = FString::Printf(TEXT("%s 的每一项要写成 {name, type}"), Field);
				return false;
			}
			const FString PinName = Str(*P, TEXT("name"));
			if (!CheckNameText(PinName, Error))
			{
				Error = FString::Printf(TEXT("%s 里的参数：%s"), Field, *Error);
				return false;
			}
			if (Owner->FindPin(FName(*PinName)))
			{
				Error = FString::Printf(TEXT("参数 %s 重复了（或者和引擎自带的引脚重名），换个名字"), *PinName);
				return false;
			}
			FEdGraphPinType Type;
			if (!ParseType(Str(*P, TEXT("type")), Type, Error))
			{
				return false;
			}
			if (!Owner->CreateUserDefinedPin(FName(*PinName), Type, Dir))
			{
				Error = FString::Printf(TEXT("参数 %s 没加上"), *PinName);
				return false;
			}
		}
		return true;
	}

	/**
	 * 改一个属性。结果里写原值 prev 和新值 value（2.14，演练时也能看到改前改后）；
	 * where 给了且当前值和它对不上时跳过（skipped），用于「是 A 的才改成 B」。Component 是组件名，类默认值给空的
	 */
	bool FEdit::SetProp(UObject* Target, const FString& Component, const TSharedPtr<FJsonObject>& Op, bool bDry, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Path = Str(Op, TEXT("prop"));
		const TSharedPtr<FJsonValue> Value = Op->TryGetField(TEXT("value"));
		if (!Value.IsValid())
		{
			Error = FString::Printf(TEXT("没有给 %s 的新值（value；要清空就写空字符串、[] 或 null）"), Path.IsEmpty() ? TEXT("prop") : *Path);
			return false;
		}
		FResolved Now;
		if (!ResolvePath(Target->GetClass(), Target, Target, Path, Now, Error))
		{
			if (bDryRun && Path.Contains(TEXT("[")))
			{
				Error += TEXT("（演练不真的写默认值：这一批前面刚加的元素这时还没有，真做时才有）");
			}
			return false;
		}
		const TSharedPtr<FJsonValue> Where = Op->TryGetField(TEXT("where"));
		if (Where.IsValid())
		{
			const TSharedPtr<FJsonValue> Current = ToJson(Now.Prop, Now.Value, 0);
			if (!SameJsonValue(Current, Where))
			{
				Res->SetBoolField(TEXT("skipped"), true);
				Res->SetStringField(TEXT("why"), TEXT("当前值和 where 对不上，没改"));
				Res->SetField(TEXT("prev"), ShortValue(Current, JsonLine(Current)));
				return true;
			}
		}
		// 先只转换：转不了的不动，新旧一样的也不写（写一次就会标脏、重跑实例的构造脚本）
		FWriteResult W;
		if (!WriteProperty(Target, Path, Value, true, W, Error))
		{
			return false;
		}
		if (!bDry && !JsonLine(W.Prev).Equals(JsonLine(W.Value), ESearchCase::CaseSensitive))
		{
			W = FWriteResult();
			// 对象自己可能把写进去的值改回来，那也算动过
			bChanged = true;
			if (!WriteProperty(Target, Path, Value, false, W, Error))
			{
				return false;
			}
			KeptDefaults.Wrote(BP, Component, Path, W.Prev);
		}
		const FString PrevText = JsonLine(W.Prev);
		const FString ValueText = JsonLine(W.Value);
		Res->SetField(TEXT("prev"), ShortValue(W.Prev, PrevText));
		Res->SetField(TEXT("value"), ShortValue(W.Value, ValueText));
		if (PrevText.Equals(ValueText, ESearchCase::CaseSensitive))
		{
			Res->SetBoolField(TEXT("unchanged"), true);
		}
		if (W.Propagated > 0)
		{
			Res->SetNumberField(TEXT("propagated"), W.Propagated);
		}
		AddStrings(Res, TEXT("notPropagated"), W.NotPropagated, 10);
		return true;
	}

	// ---------- 变量 ----------
	bool FEdit::OpAddVariable(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Name = Str(Op, TEXT("name"));
		FEdGraphPinType Type;
		if (!ParseType(Str(Op, TEXT("type")), Type, Error))
		{
			return false;
		}
		FreshSkeleton();
		if (!CheckNewName(BP, Name, NAME_None, Error))
		{
			return false;
		}
		const FName VarName(*Name);
		if (!FBlueprintEditorUtils::AddMemberVariable(BP, VarName, Type) || !Var(VarName))
		{
			Error = FString::Printf(TEXT("变量 %s 没加上（名字可能和已有的成员冲突）"), *Name);
			return false;
		}
		Structural(false);
		ApplyVarFlags(Op, VarName);
		return !Op->HasField(TEXT("default")) || SetNewVarDefault(VarName, Op->TryGetField(TEXT("default")), Error);
	}

	bool FEdit::OpSetVariable(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Name = Str(Op, TEXT("name"));
		FName VarName = SafeName(Name);
		const FBPVariableDescription* Found = Var(VarName);
		if (!Found)
		{
			Error = FString::Printf(TEXT("没有变量 %s（只能改这个蓝图自己定义的变量）"), *Name);
			return false;
		}
		bool bDid = false;
		FString TypeText;
		if (Op->TryGetStringField(TEXT("type"), TypeText))
		{
			FEdGraphPinType Type;
			if (!ParseType(TypeText, Type, Error))
			{
				return false;
			}
			if (Found->VarType != Type)
			{
				const FUses Uses = MemberUses(BP, VarName);
				if (RefuseUsed(Uses, Op, FString::Printf(TEXT("变量 %s 改成 %s 会断开类型对不上的线，"), *Name, *TypeText), Error))
				{
					return false;
				}
				const FGraphShot Shot(BP);
				KeptDefaults.KeepVariable(BP, VarName);
				FBlueprintEditorUtils::ChangeMemberVariableType(BP, VarName, Type);
				Found = Var(VarName);
				if (!Found || Found->VarType != Type)
				{
					Error = FString::Printf(TEXT("变量 %s 的类型没改成 %s：编辑器没有接受"), *Name, *TypeText);
					return false;
				}
				Shot.Report(BP, Res);
				NoteOthers(Uses, Res);
				Structural(false);
				bDid = true;
			}
		}
		FString NewName;
		if (Op->TryGetStringField(TEXT("rename"), NewName) && !NewName.IsEmpty() && !NewName.Equals(VarName.ToString(), ESearchCase::CaseSensitive))
		{
			FreshSkeleton();
			if (!CheckNewName(BP, NewName, VarName, Error))
			{
				return false;
			}
			const FName Renamed(*NewName);
			KeptDefaults.KeepVariable(BP, VarName);
			FBlueprintEditorUtils::RenameMemberVariable(BP, VarName, Renamed);
			// 这个函数不返回成没成：新名字要在、旧名字要不在，不然后面会改到别的变量上
			if (FBlueprintEditorUtils::FindNewVariableIndex(BP, Renamed) == INDEX_NONE || (Renamed != VarName && FBlueprintEditorUtils::FindNewVariableIndex(BP, VarName) != INDEX_NONE))
			{
				Error = FString::Printf(TEXT("变量 %s 没改成 %s"), *Name, *NewName);
				return false;
			}
			VarName = Renamed;
			Structural(false);
			bDid = true;
		}
		if (ApplyVarFlags(Op, VarName))
		{
			Structural(false);
			bDid = true;
		}
		if (Op->HasField(TEXT("default")))
		{
			if (!SetVarDefault(VarName, Op->TryGetField(TEXT("default")), Res, Error))
			{
				return false;
			}
			if (bDid)
			{
				// 默认值没变，但这一步别的地方改了
				Res->RemoveField(TEXT("unchanged"));
			}
			return true;
		}
		if (!bDid)
		{
			Res->SetBoolField(TEXT("unchanged"), true);
		}
		return true;
	}

	bool FEdit::OpRemoveVariable(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Name = Str(Op, TEXT("name"));
		const FName VarName = SafeName(Name);
		const FBPVariableDescription* Found = Var(VarName);
		if (!Found)
		{
			Error = FString::Printf(TEXT("没有变量 %s（只能删这个蓝图自己定义的变量）"), *Name);
			return false;
		}
		const bool bDispatcher = Found->VarType.PinCategory == UEdGraphSchema_K2::PC_MCDelegate;
		const FUses Uses = MemberUses(BP, VarName);
		if (RefuseUsed(Uses, Op, FString::Printf(TEXT("%s %s "), bDispatcher ? TEXT("事件分发器") : TEXT("变量"), *Name), Error))
		{
			return false;
		}
		// 分发器的签名在单独一张图里：不一起删就会留在蓝图里，以后再也删不掉
		UEdGraph* Signature = bDispatcher ? FBlueprintEditorUtils::GetDelegateSignatureGraphByName(BP, VarName) : nullptr;
		const FGraphShot Shot(BP, Signature);
		KeptDefaults.KeepVariable(BP, VarName);
		for (UEdGraphNode* N : Uses.Mine)
		{
			RemoveHealed(BP, N);
		}
		FBlueprintEditorUtils::RemoveMemberVariable(BP, VarName);
		if (Signature)
		{
			// 不用 MarkTransient：那个标志撤销还原不了，演练一次以后签名图就再也存不进文件
			FBlueprintEditorUtils::RemoveGraph(BP, Signature, EGraphRemoveFlags::None);
		}
		if (Var(VarName))
		{
			Error = FString::Printf(TEXT("变量 %s 没删掉"), *Name);
			return false;
		}
		Shot.Report(BP, Res);
		NoteOthers(Uses, Res);
		Structural(bDispatcher || Uses.Mine.Num() > 0);
		return true;
	}

	// ---------- 函数 ----------
	bool FEdit::OpAddFunction(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Name = Str(Op, TEXT("name"));
		if (!CheckNameText(Name, Error))
		{
			return false;
		}
		for (const UEdGraph* Each : AllGraphs(BP))
		{
			if (Each && Each->GetName().Equals(Name, ESearchCase::IgnoreCase))
			{
				Error = FString::Printf(TEXT("已经有叫 %s 的图"), *Name);
				return false;
			}
		}
		FreshSkeleton();
		const FName FuncName(*Name);
		UClass* Parent = BP->ParentClass;
		const UFunction* Base = Parent ? DeclaredFunction(Parent->FindFunctionByName(FuncName)) : nullptr;
		UClass* Signature = nullptr;
		if (Base)
		{
			// 父类已经有同名函数：能重写的就是要重写它，直接新建一个同名的，父类调到的还是旧实现
			if (!UEdGraphSchema_K2::CanKismetOverrideFunction(Base))
			{
				Error = FString::Printf(TEXT("父类 %s 已经有函数 %s，而且不能在蓝图里重写，换个名字"), *Parent->GetName(), *Name);
				return false;
			}
			if (Op->HasField(TEXT("inputs")) || Op->HasField(TEXT("outputs")))
			{
				Error = FString::Printf(TEXT("父类 %s 已经有函数 %s，这里是重写它，参数跟着父类走：去掉 inputs / outputs；要新建别的函数就换个名字"), *Parent->GetName(), *Name);
				return false;
			}
			if (const UK2Node_Event* Placed = FBlueprintEditorUtils::FindOverrideForFunction(BP, Base->GetOwnerClass(), FuncName))
			{
				Error = FString::Printf(TEXT("%s 已经用事件节点 %s 重写了，直接在事件图里改它"), *Name, *NodeId(Placed));
				return false;
			}
			UFunction* Overridden = nullptr;
			Signature = FBlueprintEditorUtils::GetOverrideFunctionClass(BP, FuncName, &Overridden);
			if (!Signature)
			{
				Signature = Base->GetOwnerClass();
			}
		}
		else if (!CheckNewName(BP, Name, NAME_None, Error))
		{
			return false;
		}
		if (UEdGraph* Stale = FindObject<UEdGraph>(BP, *Name))
		{
			// 以前删掉或撤掉的同名图还占着名字：让开，不然引擎会报 ensure
			Stale->Rename(nullptr, BP, REN_DoNotDirty | REN_DontCreateRedirectors);
		}
		UEdGraph* G = FBlueprintEditorUtils::CreateNewGraph(BP, FuncName, UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		if (!G)
		{
			Error = FString::Printf(TEXT("函数 %s 没建出来"), *Name);
			return false;
		}
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(BP, G, Signature == nullptr, Signature);
		UK2Node_FunctionEntry* Entry = nullptr;
		UK2Node_FunctionResult* Result = nullptr;
		for (UEdGraphNode* N : G->Nodes)
		{
			if (UK2Node_FunctionEntry* E = Cast<UK2Node_FunctionEntry>(N))
			{
				Entry = E;
			}
			else if (UK2Node_FunctionResult* Ret = Cast<UK2Node_FunctionResult>(N))
			{
				Result = Ret;
			}
		}
		if (!Entry)
		{
			Error = TEXT("新函数里没有入口节点");
			return false;
		}
		if (!AddPins(Entry, Op, TEXT("inputs"), EGPD_Output, Error))
		{
			return false;
		}
		if (Op->HasField(TEXT("outputs")))
		{
			Result = FBlueprintEditorUtils::FindOrCreateFunctionResultNode(Entry);
			if (!Result)
			{
				Error = TEXT("新函数里没有返回节点，outputs 加不上");
				return false;
			}
			if (!AddPins(Result, Op, TEXT("outputs"), EGPD_Input, Error))
			{
				return false;
			}
		}
		if (Bool(Op, TEXT("pure"), false) && !Signature)
		{
			Entry->AddExtraFlags(FUNC_BlueprintPure);
		}
		FreshEntries.Add(Entry);
		if (Result)
		{
			Res->SetStringField(TEXT("result"), NodeId(Result));
		}
		if (Signature)
		{
			Res->SetBoolField(TEXT("override"), true);
		}
		Res->SetStringField(TEXT("graph"), G->GetName());
		Res->SetStringField(TEXT("entry"), NodeId(Entry));
		// 参数是建完函数才加的，骨架类上还是没有参数的版本
		Structural(true);
		return true;
	}

	bool FEdit::OpRemoveFunction(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Name = Str(Op, TEXT("name"));
		UEdGraph* G = FindGraph(BP, Name, Error);
		if (!G)
		{
			return false;
		}
		if (!BP->FunctionGraphs.Contains(G) && !BP->MacroGraphs.Contains(G))
		{
			Error = FString::Printf(TEXT("%s 不是这个蓝图自己的函数或宏，不能删"), *Name);
			return false;
		}
		if (!G->bAllowDeletion || G->GetFName() == UEdGraphSchema_K2::FN_UserConstructionScript)
		{
			Error = FString::Printf(TEXT("%s 是蓝图自带的图（构造脚本、动画图这类），不能删"), *G->GetName());
			return false;
		}
		// 重写父类的函数：删掉以后调它的地方落回父类的实现，不用跟着删
		const bool bOverride = BP->ParentClass && BP->FunctionGraphs.Contains(G) && BP->ParentClass->FindFunctionByName(G->GetFName());
		const FUses Uses = bOverride ? FUses() : GraphUses(BP, G);
		if (RefuseUsed(Uses, Op, FString::Printf(TEXT("%s "), *G->GetName()), Error))
		{
			return false;
		}
		const FGraphShot Shot(BP, G);
		for (UEdGraphNode* N : Uses.Mine)
		{
			RemoveHealed(BP, N);
		}
		FBlueprintEditorUtils::RemoveGraph(BP, G, EGraphRemoveFlags::None);
		Shot.Report(BP, Res);
		NoteOthers(Uses, Res);
		Structural(true);
		return true;
	}

	// ---------- 类设置 ----------
	bool FEdit::OpAddInterface(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Want = Str(Op, TEXT("interface"));
		const UClass* I = FindClassByName(Want);
		if (AmbiguousClass(Want, I, Error))
		{
			return false;
		}
		if (!I || !I->IsChildOf(UInterface::StaticClass()))
		{
			Error = FString::Printf(TEXT("%s 不是接口"), *Want);
			return false;
		}
		if (!FBlueprintEditorUtils::ImplementNewInterface(BP, I->GetClassPathName()))
		{
			Error = FString::Printf(TEXT("接口 %s 没加上（可能已经实现了，或者函数名和已有的成员冲突）"), *I->GetName());
			return false;
		}
		Structural(true);
		return true;
	}

	bool FEdit::OpRemoveInterface(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Want = Str(Op, TEXT("interface"));
		const UClass* I = FindClassByName(Want);
		if (!I || !BP->ImplementedInterfaces.ContainsByPredicate([I](const FBPInterfaceDescription& D) { return D.Interface.Get() == I; }))
		{
			Error = FString::Printf(TEXT("%s 自己没有实现接口 %s（父类实现的要在父类里去掉）"), *BP->GetName(), *Want);
			return false;
		}
		const FGraphShot Shot(BP);
		FBlueprintEditorUtils::RemoveInterface(BP, I->GetClassPathName(), Bool(Op, TEXT("keepFunctions"), false));
		Shot.Report(BP, Res);
		Structural(true);
		return true;
	}

	bool FEdit::OpReparent(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Want = Str(Op, TEXT("parent"));
		UClass* Parent = FindClassByName(Want);
		if (!Parent)
		{
			Error = FString::Printf(TEXT("找不到父类 %s"), *Want);
			return false;
		}
		if (AmbiguousClass(Want, Parent, Error))
		{
			return false;
		}
		const UClass* Old = BP->ParentClass;
		if (Parent == Old)
		{
			Res->SetBoolField(TEXT("unchanged"), true);
			return true;
		}
		const UClass* Mine = BP->GeneratedClass;
		if (!FKismetEditorUtilities::CanCreateBlueprintOfClass(Parent) || (Mine && Parent->IsChildOf(Mine)))
		{
			Error = FString::Printf(TEXT("%s 不能当这个蓝图的父类"), *Parent->GetName());
			return false;
		}
		TArray<FString> Lost;
		if (!CheckReparent(BP, Parent, Bool(Op, TEXT("force"), false), Lost, Error))
		{
			return false;
		}
		const FGraphShot Shot(BP);
		KeptDefaults.KeepParent(BP);
		DoReparent(BP, Parent);
		Shot.Report(BP, Res);
		AddStrings(Res, TEXT("dataLoss"), Lost, 60);
		Structural(true);
		return true;
	}

	bool FEdit::OpSetDefault(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		if (!EnsureCompiled(Error))
		{
			return false;
		}
		UObject* CDO = BP->GeneratedClass ? BP->GeneratedClass->GetDefaultObject() : nullptr;
		if (!CDO)
		{
			Error = TEXT("这个蓝图还没有生成的类");
			return false;
		}
		return SetProp(CDO, FString(), Op, bDryRun, Res, Error);
	}

	// ---------- 组件 ----------
	bool FEdit::OpAddComponent(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Name = Str(Op, TEXT("name"));
		const FString ClassName = Str(Op, TEXT("class"));
		UClass* C = FindClassByName(ClassName);
		if (AmbiguousClass(ClassName, C, Error))
		{
			return false;
		}
		if (!C || !C->IsChildOf(UActorComponent::StaticClass()) || C->HasAnyClassFlags(CLASS_Abstract))
		{
			Error = FString::Printf(TEXT("%s 不是能加的组件类"), *ClassName);
			return false;
		}
		if (!Name.IsEmpty())
		{
			FreshSkeleton();
			if (!CheckNewName(BP, Name, NAME_None, Error))
			{
				return false;
			}
		}
		if (!AddComponent(BP, C, Name, Str(Op, TEXT("parent")), Bool(Op, TEXT("asRoot"), false), Res, Error))
		{
			return false;
		}
		Structural(true);
		return true;
	}

	bool FEdit::OpRemoveComponent(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Name = Str(Op, TEXT("name"));
		const FComponentRef Ref = FindComponentRef(BP, Name);
		if (!Ref.Own)
		{
			if (Ref.IsValid())
			{
				Error = FString::Printf(TEXT("组件 %s 是父类里的，不能在 %s 里删"), *Name, *BP->GetName());
			}
			else
			{
				Error = FString::Printf(TEXT("%s 里没有组件 %s"), *BP->GetName(), *Name);
			}
			return false;
		}
		const FUses Uses = MemberUses(BP, Ref.Own->GetVariableName());
		if (RefuseUsed(Uses, Op, FString::Printf(TEXT("组件 %s "), *Name), Error))
		{
			return false;
		}
		const FGraphShot Shot(BP);
		KeptDefaults.KeepComponent(BP, Ref.Own->GetVariableName());
		for (UEdGraphNode* N : Uses.Mine)
		{
			RemoveHealed(BP, N);
		}
		if (!RemoveComponent(BP, Ref.Own, Error))
		{
			return false;
		}
		Shot.Report(BP, Res);
		NoteOthers(Uses, Res);
		Structural(true);
		return true;
	}

	bool FEdit::OpSetComponent(const TSharedPtr<FJsonObject>& Op, TSharedPtr<FJsonObject>& Res, FString& Error)
	{
		const FString Name = Str(Op, TEXT("name"));
		// 自己的组件直接改模板；继承来的要按当前的父类和生成的类去找
		if (!FindComponentRef(BP, Name).Own && !EnsureCompiled(Error))
		{
			return false;
		}
		UActorComponent* Now = EditableTemplate(BP, Name, true, Error);
		if (!Now)
		{
			return false;
		}
		// 先拿现在生效的那个核对和试转：条件对不上、值没变就到此为止，不给本蓝图留下一份和父类一样的覆盖模板。
		// 父类的模板在引擎自带内容里时不能拿它试（会当成要改引擎内容拦下），直接建本蓝图的
		if (!IsEnginePackage(Now->GetOutermost()->GetName()))
		{
			if (!SetProp(Now, Name, Op, true, Res, Error))
			{
				return false;
			}
			if (bDryRun || NoChange(Res))
			{
				return true;
			}
		}
		UActorComponent* Template = EditableTemplate(BP, Name, false, Error);
		return Template && SetProp(Template, Name, Op, bDryRun, Res, Error);
	}
}
