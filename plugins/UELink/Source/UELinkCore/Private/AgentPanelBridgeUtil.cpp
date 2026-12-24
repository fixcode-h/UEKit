#include "AgentPanelBridgeUtil.h"
#include "UELinkPropJson.h"

#include "Engine/Blueprint.h"
#include "Misc/PackageName.h"
#include "JsonObjectConverter.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/EnumProperty.h"
#include "UObject/Package.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"

namespace AgentPanel
{
	FString Str(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, const FString& Default)
	{
		FString V;
		return Args.IsValid() && Args->TryGetStringField(Key, V) ? V : Default;
	}

	int32 Int(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, int32 Default)
	{
		double V = 0;
		return Args.IsValid() && Args->TryGetNumberField(Key, V) ? (int32)V : Default;
	}

	bool Bool(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, bool Default)
	{
		bool V = false;
		return Args.IsValid() && Args->TryGetBoolField(Key, V) ? V : Default;
	}

	/** FName 最长 1023 字，留点余量 */
	static constexpr int32 GMaxNameLen = 1000;

	FName SafeName(const FString& Text)
	{
		return Text.Len() > GMaxNameLen ? FName() : FName(*Text);
	}

	bool SafeObjectPath(const FString& Path, FString& Error)
	{
		if (Path.Len() > GMaxNameLen)
		{
			Error = FString::Printf(TEXT("路径太长了（%d 字）：%s…"), Path.Len(), *Path.Left(100));
			return false;
		}
		// 引擎把第一个点或冒号前面的当包名：/Game/.X 的包名是 /Game/，和直接以 / 结尾一样会崩
		if (Path.Contains(TEXT("//")) || Path.EndsWith(TEXT("/")) || Path.Contains(TEXT("/.")) || Path.Contains(TEXT("/:")))
		{
			Error = FString::Printf(TEXT("路径写法不对：%s。中间不能有空的一段（//、/. 这种），也不能以 / 结尾，要写成 /Game/目录/名字"), *Path);
			return false;
		}
		return true;
	}

	bool StartsWithNoCase(const FString& S, const FString& Prefix)
	{
		return Prefix.IsEmpty() || S.StartsWith(Prefix, ESearchCase::IgnoreCase);
	}

	UObject* FindObjectByPath(const FString& Path, bool bLoad, FString& Error, bool bKeepBlueprint)
	{
		if (Path.IsEmpty())
		{
			Error = TEXT("没有给对象路径");
			return nullptr;
		}
		if (!SafeObjectPath(Path, Error))
		{
			return nullptr;
		}
		// 只写了包名（/Game/Data/DT_Items）：先补上资源名再找。直接拿包名去找，包加载过以后命中的是 UPackage 本身，
		// 蓝图会被当成「不是蓝图」，保存前的编译检查就跳过去了
		const bool bPackageOnly = Path.StartsWith(TEXT("/")) && !Path.Contains(TEXT(".")) && !Path.Contains(TEXT(":"));
		const FString Full = Path.Contains(TEXT(".")) ? Path : Path + TEXT(".") + FPackageName::GetShortName(Path);
		UObject* Obj = StaticFindObject(UObject::StaticClass(), nullptr, bPackageOnly ? *Full : *Path);
		if (!Obj && bLoad)
		{
			Obj = LoadObject<UObject>(nullptr, *Full, nullptr, LOAD_NoWarn | LOAD_Quiet);
		}
		if (!Obj && bPackageOnly)
		{
			// 资源名和包名不一样的包（世界分区的外部 Actor 包、改名改了一半的）：取包里的主资源
			UPackage* Pkg = FindPackage(nullptr, *Path);
			Obj = Pkg ? Pkg->FindAssetInPackage() : nullptr;
			// 加载一个不存在的路径，引擎会在内存里留下一个空包：文件真的在，才是「包里没有同名资源」，否则就是写错了
			if (Pkg && !Obj && FPackageName::DoesPackageExist(Path))
			{
				Error = FString::Printf(TEXT("包 %s 里没有同名资源：path 写完整的对象路径（%s 这种写法）"), *Path, *Full);
				return nullptr;
			}
		}
		if (!Obj)
		{
			Error = FString::Printf(TEXT("找不到对象：%s"), *Path);
			return nullptr;
		}
		// 读改属性时蓝图资源换成它生成的类的默认对象（类默认值）；读图表、变量定义的操作要蓝图本身
		if (bKeepBlueprint)
		{
			return Obj;
		}
		if (UBlueprint* BP = Cast<UBlueprint>(Obj))
		{
			if (BP->GeneratedClass)
			{
				return BP->GeneratedClass->GetDefaultObject();
			}
		}
		return Obj;
	}

