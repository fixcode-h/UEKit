// set 和 call（见 UELinkWriteOps.h，协议文档「属性」「函数」两节）。
// 先分清改的是什么（WriteScopeOf）：资源和编辑器里打开的关卡包进编辑器事务、标脏，能用 asset.undo 撤；PIE 和游戏里的对象走 setter，停下就没了。
#include "UELinkWriteOps.h"
#include "AgentPanelBridge.h"
#include "AgentPanelBridgeUtil.h"
#include "AgentPanelUmg.h"
#include "UELinkPropEdit.h"
#include "UELinkPropJson.h"
#include "UELinkWrite.h"

#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/Script.h"
#include "UObject/UnrealType.h"

namespace AgentPanel
{
	// 不用匿名命名空间：单体编译时和别的文件的同名小函数会撞
	namespace WriteOps
	{
		bool PlayingInEditor()
		{
			if (GEngine)
			{
				for (const FWorldContext& Context : GEngine->GetWorldContexts())
				{
					if (Context.WorldType == EWorldType::PIE && Context.World())
					{
						return true;
					}
				}
			}
			return false;
		}

		/** 编辑器事务：没有编辑器模块的进程里（游戏、专用服务器）两头都是空操作 */
		struct FHookTx
		{
			FString Id;
			TSet<UPackage*> Before;
			/** 记过动手前的脏包：没记过就不能比，不然会把原来就没保存的都算成这次弄脏的 */
			bool bCompared = false;

			/** 记下动手前哪些包没保存；不开事务的调用单独用它 */
			void Watch()
			{
				if (EditHooks().DirtyNow)
				{
					Before = EditHooks().DirtyNow();
					bCompared = true;
				}
			}

			/** 比动手前多出来的没保存的包，记进「面板改过」的列表并写进 dirtied */
			void TrackDirty(TSharedPtr<FJsonObject>& Out) const
			{
				if (bCompared && EditHooks().TrackNewDirty)
				{
					EditHooks().TrackNewDirty(Before, Out);
				}
			}

			/** 用户正在拖动或编辑时返回 false 并写 Error，调用方就不要改 */
			bool Begin(const FString& Summary, FString& Error)
			{
				const FEditHooks& Hooks = EditHooks();
				Watch();
				if (!Hooks.BeginTx)
				{
					return true;
				}
				FString Why;
				Id = Hooks.BeginTx(Summary, Why);
				if (Id.IsEmpty() && !Why.IsEmpty())
				{
					Error = Why;
					return false;
				}
				return true;
			}

			/** 没改成：撤掉这一步，撤不掉的原因接在 Error 后面 */
			void Cancel(FString& Error)
			{
				FString Why;
				if (!Id.IsEmpty() && EditHooks().EndTx && !EditHooks().EndTx(Id, false, Why))
				{
					Error += TEXT("。") + Why;
				}
				Id.Reset();
			}

			/**
			 * 调完函数：函数改没改东西不知道，按撤销记录看——留下了记录才回 tx、才把 Target 标脏，什么都没变时不凭空多出一个「没保存」。
			 * 函数自己标脏的包由脏包比对列进 dirtied
			 */
			void KeepIfChanged(UObject* Target, TSharedPtr<FJsonObject>& Out)
			{
				const FEditHooks& Hooks = EditHooks();
				FString Why;
				if (!Id.IsEmpty() && Hooks.EndTx && Hooks.EndTx(Id, true, Why))
				{
					Out->SetStringField(TEXT("tx"), Id);
					if (Target && Hooks.NoteDirty && !Target->GetOutermost()->HasAnyPackageFlags(PKG_CompiledIn))
					{
						Hooks.NoteDirty(Target);
					}
				}
				Id.Reset();
				TrackDirty(Out);
			}

			/** 改成了：标脏、记下连带弄脏的包、结束事务，把 tx 写进回包 */
			void Keep(UObject* Changed, TSharedPtr<FJsonObject>& Out)
			{
				const FEditHooks& Hooks = EditHooks();
				// C++ 类的默认值（项目设置这类）没有能存的包，不标
				if (Changed && !Changed->GetOutermost()->HasAnyPackageFlags(PKG_CompiledIn))
				{
					if (Hooks.NoteDirty)
					{
						Hooks.NoteDirty(Changed);
					}
					else
					{
						Changed->MarkPackageDirty();
						DirtyPackages().Add(Changed->GetOutermost()->GetName());
					}
				}
				TrackDirty(Out);
				FString Why;
				if (!Id.IsEmpty() && Hooks.EndTx && Hooks.EndTx(Id, true, Why))
				{
					Out->SetStringField(TEXT("tx"), Id);
				}
				Id.Reset();
			}
		};

