// 见 UELinkBpDefaults.h
#include "UELinkBpDefaults.h"
#include "AgentPanelBridgeUtil.h"
#include "UELinkBpComponents.h"
#include "UELinkCompat.h"
#include "UELinkWrite.h"

#include "Components/ActorComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"

using namespace AgentPanel;

namespace UELinkBp
{
	FString JsonLine(const TSharedPtr<FJsonValue>& V)
	{
		FString Text;
		if (!V.IsValid())
		{
			return Text;
		}
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(V, FString(), Writer);
		return Text;
	}

	static UObject* KeptCdo(const UBlueprint* BP)
	{
		return BP && BP->GeneratedClass ? BP->GeneratedClass->GetDefaultObject() : nullptr;
	}

	static FString KeptKey(const FString& Object, const FString& Prop)
	{
		return Object + TEXT("|") + Prop;
	}

	static FString KeptText(UObject* Obj, const FProperty* Prop)
	{
		const void* Value = Prop->ContainerPtrToValuePtr<void>(Obj);
		FString Text;
		// 拿它自己当默认值：给空的话，结构体里等于零的成员会被略掉，写回去时就漏了
		Prop->ExportTextItem_Direct(Text, Value, Value, Obj, PPF_None);
		return Text;
	}

	/** 排序用：子蓝图按继承层数从浅到深，实例都在最后 */
	static int32 KeptOrder(const UObject& Obj)
	{
		if (!Obj.IsTemplate())
		{
			return MAX_int32;
		}
		int32 Depth = 0;
		for (const UClass* C = Obj.GetClass(); C; C = C->GetSuperClass())
		{
			++Depth;
		}
		return Depth;
	}

	/** 类默认对象（第一个）和跟着它走的：子蓝图的默认对象、放进关卡和别的资源里的实例。预览、PIE、重编译留下的旧对象不算 */
	static TArray<UObject*> KeptHolders(const UBlueprint* BP)
	{
		TArray<UObject*> Out;
		UObject* Cdo = KeptCdo(BP);
		if (!Cdo)
		{
			return Out;
		}
		TArray<UObject*> All;
		Cdo->GetArchetypeInstances(All);
		for (UObject* One : All)
		{
			if (!IsValid(One) || One == Cdo || One->GetClass()->HasAnyClassFlags(CLASS_NewerVersionExists))
			{
				continue;
			}
			const EWriteScope Scope = WriteScopeOf(One);
			if (Scope == EWriteScope::Asset || Scope == EWriteScope::EditorLevel)
			{
				Out.Add(One);
			}
		}
		Out.Sort([](const UObject& A, const UObject& B) { return KeptOrder(A) < KeptOrder(B); });
		Out.Insert(Cdo, 0);
		return Out;
	}

	// ---------- 抄下来 ----------
	void FDefaultsKept::Keep(UObject* Obj, FProperty* Prop, bool bAlways)
	{
		// 只管用户在细节面板里能设的值；组件指针、内嵌子对象由引擎重建，照抄文本会指到旧对象上
		const uint64 Never = CPF_EditConst | CPF_Transient | CPF_DuplicateTransient | CPF_InstancedReference | CPF_ContainsInstancedReference | CPF_PersistentInstance;
		if (!Prop->HasAnyPropertyFlags(CPF_Edit) || Prop->HasAnyPropertyFlags(Never) || Prop->ArrayDim != 1 || Prop->IsA<FDelegateProperty>() || Prop->IsA<FMulticastDelegateProperty>())
		{
			return;
		}
		const void* Value = Prop->ContainerPtrToValuePtr<void>(Obj);
		const FObjectProperty* Ref = CastField<FObjectProperty>(Prop);
		const UObject* Held = Ref ? Ref->GetObjectPropertyValue(Value) : nullptr;
		if (Held && Held->IsIn(Obj))
		{
			return;
		}
		const UClass* Owner = Prop->GetOwnerClass();
		UObject* Base = Obj->GetArchetype();
		if (!bAlways && Owner && Base && Base->IsA(Owner) && Prop->Identical(Value, Prop->ContainerPtrToValuePtr<void>(Base), PPF_None))
		{
			// 和默认值一样的不用抄：默认值写回去时会跟着变
			return;
		}
		const FString Path = Obj->GetPathName();
		const FString Key = KeptKey(Path, Prop->GetName());
		if (Seen.Contains(Key))
		{
			return;
		}
		Seen.Add(Key);
		FValue One;
		One.Object = Path;
		One.Prop = Prop->GetFName();
		One.Text = KeptText(Obj, Prop);
		Values.Add(One);
	}