	/** 拆一段：Name[2]["key"] → 名字和下标列表（数字下标或带引号的键） */
	static bool SplitSegment(const FString& Seg, FString& Name, TArray<FString>& Subs, FString& Error)
	{
		int32 Bracket = INDEX_NONE;
		Seg.FindChar(TEXT('['), Bracket);
		Name = Bracket == INDEX_NONE ? Seg : Seg.Left(Bracket);
		FString Rest = Bracket == INDEX_NONE ? FString() : Seg.Mid(Bracket);
		while (!Rest.IsEmpty())
		{
			int32 Close = INDEX_NONE;
			if (!Rest.StartsWith(TEXT("[")) || !Rest.FindChar(TEXT(']'), Close))
			{
				Error = FString::Printf(TEXT("属性路径写法不对：%s"), *Seg);
				return false;
			}
			FString Inner = Rest.Mid(1, Close - 1).TrimStartAndEnd();
			Inner.TrimQuotesInline();
			Subs.Add(Inner);
			Rest = Rest.Mid(Close + 1);
		}
		return true;
	}

	/** 路径按点分段，但引号里的点不算（Map 的键可能带点） */
	static TArray<FString> SplitPath(const FString& Path)
	{
		TArray<FString> Out;
		FString Cur;
		bool bQuote = false;
		for (TCHAR C : Path)
		{
			if (C == TEXT('"'))
			{
				bQuote = !bQuote;
			}
			if (C == TEXT('.') && !bQuote)
			{
				Out.Add(Cur);
				Cur.Reset();
				continue;
			}
			Cur.AppendChar(C);
		}
		if (!Cur.IsEmpty())
		{
			Out.Add(Cur);
		}
		return Out;
	}

	bool CanEditProp(const FProperty* Prop, const UObject* Owner, FString* Why)
	{
		auto No = [Why](const TCHAR* Reason)
		{
			if (Why)
			{
				*Why = Reason;
			}
			return false;
		};
		if (Prop->HasAnyPropertyFlags(CPF_EditConst))
		{
			return No(TEXT("只读属性（EditConst）"));
		}
		// 结构体成员（DataTable 的列、结构体里的字段）跟着外层属性走，这里只拦 EditConst
		if (!Prop->GetOwner<UClass>())
		{
			return true;
		}
		const bool bEdit = Prop->HasAnyPropertyFlags(CPF_Edit);
		const bool bBlueprintWrite = Prop->HasAnyPropertyFlags(CPF_BlueprintVisible) && !Prop->HasAnyPropertyFlags(CPF_BlueprintReadOnly);
		if (!bEdit && !bBlueprintWrite)
		{
			return No(TEXT("编辑器和蓝图里都不能改的内部状态，只能看"));
		}
		if (Owner && !bBlueprintWrite)
		{
			if (Owner->IsTemplate() && Prop->HasAnyPropertyFlags(CPF_DisableEditOnTemplate))
			{
				return No(TEXT("只能在实例上改，类默认值里不能改"));
			}
			if (!Owner->IsTemplate() && Prop->HasAnyPropertyFlags(CPF_DisableEditOnInstance))
			{
				return No(TEXT("只能在类默认值里改，实例上不能改"));
			}
		}
		return true;
	}