		const TCHAR* ScopeName(EWriteScope Scope)
		{
			switch (Scope)
			{
			case EWriteScope::Asset: return TEXT("asset");
			case EWriteScope::EditorLevel: return TEXT("level");
			default: return TEXT("runtime");
			}
		}

		/** 一次 set 要用的东西：三种写法（整体写值、容器按钮、新建内嵌子对象）共用 */
		struct FSetRequest
		{
			UObject* Target = nullptr;
			UObject* Owner = nullptr;
			FResolved R;
			TSharedPtr<FJsonObject> Args;
			/** array 给了是容器按钮（数组 add / insert / duplicate / remove / clear，集合和映射按 key add / remove / clear） */
			FString ArrayOp;
			/** 只给 class 是给对象属性新建内嵌子对象（2.13.0） */
			FString NewClass;
			EPropertyChangeType::Type Change = EPropertyChangeType::ValueSet;

			bool IsValueWrite() const { return ArrayOp.IsEmpty() && NewClass.IsEmpty(); }
			TSharedPtr<FJsonValue> Value() const { return Args->TryGetField(TEXT("value")); }

			/** 在临时值上做一遍。bCheckOnly 时不建子对象，只看参数行不行；失败时对象上什么都没变 */
			bool Edit(void* Temp, bool bCheckOnly, TSharedPtr<FJsonObject>& Out, FString& Error)
			{
				if (!ArrayOp.IsEmpty())
				{
					return EditContainer(R.Prop, Temp, Owner, Args, bCheckOnly, Change, Out, Error);
				}
				if (NewClass.IsEmpty())
				{
					return FromJson(R.Prop, Temp, Value(), Error);
				}
				FObjectPropertyBase* OP = CastField<FObjectPropertyBase>(R.Prop);
				if (!OP)
				{
					Error = FString::Printf(TEXT("%s 是 %s，不是对象属性，不能按 class 新建子对象"), *R.Prop->GetName(), *TypeOf(R.Prop));
					return false;
				}
				if (bCheckOnly)
				{
					return CheckInstanceClass(OP, Owner, NewClass, Error) != nullptr;
				}
				UObject* Created = NewInstance(OP, Owner, NewClass, Error);
				if (!Created)
				{
					return false;
				}
				OP->SetObjectPropertyValue(Temp, Created);
				Out->SetStringField(TEXT("created"), Created->GetPathName());
				return true;
			}
		};

		/** 资源和编辑器关卡：先核对，再开事务真改；中途失败什么都不留 */
		bool WriteTracked(FSetRequest& Q, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
			FHookTx Tx;
			// C++ 类的默认值（项目设置这类）引擎不记进事务，开了也是空的：回了 tx 却撤不回来，不如让调用方按 prev 写回
			const bool bNative = Q.Owner->GetOutermost()->HasAnyPackageFlags(PKG_CompiledIn);
			if (!bNative && !Tx.Begin(FString::Printf(TEXT("%s.%s"), *Q.Owner->GetName(), *Q.R.OwnerPath), Error))
			{
				return false;
			}
			const FTempValue New(Q.R.Prop, Q.R.Value);
			if (!Q.Edit(New.Get(), false, Out, Error))
			{
				Tx.Cancel(Error);
				return false;
			}
			FWriteResult Res;
			const TWeakObjectPtr<UObject> Alive(Q.Owner);
			CommitValue(Q.R, New.Get(), Q.Change, Res);
			// 组件可能随构造脚本换了一个，标脏用 Target 也行：上面已经核对过两个在同一个包里
			Tx.Keep(Alive.IsValid() ? Alive.Get() : Q.Target, Out);
			Out->SetField(TEXT("value"), Res.Value);
			if (Res.Propagated > 0)
			{
				Out->SetNumberField(TEXT("propagated"), Res.Propagated);
			}
			if (Res.NotPropagated.Num())
			{
				TArray<TSharedPtr<FJsonValue>> Lines;
				for (const FString& Line : Res.NotPropagated)
				{
					Lines.Add(MakeShared<FJsonValueString>(Line));
				}
				Out->SetArrayField(TEXT("notPropagated"), Lines);
			}
			return true;
		}