	void FDefaultsKept::KeepAll(UObject* Obj, bool bAlways)
	{
		for (TFieldIterator<FProperty> It(Obj->GetClass()); It; ++It)
		{
			Keep(Obj, *It, bAlways);
		}
	}

	void FDefaultsKept::KeepVariable(UBlueprint* BP, const FName Name)
	{
		bool bCdo = true;
		for (UObject* One : KeptHolders(BP))
		{
			if (FProperty* Prop = FindFProperty<FProperty>(One->GetClass(), Name))
			{
				Keep(One, Prop, bCdo);
			}
			bCdo = false;
		}
	}

	void FDefaultsKept::KeepComponent(UBlueprint* BP, const FName Name)
	{
		for (UObject* One : KeptHolders(BP))
		{
			UObject* Comp = One->IsTemplate() ? nullptr : StaticFindObjectFast(UActorComponent::StaticClass(), One, Name);
			if (Comp)
			{
				KeepAll(Comp, false);
			}
		}
	}

	void FDefaultsKept::KeepParent(UBlueprint* BP)
	{
		bool bCdo = true;
		for (UObject* One : KeptHolders(BP))
		{
			KeepAll(One, bCdo);
			TArray<UObject*> Subs;
			GetObjectsWithOuter(One, Subs, UELINK_OUTER_NESTED(false));
			for (UObject* Sub : Subs)
			{
				if (IsValid(Sub) && Sub->IsA<UActorComponent>() && !Sub->HasAnyFlags(RF_Transient))
				{
					KeepAll(Sub, bCdo);
				}
			}
			bCdo = false;
		}
		bReparented = true;
	}

	void FDefaultsKept::Wrote(UBlueprint* BP, const FString& Component, const FString& Path, const TSharedPtr<FJsonValue>& Prev)
	{
		const auto IsSame = [&Component, &Path](const FWrote& Old) { return Old.Component == Component && Old.Path == Path; };
		FWrote One;
		One.Component = Component;
		One.Path = Path;
		if (!Touched.ContainsByPredicate(IsSame))
		{
			Touched.Add(One);
		}
		if (Component.IsEmpty())
		{
			int32 End = 0;
			while (End < Path.Len() && Path[End] != TEXT('.') && Path[End] != TEXT('['))
			{
				++End;
			}
			// 动手前的整个值已经抄过了：这时的原值是换过类型、换过父类以后的，照它写回去反而错
			const UObject* Cdo = KeptCdo(BP);
			if (Cdo && Seen.Contains(KeptKey(Cdo->GetPathName(), Path.Left(End))))
			{
				return;
			}
		}
		else if (bReparented && !FindComponentRef(BP, Component).Own)
		{
			// 同上，新父类带来的组件
			return;
		}
		if (!Writes.ContainsByPredicate(IsSame))
		{
			One.Prev = Prev;
			Writes.Add(One);
		}
	}

	FDefaultsKept FDefaultsKept::After(UBlueprint* BP) const
	{
		FDefaultsKept Out;
		if (bReparented)
		{
			Out.KeepParent(BP);
		}
		else if (Values.Num())
		{
			// 改类型、改名、删变量会重新生成整个类：把自己的变量都抄一份，不去猜哪个会变
			for (const FBPVariableDescription& V : BP->NewVariables)
			{
				Out.KeepVariable(BP, V.VarName);
			}
		}
		for (const FWrote& One : Touched)
		{
			FString Ignored;
			UObject* Target = One.Component.IsEmpty() ? KeptCdo(BP) : EditableTemplate(BP, One.Component, true, Ignored);
			FResolved Now;
			// 写完又删掉的变量、组件：没有值可抄
			if (Target && Target->GetOutermost() == BP->GetOutermost() && ResolvePath(Target->GetClass(), Target, Target, One.Path, Now, Ignored))
			{
				Out.Wrote(BP, One.Component, One.Path, ToJson(Now.Prop, Now.Value, 0));
			}
		}
		return Out;
	}