	bool ResolvePath(UStruct* Struct, void* Container, UObject* Owner, const FString& Path, FResolved& Out, FString& Error)
	{
		TArray<FString> Segs = SplitPath(Path);
		if (Segs.Num() == 0)
		{
			Error = TEXT("没有给属性路径");
			return false;
		}
		UStruct* CurStruct = Struct;
		void* CurContainer = Container;
		// 值所在对象上的第一段从哪里开始：每穿过一个对象引用就往后挪
		int32 OwnerFrom = 0;
		for (int32 i = 0; i < Segs.Num(); ++i)
		{
			FString Name;
			TArray<FString> Subs;
			if (!SplitSegment(Segs[i], Name, Subs, Error))
			{
				return false;
			}
			// 属性名、映射的键都会做成 FName
			if (Segs[i].Len() > GMaxNameLen)
			{
				Error = FString::Printf(TEXT("属性路径里有一段太长了：%s…"), *Segs[i].Left(100));
				return false;
			}
			FProperty* Prop = CurStruct ? CurStruct->FindPropertyByName(FName(*Name)) : nullptr;
			if (!Prop)
			{
				// 蓝图变量的显示名和内部名可能不同，再按不区分大小写找一遍
				for (TFieldIterator<FProperty> It(CurStruct); It; ++It)
				{
					if (It->GetName().Equals(Name, ESearchCase::IgnoreCase) || It->GetAuthoredName().Equals(Name, ESearchCase::IgnoreCase))
					{
						Prop = *It;
						break;
					}
				}
			}
			if (!Prop)
			{
				Error = FString::Printf(TEXT("%s 上没有属性 %s"), CurStruct ? *CurStruct->GetName() : TEXT("?"), *Name);
				return false;
			}
			if (Out.bEditable && !CanEditProp(Prop, Owner, &Out.ReadOnlyWhy))
			{
				Out.bEditable = false;
				Out.ReadOnlyWhy = FString::Printf(TEXT("%s：%s"), *Name, *Out.ReadOnlyWhy);
			}
			if (i == OwnerFrom)
			{
				Out.Member = Prop;
			}
			void* Value = Prop->ContainerPtrToValuePtr<void>(CurContainer);
			for (const FString& Sub : Subs)
			{
				if (FArrayProperty* AP = CastField<FArrayProperty>(Prop))
				{
					FScriptArrayHelper H(AP, Value);
					// Atoi 对认不出的文字回 0，不拦就会悄悄改到第一个元素
					if (!Sub.IsNumeric())
					{
						Error = FString::Printf(TEXT("%s 是数组，方括号里要写下标数字，不是 [%s]"), *Name, *Sub);
						return false;
					}
					const int32 Idx = FCString::Atoi(*Sub);
					if (!H.IsValidIndex(Idx))
					{
						Error = FString::Printf(TEXT("%s 只有 %d 个元素，没有 [%d]"), *Name, H.Num(), Idx);
						return false;
					}
					Value = H.GetRawPtr(Idx);
					Prop = AP->Inner;
				}
				else if (FMapProperty* MP = CastField<FMapProperty>(Prop))
				{
					FScriptMapHelper H(MP, Value);
					TArray<uint8> Key;
					Key.SetNumZeroed(MP->KeyProp->GetSize());
					MP->KeyProp->InitializeValue(Key.GetData());
					MP->KeyProp->ImportText_Direct(*Sub, Key.GetData(), nullptr, PPF_None);
					const int32 Idx = H.FindMapIndexWithKey(Key.GetData());
					MP->KeyProp->DestroyValue(Key.GetData());
					if (Idx == INDEX_NONE)
					{
						Error = FString::Printf(TEXT("%s 里没有键 %s"), *Name, *Sub);
						return false;
					}
					Value = H.GetValuePtr(Idx);
					Prop = MP->ValueProp;
				}
				else
				{
					Error = FString::Printf(TEXT("%s 不是数组或 Map，不能用 [%s]"), *Name, *Sub);
					return false;
				}
			}
			if (i == Segs.Num() - 1)
			{
				Out.Prop = Prop;
				Out.Value = Value;
				Out.Owner = Owner;
				Out.Container = Subs.Num() == 0 ? CurContainer : nullptr;
				Out.OwnerPath = FString::Join(TArray<FString>(Segs.GetData() + OwnerFrom, Segs.Num() - OwnerFrom), TEXT("."));
				return true;
			}
			// 还有下一段：结构体往里走，对象引用跟到那个对象上
			if (FStructProperty* SP = CastField<FStructProperty>(Prop))
			{
				CurStruct = SP->Struct;
				CurContainer = Value;
			}
			else if (FObjectPropertyBase* OP = CastField<FObjectPropertyBase>(Prop))
			{
				UObject* Next = OP->GetObjectPropertyValue(Value);
				if (!Next)
				{
					Error = FString::Printf(TEXT("%s 是空引用"), *Name);
					return false;
				}
				CurStruct = Next->GetClass();
				CurContainer = Next;
				Owner = Next;
				OwnerFrom = i + 1;
			}
			else
			{
				Error = FString::Printf(TEXT("%s 不是结构体或对象，不能再往下取"), *Name);
				return false;
			}
		}
		return false;
	}