		/** 运行时对象：值走属性的 setter，界面和逻辑才会跟着变（UMG 的 Visibility、颜色等只写内存不会刷新到屏幕上） */
		bool WriteRuntime(FSetRequest& Q, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
			const TWeakObjectPtr<UObject> Alive(Q.Target);
			if (Q.IsValueWrite())
			{
				if (!SetRuntimeValue(Q.Owner, Q.R, Q.Value(), Error))
				{
					return false;
				}
			}
			else
			{
				const FTempValue New(Q.R.Prop, Q.R.Value);
				if (!Q.Edit(New.Get(), false, Out, Error))
				{
					return false;
				}
				Q.R.Prop->CopyCompleteValue(Q.R.Value, New.Get());
			}
			// setter 里可能重建数组、销毁对象：重新按路径取，不读旧指针
			FResolved Back;
			FString Ignored;
			if (Alive.IsValid() && ResolvePath(Q.Target->GetClass(), Q.Target, Q.Target, Str(Q.Args, TEXT("prop")), Back, Ignored))
			{
				Out->SetField(TEXT("value"), ToJson(Back.Prop, Back.Value, 0));
			}
			return true;
		}

		bool RunSet(const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
			FSetRequest Q;
			Q.Args = A;
			Q.Target = FindObjectByPath(Str(A, TEXT("path")), Bool(A, TEXT("load"), true), Error);
			if (!Q.Target)
			{
				return false;
			}
			if (Cast<UClass>(Q.Target))
			{
				Error = TEXT("这是类本身，不能改：改默认值打开它的资源，改运行中的表现选运行时实例");
				return false;
			}
			if (!ResolvePath(Q.Target->GetClass(), Q.Target, Q.Target, Str(A, TEXT("prop")), Q.R, Error) || !CheckWritable(Q.Target, Q.R, Error))
			{
				return false;
			}
			Q.Owner = Q.R.Owner;
			Q.ArrayOp = Str(A, TEXT("array"));
			Q.NewClass = Str(A, TEXT("class"));
			const EWriteScope Scope = WriteScopeOf(Q.Owner);
			if (Scope == EWriteScope::EditorLevel && PlayingInEditor())
			{
				Error = FString::Printf(TEXT("%s 是编辑器关卡里的对象，正在 PIE，这时改它画面上看不到、还容易和运行中的那份弄混：要改关卡先 ue_editor action=pie_stop；要调运行中的，path 写 PIE 世界里的实例"), *Q.Owner->GetName());
				return false;
			}
			Out->SetField(TEXT("prev"), ToJson(Q.R.Prop, Q.R.Value, 0));
			const bool bTracked = Scope == EWriteScope::Asset || Scope == EWriteScope::EditorLevel;
			Out->SetStringField(TEXT("scope"), ScopeName(Scope));
			Out->SetBoolField(TEXT("asset"), bTracked);
			Out->SetBoolField(TEXT("replicated"), Q.R.Prop->HasAnyPropertyFlags(CPF_Net));
			const UWorld* World = Q.Owner->GetWorld();
			Out->SetBoolField(TEXT("client"), World && World->GetNetMode() == NM_Client);
			// 2.14：where 给了且当前值对不上时不改（「是 A 的才改成 B」，批量时按资源挑）
			const TSharedPtr<FJsonValue> Where = A->TryGetField(TEXT("where"));
			if (Where.IsValid() && !SameJsonValue(Out->TryGetField(TEXT("prev")), Where))
			{
				Out->SetBoolField(TEXT("skipped"), true);
				Out->SetStringField(TEXT("why"), TEXT("当前值和 where 对不上，没改"));
				return true;
			}
			// 先在临时值上走一遍：演练到这里就够了；真改时参数有问题在开事务之前就挡下，不清掉用户的重做记录
			{
				const FTempValue Trial(Q.R.Prop, Q.R.Value);
				TSharedPtr<FJsonObject> Scratch = MakeShared<FJsonObject>();
				if (!Q.Edit(Trial.Get(), true, Scratch, Error))
				{
					return false;
				}
				const bool bDryRun = Bool(A, TEXT("dryRun"), false);
				// 和现在的值一样：不写、不标脏，也不开事务（什么都没记下的事务引擎会扔掉，回了 tx 也撤不了）。
				// 运行时对象照样写：setter 可能有别的效果。只给 class 新建子对象的，核对时没有真建，比不出来
				const bool bMakesObject = Q.ArrayOp.IsEmpty() && !Q.NewClass.IsEmpty();
				const bool bSame = bTracked && !bMakesObject && SamePropValue(Q.R.Prop, Q.R.Value, Trial.Get());
				if (bDryRun || bSame)
				{
					if (bDryRun)
					{
						Out->SetBoolField(TEXT("dryRun"), true);
					}
					if (bSame)
					{
						Out->SetBoolField(TEXT("unchanged"), true);
					}
					if (Q.IsValueWrite() || !bDryRun)
					{
						Out->SetField(TEXT("value"), ToJson(Q.R.Prop, Trial.Get(), 0));
					}
					return true;
				}
			}
			return bTracked ? WriteTracked(Q, Out, Error) : WriteRuntime(Q, Out, Error);
		}

