// 反射调函数：参数说明（ParamsOf）和执行（CallFunction），2.29.0 从 AgentPanelBridgeUtil.cpp 拆出来
#include "AgentPanelBridgeUtil.h"
#include "UELinkPropJson.h"

#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceNull.h"
#include "UELinkCompat.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace AgentPanel
{
	// 不用匿名命名空间：单体编译时和别的文件的同名小函数会撞
	namespace CallFn
	{
		/** 只往外传的参数（UPARAM(ref) 和 const 引用带 CPF_ReferenceParm，是输入） */
		bool IsPureOut(const FProperty* P)
		{
			return P->HasAnyPropertyFlags(CPF_OutParm) && !P->HasAnyPropertyFlags(CPF_ReferenceParm);
		}

		/** 这个参数是不是函数声明的世界上下文（蓝图里自动填，不用人给） */
		bool IsWorldContext(const UFunction* Func, const FProperty* P)
		{
#if WITH_EDITORONLY_DATA
			for (const UFunction* F = Func; F; F = F->GetSuperFunction())
			{
				if (F->HasMetaData(TEXT("WorldContext")))
				{
					return F->GetMetaData(TEXT("WorldContext")) == P->GetName();
				}
			}
#endif
			return false;
		}

		/**
		 * 函数声明的默认值（UE 文本）：C++ 的在 CPP_Default_<参数名>，蓝图函数和 meta=(参数="值") 的就在参数名那一项。
		 * 重写的函数自己身上没有时往父类找。打包的游戏里没有元数据，一律返回 false
		 */
		bool DeclaredDefault(const UFunction* Func, const FProperty* P, FString& Out)
		{
#if WITH_EDITORONLY_DATA
			const FString Name = P->GetName();
			const FString CppKey = TEXT("CPP_Default_") + Name;
			// 参数正好叫这几个名字时，那一项元数据说的是函数自己，不是参数的默认值
			const bool bReserved = Name == TEXT("Category") || Name == TEXT("ToolTip") || Name == TEXT("DisplayName") || Name == TEXT("Keywords") || Name == TEXT("WorldContext");
			for (const UFunction* F = Func; F; F = F->GetSuperFunction())
			{
				if (F->HasMetaData(*CppKey))
				{
					Out = F->GetMetaData(*CppKey);
					return true;
				}
				if (!bReserved && F->HasMetaData(*Name))
				{
					Out = F->GetMetaData(*Name);
					return true;
				}
			}
#endif
			return false;
		}

		/** 把声明的默认值写进参数。向量和旋转在元数据里是「1.0,2.0,3.0」，引擎的文本导入不认，先换成带字段名的写法 */
		bool WriteDefault(FProperty* P, void* Dest, const FString& Text)
		{
			if (const FStrProperty* StrP = CastField<FStrProperty>(P))
			{
				StrP->SetPropertyValue(Dest, Text);
				return true;
			}
			if (const FNameProperty* NameP = CastField<FNameProperty>(P))
			{
				NameP->SetPropertyValue(Dest, FName(*Text));
				return true;
			}
			// 空文本就是这个类型的默认值（空文字、FSomething()）
			if (Text.IsEmpty())
			{
				return true;
			}
			FString Use = Text;
			const FStructProperty* SP = CastField<FStructProperty>(P);
			if (SP && SP->Struct && !Text.Contains(TEXT("(")))
			{
				const FString StructName = SP->Struct->GetName();
				TArray<FString> Parts;
				Text.ParseIntoArray(Parts, TEXT(","));
				if (Parts.Num() == 3 && StructName.StartsWith(TEXT("Vector")))
				{
					Use = FString::Printf(TEXT("(X=%s,Y=%s,Z=%s)"), *Parts[0].TrimStartAndEnd(), *Parts[1].TrimStartAndEnd(), *Parts[2].TrimStartAndEnd());
				}
				else if (Parts.Num() == 3 && StructName.StartsWith(TEXT("Rotator")))
				{
					Use = FString::Printf(TEXT("(Pitch=%s,Yaw=%s,Roll=%s)"), *Parts[0].TrimStartAndEnd(), *Parts[1].TrimStartAndEnd(), *Parts[2].TrimStartAndEnd());
				}
			}
			FOutputDeviceNull Quiet;
			if (P->ImportText_Direct(*Use, Dest, nullptr, PPF_None, &Quiet) != nullptr)
			{
				return true;
			}
			// 转到一半的不留着：回到零值，由调用方写进 defaulted
			P->DestroyValue(Dest);
			P->InitializeValue(Dest);
			return false;
		}

		/** 全部参数，写进报错：ItemId: int32、Count: int32 = 1 */
		FString Describe(UFunction* Func, const TArray<FProperty*>& Params)
		{
			if (Params.Num() == 0)
			{
				return FString::Printf(TEXT("%s 没有参数"), *Func->GetName());
			}
			TArray<FString> Lines;
			for (FProperty* P : Params)
			{
				FString Line = P->GetName() + TEXT(": ") + TypeOf(P);
				FString Default;
				if (IsPureOut(P))
				{
					Line += TEXT("（输出）");
				}
				else if (DeclaredDefault(Func, P, Default))
				{
					Line += TEXT(" = ") + (Default.IsEmpty() ? FString(TEXT("\"\"")) : Default.Left(60));
				}
				Lines.Add(Line);
			}
			return FString::Printf(TEXT("%s 的参数：%s"), *Func->GetName(), *FString::Join(Lines, TEXT("、")));
		}

		/** 把 args 对到每个参数上。不认识的名字、多给的值不执行：以前会被丢掉，函数拿着 0 去跑 */
		bool MatchArgs(UFunction* Func, const TArray<FProperty*>& Params, const TSharedPtr<FJsonValue>& Args, TArray<TSharedPtr<FJsonValue>>& Out, FString& Error)
		{
			Out.SetNum(Params.Num());
			if (!Args.IsValid() || Args->IsNull())
			{
				return true;
			}
			const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
			if (Args->Type == EJson::Array && Args->TryGetArray(Arr) && Arr)
			{
				if (Arr->Num() > Params.Num())
				{
					Error = FString::Printf(TEXT("给了 %d 个参数，多了，没有执行。%s"), Arr->Num(), *Describe(Func, Params));
					return false;
				}
				for (int32 i = 0; i < Arr->Num(); ++i)
				{
					Out[i] = (*Arr)[i];
				}
				return true;
			}
			const TSharedPtr<FJsonObject>* Named = nullptr;
			if (Args->Type != EJson::Object || !Args->TryGetObject(Named) || !Named || !Named->IsValid())
			{
				Error = FString::Printf(TEXT("args 要写 {参数名: 值} 或按顺序的数组，没有执行。%s"), *Describe(Func, Params));
				return false;
			}
			for (const auto& Pair : (*Named)->Values)
			{
				const FString Key = UELINK_JSON_KEY(Pair.Key);
				const int32 At = Params.IndexOfByPredicate([&Key](FProperty* P) { return P->GetName().Equals(Key, ESearchCase::IgnoreCase) || P->GetAuthoredName().Equals(Key, ESearchCase::IgnoreCase); });
				if (At == INDEX_NONE)
				{
					Error = FString::Printf(TEXT("没有参数 %s，没有执行。%s"), *Key, *Describe(Func, Params));
					return false;
				}
				Out[At] = Pair.Value;
			}
			return true;
		}

		/** 对象参数给的是路径：自己找（没加载的资源这时加载），并检查类型对不对，比 ImportText 报的错看得懂 */
		bool WriteObjectArg(FProperty* P, void* Dest, const FString& Ref, FString& Error)
		{
			UObject* Found = nullptr;
			if (!Ref.IsEmpty() && Ref != TEXT("None"))
			{
				Found = FindObjectByPath(Ref, true, Error, true);
				if (!Found)
				{
					Error = FString::Printf(TEXT("参数 %s：%s"), *P->GetName(), *Error);
					return false;
				}
			}
			if (FObjectProperty* OP = CastField<FObjectProperty>(P))
			{
				if (Found && !Found->IsA(OP->PropertyClass))
				{
					Error = FString::Printf(TEXT("参数 %s 要 %s，%s 是 %s"), *P->GetName(), *OP->PropertyClass->GetName(), *Found->GetName(), *Found->GetClass()->GetName());
					return false;
				}
				OP->SetObjectPropertyValue(Dest, Found);
			}
			else if (FInterfaceProperty* IP = CastField<FInterfaceProperty>(P))
			{
				if (Found && !Found->GetClass()->ImplementsInterface(IP->InterfaceClass))
				{
					Error = FString::Printf(TEXT("参数 %s 要实现 %s 接口，%s 没实现"), *P->GetName(), *IP->InterfaceClass->GetName(), *Found->GetName());
					return false;
				}
				FScriptInterface* SI = static_cast<FScriptInterface*>(Dest);
				SI->SetObject(Found);
				SI->SetInterface(Found ? Found->GetInterfaceAddress(IP->InterfaceClass) : nullptr);
			}
			return true;
		}

		/** 值里每一个直接的对象指针（不解引用）；弱引用和软引用自己知道对象还在不在，不用管 */
		void ForEachRef(const FProperty* Prop, const void* Value, int32 Depth, TFunctionRef<void(const UObject*)> Visit)
		{
			if (!Prop || !Value || Depth > 16)
			{
				return;
			}
			if (const FObjectProperty* OP = CastField<FObjectProperty>(Prop))
			{
				Visit(OP->GetObjectPropertyValue(Value));
			}
			else if (const FInterfaceProperty* IP = CastField<FInterfaceProperty>(Prop))
			{
				Visit(static_cast<const FScriptInterface*>(Value)->GetObject());
			}
			else if (const FStructProperty* SP = CastField<FStructProperty>(Prop))
			{
				for (TFieldIterator<FProperty> It(SP->Struct); It; ++It)
				{
					for (int32 Slot = 0; Slot < It->ArrayDim; ++Slot)
					{
						ForEachRef(*It, It->ContainerPtrToValuePtr<void>(Value, Slot), Depth + 1, Visit);
					}
				}
			}
			else if (const FArrayProperty* AP = CastField<FArrayProperty>(Prop))
			{
				FScriptArrayHelper H(AP, Value);
				for (int32 i = 0; i < H.Num(); ++i)
				{
					ForEachRef(AP->Inner, H.GetRawPtr(i), Depth + 1, Visit);
				}
			}
			else if (const FSetProperty* SetP = CastField<FSetProperty>(Prop))
			{
				FScriptSetHelper H(SetP, Value);
				for (int32 i = 0; i < H.GetMaxIndex(); ++i)
				{
					if (H.IsValidIndex(i))
					{
						ForEachRef(SetP->ElementProp, H.GetElementPtr(i), Depth + 1, Visit);
					}
				}
			}
			else if (const FMapProperty* MP = CastField<FMapProperty>(Prop))
			{
				FScriptMapHelper H(MP, Value);
				for (int32 i = 0; i < H.GetMaxIndex(); ++i)
				{
					if (H.IsValidIndex(i))
					{
						ForEachRef(MP->KeyProp, H.GetKeyPtr(i), Depth + 1, Visit);
						ForEachRef(MP->ValueProp, H.GetValuePtr(i), Depth + 1, Visit);
					}
				}
			}
		}

		/** 传进去的对象在函数里被删掉并回收了（DeleteLoadedAssets 会触发垃圾回收）：参数缓冲里剩的是野指针，读它编辑器就崩 */
		TSharedPtr<FJsonValue> SafeJson(FProperty* Prop, const void* Value, const TMap<const UObject*, FWeakObjectPtr>& Given)
		{
			bool bDead = false;
			ForEachRef(Prop, Value, 0, [&Given, &bDead](const UObject* Raw)
			{
				const FWeakObjectPtr* Weak = Raw ? Given.Find(Raw) : nullptr;
				bDead = bDead || (Weak && !Weak->IsValid(true));
			});
			return bDead ? TSharedPtr<FJsonValue>(MakeShared<FJsonValueNull>()) : ToJson(Prop, Value);
		}

		/** 执行并收返回值、输出参数。函数自己把所在的类重编或回收掉时返回 false：参数的类型说明没了，缓冲不能再碰 */
		bool Invoke(UObject* Target, UFunction* Func, const TArray<FProperty*>& Params, uint8* Buf, TSharedPtr<FJsonObject>& Out)
		{
			TMap<const UObject*, FWeakObjectPtr> Given;
			for (FProperty* P : Params)
			{
				ForEachRef(P, P->ContainerPtrToValuePtr<void>(Buf), 0, [&Given](const UObject* Raw)
				{
					if (Raw)
					{
						Given.Add(Raw, FWeakObjectPtr(Raw));
					}
				});
			}
			const TWeakObjectPtr<UFunction> Alive(Func);
			const double Start = FPlatformTime::Seconds();
			Target->ProcessEvent(Func, Buf);
			Out->SetNumberField(TEXT("ms"), (FPlatformTime::Seconds() - Start) * 1000.0);
			TSharedPtr<FJsonObject> OutParams = MakeShared<FJsonObject>();
			const bool bAlive = Alive.IsValid(true);
			if (bAlive)
			{
				if (FProperty* Ret = Func->GetReturnProperty())
				{
					Out->SetField(TEXT("ret"), SafeJson(Ret, Ret->ContainerPtrToValuePtr<void>(Buf), Given));
				}
				for (FProperty* P : Params)
				{
					// const 引用是输入，没必要再抄一份回去
					if (P->HasAnyPropertyFlags(CPF_OutParm) && !P->HasAnyPropertyFlags(CPF_ConstParm))
					{
						OutParams->SetField(P->GetName(), SafeJson(P, P->ContainerPtrToValuePtr<void>(Buf), Given));
					}
				}
			}
			Out->SetObjectField(TEXT("out"), OutParams);
			return bAlive;
		}
	}

	TArray<TSharedPtr<FJsonValue>> ParamsOf(UFunction* Func)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		for (TFieldIterator<FProperty> It(Func); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				continue;
			}
			TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
			P->SetStringField(TEXT("name"), It->GetName());
			P->SetStringField(TEXT("type"), TypeOf(*It));
			P->SetBoolField(TEXT("out"), CallFn::IsPureOut(*It));
			// 不给这个参数时用的值；没有这个字段、又不是输出的，不给就是零值
			FString Default;
			if (!CallFn::IsPureOut(*It) && CallFn::DeclaredDefault(Func, *It, Default))
			{
				P->SetStringField(TEXT("default"), Default);
			}
			if (CallFn::IsWorldContext(Func, *It))
			{
				P->SetBoolField(TEXT("worldContext"), true);
			}
			UEnum* Enum = nullptr;
			if (const FEnumProperty* EP = CastField<FEnumProperty>(*It))
			{
				Enum = EP->GetEnum();
			}
			else if (const FByteProperty* BP = CastField<FByteProperty>(*It))
			{
				Enum = BP->Enum;
			}
			if (Enum)
			{
				TArray<TSharedPtr<FJsonValue>> Names;
				for (int32 i = 0; i < Enum->NumEnums() - 1; ++i)
				{
					Names.Add(MakeShared<FJsonValueString>(Enum->GetNameStringByIndex(i)));
				}
				P->SetArrayField(TEXT("enum"), Names);
			}
			// 对象参数（UObject*、TObjectPtr、接口）：带上能赋给它的类，面板的执行弹窗按它搜对象、只列能赋值的（桥接 1.9.0 起）
			UClass* ObjClass = nullptr;
			if (const FObjectPropertyBase* OP = CastField<FObjectPropertyBase>(*It))
			{
				if (!CastField<FClassProperty>(*It) && !CastField<FSoftClassProperty>(*It))
				{
					ObjClass = OP->PropertyClass;
				}
			}
			else if (const FInterfaceProperty* IP = CastField<FInterfaceProperty>(*It))
			{
				ObjClass = IP->InterfaceClass;
			}
			if (ObjClass)
			{
				P->SetStringField(TEXT("objectClass"), ObjClass->GetName());
				P->SetStringField(TEXT("objectClassPath"), ObjClass->GetPathName());
			}
			Out.Add(MakeShared<FJsonValueObject>(P));
		}
		return Out;
	}

	bool CallFunction(UObject* Target, UFunction* Func, const TSharedPtr<FJsonValue>& Args, TSharedPtr<FJsonObject>& Out, FString& Error)
	{
		if (!Target || !Func || !Out.IsValid())
		{
			Error = TEXT("没有对象或函数，没有执行");
			return false;
		}
		TArray<FProperty*> Params;
		for (TFieldIterator<FProperty> It(Func); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			if (!It->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				Params.Add(*It);
			}
		}
		// 先对好参数再分配缓冲：对不上时什么都不用收拾
		TArray<TSharedPtr<FJsonValue>> Values;
		if (!CallFn::MatchArgs(Func, Params, Args, Values, Error))
		{
			return false;
		}
		TArray<uint8> Buf;
		Buf.SetNumZeroed(FMath::Max<int32>(Func->ParmsSize, 1));
		for (TFieldIterator<FProperty> It(Func); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			It->InitializeValue_InContainer(Buf.GetData());
		}
		bool bOk = true;
		TArray<TSharedPtr<FJsonValue>> Defaulted;
		for (int32 i = 0; i < Params.Num() && bOk; ++i)
		{
			FProperty* P = Params[i];
			void* Dest = P->ContainerPtrToValuePtr<void>(Buf.GetData());
			const TSharedPtr<FJsonValue>& V = Values[i];
			const bool bText = P->IsA<FStrProperty>() || P->IsA<FNameProperty>() || P->IsA<FTextProperty>();
			const bool bObject = (P->IsA<FObjectProperty>() || P->IsA<FInterfaceProperty>()) && !P->IsA<FClassProperty>();
			// 数字、布尔、枚举这些参数给空字符串等于没给（网页表单里没填的格子）
			const bool bBlank = V.IsValid() && V->Type == EJson::String && !bText && !bObject && V->AsString().TrimStartAndEnd().IsEmpty();
			if (V.IsValid() && !V->IsNull() && !bBlank)
			{
				bOk = bObject && V->Type == EJson::String ? CallFn::WriteObjectArg(P, Dest, V->AsString().TrimStartAndEnd(), Error) : FromJson(P, Dest, V, Error);
				continue;
			}
			if (CallFn::IsPureOut(P))
			{
				continue;
			}
			FString Default;
			if (CallFn::DeclaredDefault(Func, P, Default) && CallFn::WriteDefault(P, Dest, Default))
			{
				continue;
			}
			UWorld* World = CallFn::IsWorldContext(Func, P) ? Target->GetWorld() : nullptr;
			const FObjectProperty* ContextProp = CastField<FObjectProperty>(P);
			if (World && ContextProp && World->IsA(ContextProp->PropertyClass))
			{
				ContextProp->SetObjectPropertyValue(Dest, World);
				continue;
			}
			// 没有默认值又没给的按零值跑，写出来让调用方知道
			Defaulted.Add(MakeShared<FJsonValueString>(P->GetName()));
		}
		if (bOk)
		{
			if (Defaulted.Num())
			{
				Out->SetArrayField(TEXT("defaulted"), Defaulted);
			}
			if (!CallFn::Invoke(Target, Func, Params, Buf.GetData(), Out))
			{
				return true;
			}
		}
		for (TFieldIterator<FProperty> It(Func); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			It->DestroyValue_InContainer(Buf.GetData());
		}
		return bOk;
	}
}
