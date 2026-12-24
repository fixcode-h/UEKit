// 写属性的唯一入口和它的几个判断（说明见 UELinkWrite.h）
#include "UELinkWrite.h"
#include "AgentPanelBridgeUtil.h"
#include "UELinkPropJson.h"

#include "Components/SceneComponent.h"
#include "Engine/EngineTypes.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace AgentPanel
{
	FEditHooks& EditHooks()
	{
		static FEditHooks GUELinkEditHooks;
		return GUELinkEditHooks;
	}

	EWriteScope WriteScopeOf(const UObject* Owner)
	{
		if (!Owner)
		{
			return EWriteScope::Runtime;
		}
		const UPackage* Pkg = Owner->GetOutermost();
		const bool bTransient = Pkg == GetTransientPackage();
		// 类默认值、组件模板先判断：它们有时也查得到世界，但改的是资源
		if (Owner->IsTemplate())
		{
			return bTransient ? EWriteScope::Runtime : EWriteScope::Asset;
		}
		if (Pkg->HasAnyPackageFlags(PKG_PlayInEditor))
		{
			return EWriteScope::Runtime;
		}
		if (const UWorld* World = Owner->GetWorld())
		{
			const EWorldType::Type Type = World->WorldType;
			if (Type == EWorldType::EditorPreview)
			{
				return EWriteScope::Preview;
			}
			if (Type == EWorldType::PIE || Type == EWorldType::Game || Type == EWorldType::GamePreview || Type == EWorldType::GameRPC)
			{
				return EWriteScope::Runtime;
			}
			// 编辑器子系统、编辑器工具界面也认当前打开的世界，但它们在临时包里，不属于关卡
			if (Type == EWorldType::Editor && !bTransient)
			{
				return EWriteScope::EditorLevel;
			}
		}
		return bTransient ? EWriteScope::Runtime : EWriteScope::Asset;
	}

	bool IsEnginePackage(const FString& PackageName)
	{
		// 临时包的名字也以 /Engine/ 开头；/Script 是 C++ 模块，没有文件
		if (!PackageName.StartsWith(TEXT("/")) || PackageName == TEXT("/Engine/Transient") || PackageName.StartsWith(TEXT("/Script/")) || PackageName.StartsWith(TEXT("/Temp/")) || PackageName.StartsWith(TEXT("/Memory/")))
		{
			return false;
		}
		if (PackageName.StartsWith(TEXT("/Engine/")))
		{
			return true;
		}
		// 引擎目录里的插件（/Niagara、/CommonUI、商城装进引擎的）挂载点各不相同，按文件在不在引擎目录下判断
		FString File;
		return FPackageName::TryConvertLongPackageNameToFilename(PackageName, File) && FPaths::IsUnderDirectory(File, FPaths::EngineDir());
	}

	bool RejectEngineContent(const UObject* Obj, FString& Error)
	{
		const UPackage* Pkg = Obj ? Obj->GetOutermost() : nullptr;
		if (!Pkg || !IsEnginePackage(Pkg->GetName()))
		{
			return false;
		}
		Error = FString::Printf(TEXT("%s 是引擎自带的内容，改它会影响本机所有项目：先用 asset.duplicate 复制到 /Game 下，再改复制出来的那份"), *Pkg->GetName());
		return true;
	}

	bool SamePropValue(const FProperty* Prop, const void* A, const void* B)
	{
		// Identical 一次只比一项
		const int32 Step = Prop->GetSize() / FMath::Max(1, Prop->ArrayDim);
		for (int32 i = 0; i < Prop->ArrayDim; ++i)
		{
			if (!Prop->Identical(static_cast<const uint8*>(A) + i * Step, static_cast<const uint8*>(B) + i * Step, PPF_None))
			{
				return false;
			}
		}
		return true;
	}

	// 不用匿名命名空间：单体编译时和别的文件的同名小函数会撞
	namespace WriteImpl
	{
		constexpr int32 GWriteMaxNotPropagated = 10;

		/** 按路径在 Obj 自己身上取值；路径穿过引用落到别的对象上的不算 */
		bool ResolveOn(UObject* Obj, const FString& Path, FResolved& R)
		{
			FString Ignored;
			return Obj && ResolvePath(Obj->GetClass(), Obj, Obj, Path, R, Ignored) && R.Owner == Obj;
		}

		/** 值里有内嵌子对象：每个实例各有一份，照抄指针会让它们都指到默认值里的那一个 */
		bool HoldsInstanced(const FResolved& R)
		{
			if (R.Prop->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference | CPF_PersistentInstance))
			{
				return true;
			}
			const FObjectProperty* OP = CastField<FObjectProperty>(R.Prop);
			const UObject* Held = OP ? OP->GetObjectPropertyValue(R.Value) : nullptr;
			return Held && R.Owner && Held->IsIn(R.Owner);
		}

		/**
		 * 会跟着默认值走的对象：正在 PIE 的、重编译留下的旧类上的不碰。
		 * PIE 里的界面和子系统不在 PIE 的关卡包里、在临时包里，光看包的标志认不出来；记进撤回记录会让 PIE 的世界停了也放不掉
		 */
		bool CanFollow(const UObject* Inst)
		{
			return IsValid(Inst) && !Inst->GetClass()->HasAnyClassFlags(CLASS_NewerVersionExists) && WriteScopeOf(Inst) != EWriteScope::Runtime;
		}

		void AddSkipped(TArray<FString>& To, const FString& Line)
		{
			if (To.Num() < GWriteMaxNotPropagated)
			{
				To.AddUnique(Line);
			}
		}

		/** 根组件的变换就是 Actor 在关卡里的位置：要让 Actor 自己知道移动过（重跑构造脚本、更新附着的东西） */
		void NotifyMoved(UObject* Obj, const FName Member)
		{
#if WITH_EDITOR
			const USceneComponent* Comp = Cast<USceneComponent>(Obj);
			AActor* Act = Comp ? Comp->GetOwner() : nullptr;
			const FString Name = Member.ToString();
			if (Act && !Act->IsTemplate() && Act->GetRootComponent() == Comp && (Name == TEXT("RelativeLocation") || Name == TEXT("RelativeRotation") || Name == TEXT("RelativeScale3D")))
			{
				Act->PostEditMove(true);
			}
#endif
		}
	}

	// ---------- 传给子蓝图和实例 ----------
	FDefaultPropagator::FDefaultPropagator(UObject* InOwner, const FString& InOwnerPath) : Owner(InOwner), OwnerPath(InOwnerPath)
	{
	}

	void FDefaultPropagator::Collect()
	{
		Same.Reset();
		Different.Reset();
#if WITH_EDITOR
		UObject* Obj = Owner.Get();
		// C++ 类的默认值改了不存盘，重启就回去，不往下传
		if (!Obj || !Obj->IsTemplate() || Obj->GetOutermost()->HasAnyPackageFlags(PKG_CompiledIn))
		{
			return;
		}
		FResolved From;
		if (!WriteImpl::ResolveOn(Obj, OwnerPath, From))
		{
			return;
		}
		const bool bInstanced = WriteImpl::HoldsInstanced(From);
		TArray<UObject*> Instances;
		Obj->GetArchetypeInstances(Instances);
		TSet<const UObject*> Equal;
		for (UObject* Inst : Instances)
		{
			if (!WriteImpl::CanFollow(Inst))
			{
				continue;
			}
			if (bInstanced)
			{
				WriteImpl::AddSkipped(Different, Inst->GetPathName() + TEXT("（内嵌子对象不能照抄，要改就单独改它）"));
				continue;
			}
			FResolved To;
			if (WriteImpl::ResolveOn(Inst, OwnerPath, To) && To.Prop->SameType(From.Prop) && SamePropValue(From.Prop, From.Value, To.Value))
			{
				Equal.Add(Inst);
			}
			else
			{
				WriteImpl::AddSkipped(Different, Inst->GetPathName() + TEXT("（自己改过这个值）"));
			}
		}
		// 中间那层子蓝图改过这个值时，它下面的实例正好等于旧值也是自己改的，不能跟着变。模板排在实例前面：
		// 关卡里的 Actor 重跑构造脚本时组件从模板重建，模板要先是新值
		TArray<TWeakObjectPtr<UObject>> Live;
		for (UObject* Inst : Instances)
		{
			if (!Equal.Contains(Inst))
			{
				continue;
			}
			const UObject* Up = Inst->GetArchetype();
			while (Up && Up != Obj && Equal.Contains(Up))
			{
				Up = Up->GetArchetype();
			}
			if (Up != Obj)
			{
				WriteImpl::AddSkipped(Different, Inst->GetPathName() + TEXT("（跟的是中间那层子蓝图的值）"));
				continue;
			}
			(Inst->IsTemplate() ? Same : Live).Add(Inst);
		}
		Same.Append(Live);
#endif
	}

	void FDefaultPropagator::Apply(int32& OutCount, TArray<FString>& OutSkipped)
	{
#if WITH_EDITOR
		UObject* Obj = Owner.Get();
		for (const TWeakObjectPtr<UObject>& Weak : Same)
		{
			// 通知一个实例可能重跑构造脚本、换掉别的组件，所以每次都重新取，不留着指针
			FResolved From;
			FResolved To;
			UObject* Inst = Weak.Get();
			if (!Inst || !WriteImpl::ResolveOn(Obj, OwnerPath, From))
			{
				continue;
			}
			if (WriteImpl::HoldsInstanced(From))
			{
				WriteImpl::AddSkipped(Different, Inst->GetPathName() + TEXT("（内嵌子对象不能照抄，要改就单独改它）"));
				continue;
			}
			if (!WriteImpl::ResolveOn(Inst, OwnerPath, To) || !To.Prop->SameType(From.Prop))
			{
				WriteImpl::AddSkipped(Different, Inst->GetPathName() + TEXT("（没有这个属性路径）"));
				continue;
			}
			UPackage* Pkg = Inst->GetOutermost();
			const bool bCount = Pkg != GetTransientPackage() && !Inst->HasAnyFlags(RF_Transient);
			// 实例的值又和默认值一样了，关卡和子蓝图的文件里本来就不存它，不用保存。引擎的 PreEditChange 会顺手标脏，做完还原
			const bool bWasClean = Pkg != Obj->GetOutermost() && !Pkg->IsDirty();
			Inst->SetFlags(RF_Transactional);
			Inst->Modify(false);
			Inst->PreEditChange(To.Prop);
			To.Prop->CopyCompleteValue(To.Value, From.Value);
			FPropertyChangedEvent Ev(To.Prop, EPropertyChangeType::ValueSet);
			Ev.MemberProperty = To.Member;
			Inst->PostEditChangeProperty(Ev);
			if (bWasClean && Pkg->IsDirty())
			{
				Pkg->SetDirtyFlag(false);
			}
			OutCount += bCount ? 1 : 0;
		}
#endif
		for (const FString& Line : Different)
		{
			WriteImpl::AddSkipped(OutSkipped, Line);
		}
	}

	// ---------- 写 ----------
	bool CheckWritable(UObject* Target, const FResolved& R, FString& Error)
	{
		if (!R.bEditable)
		{
			Error = FString::Printf(TEXT("不能改 %s"), *R.ReadOnlyWhy);
			return false;
		}
		UObject* Owner = R.Owner;
		if (!Target || !Owner)
		{
			Error = TEXT("没有要改的对象");
			return false;
		}
		const EWriteScope Scope = WriteScopeOf(Owner);
		if (Scope == EWriteScope::Preview)
		{
			Error = FString::Printf(TEXT("%s 在蓝图编辑器的预览场景里，改了不会保存：改它的资源（类默认值写蓝图的路径，组件用 bp.edit 的 set_component）"), *Owner->GetPathName());
			return false;
		}
		if (Scope != EWriteScope::Runtime)
		{
			// 路径穿过引用到了另一个包：权限、占用、签出都是按入参那个包查的，不能顺手把别的资源改了
			if (Owner->GetOutermost() != Target->GetOutermost())
			{
				Error = FString::Printf(TEXT("这个路径穿过引用指到了另一个资源 %s，这样改的是磁盘上的它，没有改。确实要改就 path 直接写 %s，prop 写 %s"), *Owner->GetOutermost()->GetName(), *Owner->GetPathName(), *R.OwnerPath);
				return false;
			}
			if (RejectEngineContent(Owner, Error))
			{
				return false;
			}
		}
		return true;
	}

	void CommitValue(const FResolved& R, const void* NewValue, EPropertyChangeType::Type Change, FWriteResult& Out)
	{
		UObject* Owner = R.Owner;
		// 写完通知编辑器时，关卡里的蓝图 Actor 会重跑构造脚本、换掉组件，所以先记下路径，之后按它重新找
		const TWeakObjectPtr<UObject> Alive(Owner);
		const FString OwnerName = Owner->GetPathName();
		const FName Member = R.Member ? R.Member->GetFName() : NAME_None;
		Out.Scope = WriteScopeOf(Owner);
		// 读不回来时用转换好的值兜底
		Out.Value = ToJson(R.Prop, NewValue, 0);
		FDefaultPropagator Follow(Owner, R.OwnerPath);
		Follow.Collect();
#if WITH_EDITOR
		// 没有这个标志的对象引擎不往事务里记，撤回时会悄悄少撤一个
		Owner->SetFlags(RF_Transactional);
		Owner->Modify(false);
		Owner->PreEditChange(R.Prop);
#endif
		R.Prop->CopyCompleteValue(R.Value, NewValue);
#if WITH_EDITOR
		FPropertyChangedEvent Ev(R.Prop, Change);
		Ev.MemberProperty = R.Member;
		Owner->PostEditChangeProperty(Ev);
#endif
		Follow.Apply(Out.Propagated, Out.NotPropagated);
		const auto Current = [&Alive, &OwnerName]() -> UObject*
		{
			UObject* Found = Alive.Get();
			return Found ? Found : StaticFindObject(UObject::StaticClass(), nullptr, *OwnerName);
		};
		if (Out.Scope == EWriteScope::EditorLevel)
		{
			WriteImpl::NotifyMoved(Current(), Member);
		}
		FResolved Back;
		if (WriteImpl::ResolveOn(Current(), R.OwnerPath, Back))
		{
			Out.Value = ToJson(Back.Prop, Back.Value, 0);
		}
	}

	bool WriteProperty(UObject* Target, const FString& Path, const TSharedPtr<FJsonValue>& Value, bool bDryRun, FWriteResult& Out, FString& Error)
	{
		if (!Target)
		{
			Error = TEXT("没有要改的对象");
			return false;
		}
		FResolved R;
		if (!ResolvePath(Target->GetClass(), Target, Target, Path, R, Error) || !CheckWritable(Target, R, Error))
		{
			return false;
		}
		Out.Scope = WriteScopeOf(R.Owner);
		Out.Prev = ToJson(R.Prop, R.Value, 0);
		const FTempValue New(R.Prop, R.Value);
		if (!FromJson(R.Prop, New.Get(), Value, Error))
		{
			return false;
		}
		if (bDryRun)
		{
			Out.Value = ToJson(R.Prop, New.Get(), 0);
			return true;
		}
		CommitValue(R, New.Get(), EPropertyChangeType::ValueSet, Out);
		return true;
	}
}