		// ---------- 调函数 ----------
		/** 编辑器默认不让关卡里的 Actor 跑脚本（ProcessEvent 直接返回，拿到的全是零值），这里放行 */
		bool CallGuarded(UObject* Target, UFunction* F, const TSharedPtr<FJsonValue>& Args, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
#if WITH_EDITOR
			FEditorScriptExecutionGuard ScriptGuard;
#endif
			return CallFunction(Target, F, Args, Out, Error);
		}

		/** 编辑器自己的对象：编辑器子系统、编辑器工具这些在临时包里、不属于正在玩的世界的。它们的函数改的是关卡和资源，不是运行中的状态 */
		bool IsEditorSide(const UObject* Target)
		{
			const UWorld* World = Target->GetWorld();
			return GIsEditor && Target->GetOutermost() == GetTransientPackage() && (!World || World->WorldType == EWorldType::Editor);
		}

		/**
		 * 会改东西的调用：前后比脏包，连带改了哪些资源写进 dirtied（以前不记，保存时会漏掉它们）。
		 * 资源和编辑器自己的对象再包一个事务，函数里记过撤销的能用 asset.undo 撤；运行中的对象停下就没了，不进事务。
		 * Changed 是函数会直接改的资源，先替它记下撤销；没有就传空
		 */
		bool CallTracked(UObject* Target, UFunction* F, UObject* Changed, const TSharedPtr<FJsonValue>& Args, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
			FHookTx Tx;
			const EWriteScope Scope = WriteScopeOf(Target);
			// 正在 PIE 时编辑器可能不记撤销，编辑器子系统上的函数照样能调，只是没有 tx
			const bool bUndoable = Scope != EWriteScope::Runtime || (IsEditorSide(Target) && !PlayingInEditor());
			if (!bUndoable)
			{
				Tx.Watch();
			}
			else if (!Tx.Begin(FString::Printf(TEXT("%s.%s"), *Target->GetName(), *F->GetName()), Error))
			{
				return false;
			}
			const TWeakObjectPtr<UObject> Alive(Changed);
#if WITH_EDITOR
			if (Changed)
			{
				Changed->Modify(false);
			}
#endif
			const bool bGuard = Scope == EWriteScope::EditorLevel || Scope == EWriteScope::Preview;
			if (!(bGuard ? CallGuarded(Target, F, Args, Out, Error) : CallFunction(Target, F, Args, Out, Error)))
			{
				Tx.Cancel(Error);
				return false;
			}
			Tx.KeepIfChanged(Alive.Get(), Out);
			return true;
		}