	FString JsonText(const TSharedPtr<FJsonValue>& V)
	{
		FString S;
		TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> W = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&S);
		FJsonSerializer::Serialize(V, FString(), W);
		return S;
	}

	/**
	 * 对象引用一律只给路径，不往里展开。
	 * 为什么：引擎的 JSON 转换遇到 Instanced 子对象会把整个子对象的属性递归转出来，UMG 控件的 Slot、Lua 绑定的对象
	 * 互相引用时会一直递归到栈溢出，编辑器直接崩（EXCEPTION_STACK_OVERFLOW，2026-11-10 用户报）。
	 * 要看子对象，网页上点路径跳过去单独读。
	 */
	static TSharedPtr<FJsonValue> PathJson(const UObject* Obj)
	{
		if (!Obj)
		{
			return MakeShared<FJsonValueNull>();
		}
		return MakeShared<FJsonValueString>(Obj->GetPathName());
	}

	static TSharedPtr<FJsonValue> ExportObjectRef(FProperty* Prop, const void* Value)
	{
		if (CastField<FSoftObjectProperty>(Prop))
		{
			FString Text;
			Prop->ExportTextItem_Direct(Text, Value, nullptr, nullptr, PPF_None);
			return MakeShared<FJsonValueString>(Text);
		}
		if (const FObjectPropertyBase* OP = CastField<FObjectPropertyBase>(Prop))
		{
			const UObject* Obj = OP->GetObjectPropertyValue(Value);
			return PathJson(Obj);
		}
		if (const FInterfaceProperty* IP = CastField<FInterfaceProperty>(Prop))
		{
			const UObject* Obj = IP->GetPropertyValue(Value).GetObject();
			return PathJson(Obj);
		}
		return TSharedPtr<FJsonValue>();
	}

	TSharedPtr<FJsonValue> ToJson(FProperty* Prop, const void* Value, int32 MaxChars)
	{
		// C++ 定长数组（UObject* Slots[4]）的一个属性有好几项，在这里直接取只看得到第一项：交给引擎逐项转，每一项还走同一个回调
		TSharedPtr<FJsonValue> V = Prop->ArrayDim == 1 ? ExportObjectRef(Prop, Value) : TSharedPtr<FJsonValue>();
		if (!V.IsValid())
		{
			// 结构体、数组、Map 里的对象引用也走同一个回调（引擎把回调一路传给里面每一层）
			FJsonObjectConverter::CustomExportCallback Cb = FJsonObjectConverter::CustomExportCallback::CreateStatic(&ExportObjectRef);
			V = FJsonObjectConverter::UPropertyToJsonValue(Prop, Value, 0, 0, &Cb);
		}
		if (!V.IsValid())
		{
			FString Text;
			Prop->ExportTextItem_Direct(Text, Value, nullptr, nullptr, PPF_None);
			return MakeShared<FJsonValueString>(Text);
		}
		if (MaxChars > 0)
		{
			const FString S = JsonText(V);
			if (S.Len() > MaxChars)
			{
				// 太大：只回摘要，Agent / 网页再按路径取具体字段，免得一次把上下文撑满
				TSharedPtr<FJsonObject> Sum = MakeShared<FJsonObject>();
				Sum->SetBoolField(TEXT("_truncated"), true);
				Sum->SetNumberField(TEXT("_chars"), S.Len());
				if (const FArrayProperty* AP = CastField<FArrayProperty>(Prop))
				{
					FScriptArrayHelper H(AP, Value);
					Sum->SetNumberField(TEXT("_count"), H.Num());
				}
				else if (const FMapProperty* MP = CastField<FMapProperty>(Prop))
				{
					FScriptMapHelper H(MP, Value);
					Sum->SetNumberField(TEXT("_count"), H.Num());
				}
				Sum->SetStringField(TEXT("_preview"), S.Left(300));
				return MakeShared<FJsonValueObject>(Sum);
			}
		}
		return V;
	}

	FString TypeOf(FProperty* Prop)
	{
		FString Extended;
		FString Cpp = Prop->GetCPPType(&Extended);
		return Cpp + Extended;
	}

	/** 枚举的值名和显示名（细节面板下拉里显示的是 DisplayName，例如 Axis1D (float)），编辑器里标了 Hidden 的值不列 */
	static void AddEnumInfo(TSharedPtr<FJsonObject>& P, const UEnum* Enum)
	{
		TArray<TSharedPtr<FJsonValue>> Names;
		TArray<TSharedPtr<FJsonValue>> Labels;
		for (int32 i = 0; i < Enum->NumEnums() - 1; ++i)
		{
#if WITH_EDITORONLY_DATA
			if (Enum->HasMetaData(TEXT("Hidden"), i))
			{
				continue;
			}
#endif
			Names.Add(MakeShared<FJsonValueString>(Enum->GetNameStringByIndex(i)));
			Labels.Add(MakeShared<FJsonValueString>(Enum->GetDisplayNameTextByIndex(i).ToString()));
		}
		P->SetArrayField(TEXT("enum"), Names);
		P->SetArrayField(TEXT("enumLabels"), Labels);
	}

	static TSharedPtr<FJsonObject> PropInfo(FProperty* Prop, const void* Container, int32 MaxChars, const UObject* Owner)
	{
		TSharedPtr<FJsonObject> P = MakeShared<FJsonObject>();
		P->SetStringField(TEXT("name"), Prop->GetAuthoredName());
		P->SetStringField(TEXT("type"), TypeOf(Prop));
#if WITH_EDITORONLY_DATA
		P->SetStringField(TEXT("category"), Prop->GetMetaData(TEXT("Category")));
		P->SetStringField(TEXT("tooltip"), Prop->GetMetaData(TEXT("ToolTip")).Left(300));
		// 细节面板上显示的名字（bTriggerWhenPaused → Trigger when Paused，DisplayName 元数据优先）
		P->SetStringField(TEXT("displayName"), Prop->GetDisplayNameText().ToString());
#endif
		P->SetBoolField(TEXT("replicated"), Prop->HasAnyPropertyFlags(CPF_Net));
		// 细节面板的「高级」折叠区，和细节面板里根本不出现的内部状态（没有 EditAnywhere 这类标记），网页按这两个分组
		P->SetBoolField(TEXT("advanced"), Prop->HasAnyPropertyFlags(CPF_AdvancedDisplay));
		P->SetBoolField(TEXT("edit"), Prop->HasAnyPropertyFlags(CPF_Edit));
		FString Why;
		const bool bEditable = CanEditProp(Prop, Owner, &Why);
		P->SetBoolField(TEXT("readOnly"), !bEditable);
		if (!bEditable)
		{
			P->SetStringField(TEXT("readOnlyWhy"), Why);
		}
		if (const FEnumProperty* EP = CastField<FEnumProperty>(Prop))
		{
			AddEnumInfo(P, EP->GetEnum());
		}
		else if (const FByteProperty* BP = CastField<FByteProperty>(Prop))
		{
			if (BP->Enum)
			{
				AddEnumInfo(P, BP->Enum);
			}
		}
		const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
		// 容器：元素个数（值被截成摘要时网页也能显示「3 个元素」）、元素类型；EditFixedSize 的数组不能加删
		if (const FArrayProperty* AP = CastField<FArrayProperty>(Prop))
		{
			FScriptArrayHelper H(AP, Value);
			P->SetStringField(TEXT("container"), TEXT("array"));
			P->SetNumberField(TEXT("count"), H.Num());
			P->SetStringField(TEXT("inner"), TypeOf(AP->Inner));
			P->SetBoolField(TEXT("fixedSize"), Prop->HasAnyPropertyFlags(CPF_EditFixedSize));
		}
		else if (const FSetProperty* SP = CastField<FSetProperty>(Prop))
		{
			FScriptSetHelper H(SP, Value);
			P->SetStringField(TEXT("container"), TEXT("set"));
			P->SetNumberField(TEXT("count"), H.Num());
			P->SetStringField(TEXT("inner"), TypeOf(SP->ElementProp));
		}
		else if (const FMapProperty* MP = CastField<FMapProperty>(Prop))
		{
			FScriptMapHelper H(MP, Value);
			P->SetStringField(TEXT("container"), TEXT("map"));
			P->SetNumberField(TEXT("count"), H.Num());
			P->SetStringField(TEXT("inner"), TypeOf(MP->ValueProp));
		}
		P->SetField(TEXT("value"), ToJson(Prop, Value, MaxChars));
		return P;
	}

	TArray<TSharedPtr<FJsonValue>> ListProps(UStruct* Struct, const void* Container, const FString& Filter, int32 MaxChars, const UObject* Owner)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			FProperty* Prop = *It;
			// 只列 UPROPERTY 里编辑器或蓝图看得见的；纯 C++ 内部状态（没有这些标记）也列出来，排查时常要看，但跳过 Transient 的大缓存不做特殊处理
			if (!Filter.IsEmpty() && !StartsWithNoCase(Prop->GetAuthoredName(), Filter))
			{
				continue;
			}
			Out.Add(MakeShared<FJsonValueObject>(PropInfo(Prop, Container, MaxChars, Owner)));
		}
		return Out;
	}

	TArray<TSharedPtr<FJsonValue>> ListSavedProps(UObject* Obj, int32 MaxChars)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		if (!Obj)
		{
			return Out;
		}
		for (TFieldIterator<FProperty> It(Obj->GetClass()); It; ++It)
		{
			FProperty* Prop = *It;
			if (Prop->HasAnyPropertyFlags(CPF_Transient | CPF_DuplicateTransient))
			{
				continue;
			}
			Out.Add(MakeShared<FJsonValueObject>(PropInfo(Prop, Obj, MaxChars, Obj)));
		}
		return Out;
	}

	TSet<FString>& DirtyPackages()
	{
		static TSet<FString> Set;
		return Set;
	}

	TSharedPtr<FJsonObject> Brief(const UObject* Obj)
	{
		TSharedPtr<FJsonObject> O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("path"), Obj->GetPathName());
		O->SetStringField(TEXT("name"), Obj->GetName());
		O->SetStringField(TEXT("class"), Obj->GetClass()->GetName());
		return O;
	}

	bool SameJsonValue(const TSharedPtr<FJsonValue>& A, const TSharedPtr<FJsonValue>& B)
	{
		if (!A.IsValid() || !B.IsValid())
		{
			return A.IsValid() == B.IsValid();
		}
		FString SA;
		FString SB;
		if (A->TryGetString(SA) && B->TryGetString(SB))
		{
			return SA.Equals(SB, ESearchCase::IgnoreCase);
		}
		double NA = 0;
		double NB = 0;
		if (A->Type == EJson::Number && B->Type == EJson::Number && A->TryGetNumber(NA) && B->TryGetNumber(NB))
		{
			return FMath::IsNearlyEqual(NA, NB, 1e-6);
		}
		const auto Text = [](const TSharedPtr<FJsonValue>& V)
		{
			FString S;
			const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> W = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&S);
			FJsonSerializer::Serialize(V, FString(), W);
			return S;
		};
		return Text(A) == Text(B);
	}

}