	// ---------- 写回去 ----------
	/** 按抄下来的文本写一个属性，还跟着它的子蓝图和实例一起回去。写完再读一遍，对不上返回 false */
	static bool PutKeptText(UObject* Obj, FProperty* Prop, const FString& Text)
	{
		const FString Path = Obj->GetPathName();
		void* Temp = Prop->AllocateAndInitializeValue();
		const bool bRead = Prop->ImportText_Direct(*Text, Temp, Obj, PPF_None) != nullptr;
		if (bRead)
		{
			FDefaultPropagator Follow(Obj, Prop->GetName());
			Follow.Collect();
			UPackage* Pkg = Obj->GetOutermost();
			const bool bWasClean = !Pkg->IsDirty();
			Obj->PreEditChange(Prop);
			Prop->CopyCompleteValue(Prop->ContainerPtrToValuePtr<void>(Obj), Temp);
			FPropertyChangedEvent Ev(Prop, EPropertyChangeType::ValueSet);
			Ev.MemberProperty = Prop;
			Obj->PostEditChangeProperty(Ev);
			int32 Count = 0;
			TArray<FString> Skipped;
			Follow.Apply(Count, Skipped);
			// 放回的就是文件里存着的值，不用保存
			if (bWasClean && Pkg->IsDirty())
			{
				Pkg->SetDirtyFlag(false);
			}
		}
		Prop->DestroyAndFreeValue(Temp);
		// 通知关卡里的 Actor 会重跑构造脚本、换掉组件，所以按路径重新找
		UObject* Now = bRead ? StaticFindObject(UObject::StaticClass(), nullptr, *Path) : nullptr;
		const FProperty* Back = Now ? FindFProperty<FProperty>(Now->GetClass(), Prop->GetFName()) : nullptr;
		return Back && KeptText(Now, Back).Equals(Text, ESearchCase::CaseSensitive);
	}

	TArray<FString> FDefaultsKept::Restore(UBlueprint* BP) const
	{
		TArray<FString> Stuck;
		const UObject* Cdo = KeptCdo(BP);
		for (const FValue& One : Values)
		{
			UObject* Obj = StaticFindObject(UObject::StaticClass(), nullptr, *One.Object);
			FProperty* Prop = Obj ? FindFProperty<FProperty>(Obj->GetClass(), One.Prop) : nullptr;
			if (Obj && !Prop)
			{
				// 变量是这一批里加了又删的，撤完本来就没有
				continue;
			}
			if (!Obj || (!KeptText(Obj, Prop).Equals(One.Text, ESearchCase::CaseSensitive) && !PutKeptText(Obj, Prop, One.Text)))
			{
				Stuck.Add(Obj && Obj == Cdo ? One.Prop.ToString() : One.Object + TEXT(".") + One.Prop.ToString());
			}
		}
		// 倒着来：后写的路径可能在先写的数组里面，先把里面的还原
		for (int32 i = Writes.Num() - 1; i >= 0; --i)
		{
			const FWrote& One = Writes[i];
			FString Ignored;
			UObject* Target = One.Component.IsEmpty() ? KeptCdo(BP) : EditableTemplate(BP, One.Component, true, Ignored);
			FResolved Now;
			// 组件、变量是这一批里加的，撤完已经不在了
			if (!Target || !ResolvePath(Target->GetClass(), Target, Target, One.Path, Now, Ignored))
			{
				continue;
			}
			const FString Want = JsonLine(One.Prev);
			if (JsonLine(ToJson(Now.Prop, Now.Value, 0)).Equals(Want, ESearchCase::CaseSensitive))
			{
				continue;
			}
			FWriteResult W;
			// 覆盖模板撤掉以后拿到的是父蓝图的模板，那是别的资源，不能往里写
			if (Target->GetOutermost() != BP->GetOutermost() || !WriteProperty(Target, One.Path, One.Prev, false, W, Ignored) || !JsonLine(W.Value).Equals(Want, ESearchCase::CaseSensitive))
			{
				Stuck.Add(One.Component.IsEmpty() ? One.Path : One.Component + TEXT(".") + One.Path);
			}
		}
		const int32 Total = Stuck.Num();
		if (Total > 20)
		{
			Stuck.SetNum(20);
			Stuck.Add(FString::Printf(TEXT("等 %d 个"), Total));
		}
		return Stuck;
	}
}