		bool RunCall(const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
			UObject* Target = FindObjectByPath(Str(A, TEXT("path")), true, Error);
			if (!Target)
			{
				return false;
			}
			const FString Name = Str(A, TEXT("function"));
			UFunction* F = Target->FindFunction(SafeName(Name));
			if (!F)
			{
				Error = FString::Printf(TEXT("%s 上没有函数 %s"), *Target->GetClass()->GetName(), *Name.Left(200));
				return false;
			}
			bool bAllowed = F->HasAnyFunctionFlags(FUNC_BlueprintCallable | FUNC_Exec) || Bool(A, TEXT("any"), false);
#if WITH_EDITORONLY_DATA
			bAllowed = bAllowed || F->HasMetaData(TEXT("AgentPanel"));
#endif
			if (!bAllowed)
			{
				Error = FString::Printf(TEXT("%s 不是 BlueprintCallable / Exec 函数，也没标 AgentPanel，不开放调用"), *Name);
				return false;
			}
			// 编辑器子系统、函数库的类默认对象也能从这里调：和 editor.call 一样，有专门操作的不让绕过去
			const FString Instead = UseInstead(F);
			if (!Instead.IsEmpty())
			{
				Error = FString::Printf(TEXT("%s.%s 不从这里调：%s"), *Target->GetClass()->GetName(), *Name, *Instead);
				return false;
			}
			const TSharedPtr<FJsonValue> Args = A->TryGetField(TEXT("args"));
			const bool bReadOnly = F->HasAnyFunctionFlags(FUNC_Const | FUNC_BlueprintPure);
			const EWriteScope Scope = WriteScopeOf(Target);
			const bool bInEditor = Scope == EWriteScope::EditorLevel || Scope == EWriteScope::Preview;
			if (bReadOnly)
			{
				return bInEditor ? CallGuarded(Target, F, Args, Out, Error) : CallFunction(Target, F, Args, Out, Error);
			}
			if (F->HasAnyFunctionFlags(FUNC_Static))
			{
				return CallTracked(Target, F, nullptr, Args, Out, Error);
			}
			if (Target->IsTemplate())
			{
				Error = FString::Printf(TEXT("%s 是类默认对象（或组件模板），在它上面调 %s 会把蓝图的默认值改掉，没有执行：先用 ue_find kind=actor 找 PIE 里的实例，对实例调；改默认值用 set"), *Target->GetName(), *Name);
				return false;
			}
			if (!bInEditor)
			{
				const bool bAsset = Scope == EWriteScope::Asset;
				if (bAsset && RejectEngineContent(Target, Error))
				{
					return false;
				}
				return CallTracked(Target, F, bAsset ? Target : nullptr, Args, Out, Error);
			}
			bool bCallInEditor = false;
#if WITH_EDITORONLY_DATA
			// 蓝图函数没勾也带着这一条、值是 false，所以要看值，不能只看有没有
			bCallInEditor = Scope == EWriteScope::EditorLevel && F->GetBoolMetaData(TEXT("CallInEditor"));
#endif
			if (!bCallInEditor)
			{
				Error = FString::Printf(TEXT("%s 是编辑器里的对象，编辑器不跑游戏逻辑，没有执行 %s：先 ue_editor action=pie_start，再对 PIE 里的实例调。编辑器里只能调 const / 纯函数和标了 CallInEditor 的函数"), *Target->GetName(), *Name);
				return false;
			}
			if (PlayingInEditor())
			{
				Error = FString::Printf(TEXT("正在 PIE，%s 会改编辑器里的关卡，没有执行：先 ue_editor action=pie_stop，或者对 PIE 里的实例调"), *Name);
				return false;
			}
			if (RejectEngineContent(Target, Error))
			{
				return false;
			}
			// CallInEditor 就是编辑器里的按钮：会改关卡，包进事务
			FHookTx Tx;
			if (!Tx.Begin(FString::Printf(TEXT("%s.%s"), *Target->GetName(), *Name), Error))
			{
				return false;
			}
			const TWeakObjectPtr<UObject> Alive(Target);
#if WITH_EDITOR
			Target->Modify(false);
#endif
			if (!CallGuarded(Target, F, Args, Out, Error))
			{
				Tx.Cancel(Error);
				return false;
			}
			Tx.Keep(Alive.Get(), Out);
			return true;
		}
	}

	void RegisterWriteOps(FAgentPanelBridge& Bridge)
	{
		Bridge.AddOp(TEXT("set"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
			return WriteOps::RunSet(A, Out, Error);
		});
		Bridge.AddOp(TEXT("call"), [](const TSharedPtr<FJsonObject>& A, TSharedPtr<FJsonObject>& Out, FString& Error)
		{
			return WriteOps::RunCall(A, Out, Error);
		});
	}
}
