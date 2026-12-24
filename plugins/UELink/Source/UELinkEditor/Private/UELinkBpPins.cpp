// 见 UELinkBpPins.h
#include "UELinkBpPins.h"
#include "AgentPanelBridgeUtil.h"
#include "AgentPanelEditorShared.h"
#include "UELinkCompat.h"

#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "JsonObjectConverter.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Misc/OutputDevice.h"
#include "UObject/Class.h"
#include "UObject/Interface.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/StructOnScope.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"

using namespace AgentPanel;
using namespace AgentPanelEd;

namespace UELinkBp
{
	static bool ParseTerminal(const FString& Raw, FEdGraphPinType& T, FString& Error)
	{
		const FString S = Raw.TrimStartAndEnd();
		const FString L = S.ToLower();
		if (L == TEXT("bool") || L == TEXT("boolean"))
		{
			T.PinCategory = UEdGraphSchema_K2::PC_Boolean;
		}
		else if (L == TEXT("int") || L == TEXT("int32") || L == TEXT("integer"))
		{
			T.PinCategory = UEdGraphSchema_K2::PC_Int;
		}
		else if (L == TEXT("int64"))
		{
			T.PinCategory = UEdGraphSchema_K2::PC_Int64;
		}
		else if (L == TEXT("float") || L == TEXT("double") || L == TEXT("real"))
		{
			// 蓝图里的浮点数统一是 real，子类别区分单精度 / 双精度；蓝图变量用双精度
			T.PinCategory = UEdGraphSchema_K2::PC_Real;
			T.PinSubCategory = UEdGraphSchema_K2::PC_Double;
		}
		else if (L == TEXT("byte") || L == TEXT("uint8"))
		{
			T.PinCategory = UEdGraphSchema_K2::PC_Byte;
		}
		else if (L == TEXT("name") || L == TEXT("fname"))
		{
			T.PinCategory = UEdGraphSchema_K2::PC_Name;
		}
		else if (L == TEXT("string") || L == TEXT("fstring"))
		{
			T.PinCategory = UEdGraphSchema_K2::PC_String;
		}
		else if (L == TEXT("text") || L == TEXT("ftext"))
		{
			T.PinCategory = UEdGraphSchema_K2::PC_Text;
		}
		else
		{
			// class<X> / soft<X> / softclass<X>
			int32 Lt = INDEX_NONE;
			if (S.FindChar(TEXT('<'), Lt) && S.EndsWith(TEXT(">")))
			{
				const FString Wrap = S.Left(Lt).ToLower();
				const FString Inner = S.Mid(Lt + 1, S.Len() - Lt - 2).TrimStartAndEnd();
				UClass* C = FindClassByName(Inner);
				if (!C)
				{
					Error = FString::Printf(TEXT("类型 %s 里找不到类 %s"), *S, *Inner);
					return false;
				}
				if (AmbiguousClass(Inner, C, Error))
				{
					return false;
				}
				if (Wrap == TEXT("class") || Wrap == TEXT("tsubclassof"))
				{
					T.PinCategory = UEdGraphSchema_K2::PC_Class;
				}
				else if (Wrap == TEXT("soft") || Wrap == TEXT("tsoftobjectptr"))
				{
					T.PinCategory = UEdGraphSchema_K2::PC_SoftObject;
				}
				else if (Wrap == TEXT("softclass") || Wrap == TEXT("tsoftclassptr"))
				{
					T.PinCategory = UEdGraphSchema_K2::PC_SoftClass;
				}
				else
				{
					Error = FString::Printf(TEXT("不认识的类型写法 %s"), *S);
					return false;
				}
				T.PinSubCategoryObject = C;
				return true;
			}
			if (UScriptStruct* Struct = FindStructByName(S))
			{
				T.PinCategory = UEdGraphSchema_K2::PC_Struct;
				T.PinSubCategoryObject = Struct;
			}
			else if (UEnum* Enum = FindEnumByName(S))
			{
				T.PinCategory = UEdGraphSchema_K2::PC_Byte;
				T.PinSubCategoryObject = Enum;
			}
			else if (UClass* C = FindClassByName(S))
			{
				if (AmbiguousClass(S, C, Error))
				{
					return false;
				}
				if (C->IsChildOf(UInterface::StaticClass()))
				{
					T.PinCategory = UEdGraphSchema_K2::PC_Interface;
				}
				else
				{
					T.PinCategory = UEdGraphSchema_K2::PC_Object;
				}
				T.PinSubCategoryObject = C;
			}
			else
			{
				Error = FString::Printf(TEXT("不认识的类型 %s。能写：bool、int、int64、float、byte、name、string、text、结构体名（Vector、Transform、自定义结构）、枚举名、类名（对象引用）、class<类>、soft<类>，外面可以套 array<>、set<>、map<键,值>"), *S);
				return false;
			}
		}
		return true;
	}

	bool ParseType(const FString& Raw, FEdGraphPinType& T, FString& Error)
	{
		const FString S = Raw.TrimStartAndEnd();
		const FString L = S.ToLower();
		const auto Inner = [&S](int32 PrefixLen)
		{
			return S.Mid(PrefixLen, S.Len() - PrefixLen - 1);
		};
		if ((L.StartsWith(TEXT("array<")) || L.StartsWith(TEXT("tarray<"))) && S.EndsWith(TEXT(">")))
		{
			T.ContainerType = EPinContainerType::Array;
			return ParseTerminal(Inner(L.StartsWith(TEXT("t")) ? 7 : 6), T, Error);
		}
		if ((L.StartsWith(TEXT("set<")) || L.StartsWith(TEXT("tset<"))) && S.EndsWith(TEXT(">")))
		{
			T.ContainerType = EPinContainerType::Set;
			return ParseTerminal(Inner(L.StartsWith(TEXT("t")) ? 5 : 4), T, Error);
		}
		if ((L.StartsWith(TEXT("map<")) || L.StartsWith(TEXT("tmap<"))) && S.EndsWith(TEXT(">")))
		{
			const FString Both = Inner(L.StartsWith(TEXT("t")) ? 5 : 4);
			FString Key;
			FString Value;
			if (!Both.Split(TEXT(","), &Key, &Value))
			{
				Error = FString::Printf(TEXT("map 要写成 map<键类型,值类型>：%s"), *S);
				return false;
			}
			FEdGraphPinType ValueType;
			if (!ParseTerminal(Key, T, Error) || !ParseTerminal(Value, ValueType, Error))
			{
				return false;
			}
			T.ContainerType = EPinContainerType::Map;
			T.PinValueType = FEdGraphTerminalType::FromPinType(ValueType);
			return true;
		}
		return ParseTerminal(S, T, Error);
	}

	// ---------- 默认值 ----------
	/** 接住 ImportText 报的原因：默认只写进输出日志，Agent 看不到 */
	struct FUELinkPinNote : public FOutputDevice
	{
		FString Text;
		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type, const FName&) override
		{
			if (!Text.IsEmpty())
			{
				Text += TEXT("；");
			}
			Text += V;
		}
	};

	/** 单个值（文字、数字、布尔、null）转成文本；对象和数组不收，返回 false */
	static bool ScalarText(const TSharedPtr<FJsonValue>& V, FString& Out)
	{
		if (!V.IsValid() || V->Type == EJson::Object || V->Type == EJson::Array || V->Type == EJson::None)
		{
			return false;
		}
		if (V->Type == EJson::Null)
		{
			Out.Reset();
			return true;
		}
		if (V->Type == EJson::Boolean)
		{
			Out = V->AsBool() ? TEXT("true") : TEXT("false");
			return true;
		}
		if (V->Type == EJson::Number)
		{
			const double D = V->AsNumber();
			// 整数不带小数点：int 引脚不认 "3.0"。太大的放不进 int64，按小数写
			if (FMath::Abs(D) < 9.0e15 && FMath::IsNearlyEqual(D, FMath::RoundToDouble(D)))
			{
				Out = FString::Printf(TEXT("%lld"), static_cast<int64>(FMath::RoundToDouble(D)));
			}
			else
			{
				Out = FString::SanitizeFloat(D);
			}
			return true;
		}
		return V->TryGetString(Out);
	}

	/** 字段名对不对得上：全名或首字母（Pitch / P），不分大小写 */
	static bool AxisIs(const FString& Got, const TCHAR* Want)
	{
		return Got.Equals(Want, ESearchCase::IgnoreCase) || (Got.Len() == 1 && FChar::ToUpper(Got[0]) == Want[0]);
	}

	/** {X,Y,Z}、[x,y,z]、"x,y,z"、"(X=1,Y=2,Z=3)" 都读成三个数。Out 先由调用方填好，对象里少写的保持原样（缩放是 1）；多写的、不是数的算错 */
	static bool ReadTriple(const TSharedPtr<FJsonValue>& V, const TCHAR* const* Keys, double* Out)
	{
		if (!V.IsValid())
		{
			return false;
		}
		const auto Number = [](const FString& Text, double& Num)
		{
			const FString S = Text.TrimStartAndEnd();
			if (!S.IsNumeric())
			{
				return false;
			}
			Num = FCString::Atod(*S);
			return true;
		};
		const auto Put = [&](const FString& Key, double Num)
		{
			for (int32 i = 0; i < 3; ++i)
			{
				if (AxisIs(Key, Keys[i]))
				{
					Out[i] = Num;
					return true;
				}
			}
			return false;
		};
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		if (V->Type == EJson::Array && V->TryGetArray(Arr) && Arr)
		{
			if (Arr->Num() != 3)
			{
				return false;
			}
			for (int32 i = 0; i < 3; ++i)
			{
				if (!(*Arr)[i].IsValid() || !(*Arr)[i]->TryGetNumber(Out[i]))
				{
					return false;
				}
			}
			return true;
		}
		const TSharedPtr<FJsonObject>* Obj = nullptr;
		if (V->Type == EJson::Object && V->TryGetObject(Obj) && Obj && Obj->IsValid())
		{
			for (const auto& Pair : (*Obj)->Values)
			{
				double Num = 0;
				if (!Pair.Value.IsValid() || !Pair.Value->TryGetNumber(Num) || !Put(UELINK_JSON_KEY(Pair.Key), Num))
				{
					return false;
				}
			}
			return (*Obj)->Values.Num() > 0;
		}
		FString Text;
		if (V->Type != EJson::String || !V->TryGetString(Text))
		{
			return false;
		}
		Text = Text.TrimStartAndEnd();
		const bool bNamed = Text.StartsWith(TEXT("(")) && Text.EndsWith(TEXT(")"));
		if (bNamed)
		{
			Text = Text.Mid(1, Text.Len() - 2);
		}
		TArray<FString> Parts;
		Text.ParseIntoArray(Parts, TEXT(","), false);
		if (Parts.Num() != 3)
		{
			return false;
		}
		for (int32 i = 0; i < 3; ++i)
		{
			FString Key;
			FString Num;
			double D = 0;
			if (Parts[i].Split(TEXT("="), &Key, &Num))
			{
				if (!Number(Num, D) || !Put(Key.TrimStartAndEnd(), D))
				{
					return false;
				}
			}
			else if (!Number(Parts[i], Out[i]))
			{
				return false;
			}
		}
		return true;
	}

	static FString TripleText(const double* V)
	{
		return FString::Printf(TEXT("%s,%s,%s"), *FString::SanitizeFloat(V[0]), *FString::SanitizeFloat(V[1]), *FString::SanitizeFloat(V[2]));
	}

	static const TCHAR* const GUELinkAxisXYZ[3] = { TEXT("X"), TEXT("Y"), TEXT("Z") };
	static const TCHAR* const GUELinkAxisPYR[3] = { TEXT("Pitch"), TEXT("Yaw"), TEXT("Roll") };

	/** 变换引脚存的是「位置|旋转|缩放」三段 */
	static bool TransformText(const TSharedPtr<FJsonValue>& V, FString& Out, FString& Error)
	{
		const TSharedPtr<FJsonObject>* Obj = nullptr;
		if (V->Type == EJson::String && V->TryGetString(Out))
		{
			FTransform Ignored;
			if (Ignored.InitFromString(Out))
			{
				return true;
			}
		}
		else if (V->Type == EJson::Object && V->TryGetObject(Obj) && Obj && Obj->IsValid())
		{
			double Loc[3] = { 0, 0, 0 };
			double Rot[3] = { 0, 0, 0 };
			double Scale[3] = { 1, 1, 1 };
			bool bOk = true;
			for (const auto& Pair : (*Obj)->Values)
			{
				const FString Key = UELINK_JSON_KEY(Pair.Key);
				if (Key.Equals(TEXT("Location"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("Translation"), ESearchCase::IgnoreCase))
				{
					bOk = bOk && ReadTriple(Pair.Value, GUELinkAxisXYZ, Loc);
				}
				else if (Key.Equals(TEXT("Rotation"), ESearchCase::IgnoreCase))
				{
					bOk = bOk && ReadTriple(Pair.Value, GUELinkAxisPYR, Rot);
				}
				else if (Key.Equals(TEXT("Scale"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("Scale3D"), ESearchCase::IgnoreCase))
				{
					bOk = bOk && ReadTriple(Pair.Value, GUELinkAxisXYZ, Scale);
				}
				else
				{
					bOk = false;
				}
			}
			if (bOk)
			{
				Out = FString::Printf(TEXT("%s|%s|%s"), *TripleText(Loc), *TripleText(Rot), *TripleText(Scale));
				return true;
			}
		}
		Error = TEXT("变换要写成 {\"Location\":{X,Y,Z},\"Rotation\":{Pitch,Yaw,Roll},\"Scale\":{X,Y,Z}}");
		return false;
	}

	/** 一段文字最长多少：引擎把它读进结构体的 Name 字段时，超过 1023 个字会直接断言（编辑器就没了） */
	static constexpr int32 GMaxStructWord = 1000;

	/** 对象、数组里（含键）有没有太长的一段文字，或者套得太深（引擎的转换是递归的） */
	static bool HasLongWord(const TSharedPtr<FJsonValue>& V, int32 Depth = 0)
	{
		if (!V.IsValid())
		{
			return false;
		}
		if (Depth > 32)
		{
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
		const TSharedPtr<FJsonObject>* Obj = nullptr;
		if (V->Type == EJson::Array && V->TryGetArray(Arr) && Arr)
		{
			return Arr->ContainsByPredicate([Depth](const TSharedPtr<FJsonValue>& One) { return HasLongWord(One, Depth + 1); });
		}
		if (V->Type == EJson::Object && V->TryGetObject(Obj) && Obj && Obj->IsValid())
		{
			for (const auto& Pair : (*Obj)->Values)
			{
				const FString Key = UELINK_JSON_KEY(Pair.Key);
				if (Key.Len() > GMaxStructWord || HasLongWord(Pair.Value, Depth + 1))
				{
					return true;
				}
			}
			return false;
		}
		FString Text;
		return V->Type == EJson::String && V->TryGetString(Text) && Text.Len() > GMaxStructWord;
	}

	/** UE 的文本写法 (字段=值,字段="值") 里有没有太长的一段：引号里算一段，引号外按逗号、括号、等号分 */
	static bool HasLongRun(const FString& Text)
	{
		int32 Run = 0;
		bool bQuoted = false;
		for (int32 i = 0; i < Text.Len(); ++i)
		{
			const TCHAR C = Text[i];
			if (C == TEXT('"'))
			{
				bQuoted = !bQuoted;
				Run = 0;
				continue;
			}
			if (!bQuoted && (C == TEXT(',') || C == TEXT('(') || C == TEXT(')') || C == TEXT('=')))
			{
				Run = 0;
				continue;
			}
			if (bQuoted && C == TEXT('\\'))
			{
				// 转义的下一个字符跟着算，不当成引号结束
				++i;
			}
			if (++Run > GMaxStructWord)
			{
				return true;
			}
		}
		return false;
	}

	/** 其他结构体：对象按字段名写进一个临时结构再导出成文本，文本先试着读一遍，都不行就报错 */
	static bool StructText(const UScriptStruct* Struct, const TSharedPtr<FJsonValue>& V, FString& Out, FString& Error)
	{
		const FStructOnScope Temp(Struct);
		uint8* Mem = const_cast<uint8*>(Temp.GetStructMemory());
		if (!Mem)
		{
			Error = FString::Printf(TEXT("结构体 %s 现在用不了（可能编译出错了）"), *Struct->GetName());
			return false;
		}
		if (V->Type != EJson::String && HasLongWord(V))
		{
			Error = FString::Printf(TEXT("结构体 %s 的值里有一段文字超过 %d 字（或者套得太深），引脚上放不下：长文字单独连一个节点进来"), *Struct->GetName(), GMaxStructWord);
			return false;
		}
		const TSharedPtr<FJsonObject>* Obj = nullptr;
		if (V->Type == EJson::Object && V->TryGetObject(Obj) && Obj && Obj->IsValid())
		{
			TArray<FString> Known;
			for (TFieldIterator<FProperty> It(Struct); It; ++It)
			{
				Known.Add(It->GetAuthoredName());
			}
			for (const auto& Pair : (*Obj)->Values)
			{
				const FString Key = UELINK_JSON_KEY(Pair.Key);
				if (!Known.ContainsByPredicate([&Key](const FString& One) { return One.Equals(Key, ESearchCase::IgnoreCase); }))
				{
					Error = FString::Printf(TEXT("结构体 %s 没有字段 %s，有：%s"), *Struct->GetName(), *Key, *FString::Join(Known, TEXT("、")));
					return false;
				}
			}
			if (!FJsonObjectConverter::JsonObjectToUStruct(Obj->ToSharedRef(), Struct, Mem))
			{
				Error = FString::Printf(TEXT("值写不进结构体 %s：字段的类型对不上"), *Struct->GetName());
				return false;
			}
			Out.Reset();
			Struct->ExportText(Out, Mem, nullptr, nullptr, PPF_None, nullptr, true);
			return true;
		}
		if (V->Type == EJson::String && V->TryGetString(Out))
		{
			if (HasLongRun(Out))
			{
				Error = FString::Printf(TEXT("结构体 %s 的值里有一段文字超过 %d 字，引脚上放不下：长文字单独连一个节点进来"), *Struct->GetName(), GMaxStructWord);
				return false;
			}
			FUELinkPinNote Note;
			if (Struct->ImportText(*Out, Mem, nullptr, PPF_None, &Note, Struct->GetName(), true))
			{
				return true;
			}
			Error = FString::Printf(TEXT("%s 不是结构体 %s 的写法：写 {字段: 值}，或 UE 的文本 (字段=值,…)%s%s"), *Out.Left(200), *Struct->GetName(), Note.Text.IsEmpty() ? TEXT("") : TEXT("。引擎的原话："), *Note.Text.Left(300));
			return false;
		}
		Error = FString::Printf(TEXT("结构体 %s 要写成 {字段: 值}"), *Struct->GetName());
		return false;
	}

	/** 枚举值：内部名、带前缀的全名、显示名都认，换成内部名（用户自建枚举的内部名是 NewEnumerator0 这种，Agent 只看得到显示名） */
	static bool EnumText(const UEnum* Enum, const FString& In, FString& Out, FString& Error)
	{
		const FString Want = In.TrimStartAndEnd();
		TArray<FString> Names;
		// 最后一项是引擎自动加的 _MAX，不是能选的值
		const int32 Num = Enum->ContainsExistingMax() ? Enum->NumEnums() - 1 : Enum->NumEnums();
		for (int32 i = 0; i < Num; ++i)
		{
			const FString Short = Enum->GetNameStringByIndex(i);
			const FString Display = Enum->GetDisplayNameTextByIndex(i).ToString();
			if (Short.Equals(Want, ESearchCase::IgnoreCase) || Display.Equals(Want, ESearchCase::IgnoreCase) || Enum->GetNameByIndex(i).ToString().Equals(Want, ESearchCase::IgnoreCase) || LexToString(Enum->GetValueByIndex(i)) == Want)
			{
				Out = Short;
				return true;
			}
			if (Names.Num() < 30)
			{
				Names.Add(Display == Short ? Short : FString::Printf(TEXT("%s（%s）"), *Display, *Short));
			}
		}
		Error = FString::Printf(TEXT("枚举 %s 没有 %s，能写：%s"), *Enum->GetName(), *Want, *FString::Join(Names, TEXT("、")));
		return false;
	}

	/** 引脚上现在的默认值，给回读用。按名字重新找：设完默认值有的节点会重建引脚（按类生成的那些），旧指针不能再读 */
	static FString PinDefaultText(const UEdGraphNode* Node, const FName Name)
	{
		const UEdGraphPin* Pin = Node->FindPin(Name, EGPD_Input);
		if (!Pin)
		{
			return FString();
		}
		// 文本引脚只回显示的那句：引擎的写法带着命名空间和 key，Agent 用不上
		return Pin->DefaultObject ? Pin->DefaultObject->GetPathName() : !Pin->DefaultTextValue.IsEmpty() ? Pin->DefaultTextValue.ToString() : Pin->GetDefaultAsString();
	}

	/** 引擎的文字写法（NSLOCTEXT(…)、INVTEXT(…)、LOCTABLE(…)），没有 key 的就是那句话本身 */
	static FString TextSource(const FTextProperty* Prop, const FText& Text)
	{
		FString Out;
		Prop->ExportTextItem_Direct(Out, &Text, nullptr, nullptr, PPF_None);
		return Out;
	}

	/**
	 * 文本引脚：新文字配好本地化的 key（规则和改属性一样，见 UELinkTextKeys.cpp），和人在节点上打字一样。
	 * 只写字面内容的话本地化收集不到它，别的语言永远显示原文。OutSource 是要写进引脚的写法，bOutSame 是和现在的一样
	 */
	static bool TextPinValue(const UEdGraphPin* Pin, const FString& Words, FText& OutValue, FString& OutSource, bool& bOutSame, FString& Error)
	{
		OutValue = FText::GetEmpty();
		OutSource.Reset();
		if (Words.IsEmpty())
		{
			bOutSame = Pin->DefaultTextValue.IsEmpty();
			return true;
		}
		// 引脚不是 UObject，没有自己的属性可用：借一个文本属性的类型来转换，值用我们自己的
		FTextProperty* Prop = FindFProperty<FTextProperty>(FBPVariableDescription::StaticStruct(), TEXT("Category"));
		if (!Prop)
		{
			OutValue = FText::FromString(Words);
			OutSource = Words;
			bOutSame = Pin->DefaultTextValue.ToString().Equals(Words, ESearchCase::CaseSensitive);
			return true;
		}
		OutValue = Pin->DefaultTextValue;
		if (!FromJson(Prop, &OutValue, MakeShared<FJsonValueString>(Words), Error))
		{
			// 报错里写的是借来的属性名，换掉
			Error.ReplaceInline(*Prop->GetAuthoredName(), TEXT("这个引脚"), ESearchCase::CaseSensitive);
			return false;
		}
		OutSource = TextSource(Prop, OutValue);
		bOutSame = TextSource(Prop, Pin->DefaultTextValue).Equals(OutSource, ESearchCase::CaseSensitive);
		return true;
	}

	/** 资源、类、对象引脚：值是路径，先确认找得到、类型对得上（引擎找不到时会悄悄写成空） */
	static bool SetObjectDefault(const UEdGraphSchema_K2* K2, UEdGraphPin* Pin, const FString& Path, bool& bOutSame, FString& Error)
	{
		const UEdGraphNode* Node = Pin->GetOwningNode();
		const FName Name = Pin->PinName;
		const FName Category = Pin->PinType.PinCategory;
		const bool bClass = Category == UEdGraphSchema_K2::PC_Class || Category == UEdGraphSchema_K2::PC_SoftClass;
		const bool bSoft = Category == UEdGraphSchema_K2::PC_SoftObject || Category == UEdGraphSchema_K2::PC_SoftClass;
		const FString Want = Path.TrimStartAndEnd();
		if (Want.IsEmpty() || Want.Equals(TEXT("None"), ESearchCase::IgnoreCase))
		{
			bOutSame = bSoft ? Pin->DefaultValue.IsEmpty() : !Pin->DefaultObject;
			if (bOutSame)
			{
				return true;
			}
			if (bSoft)
			{
				K2->TrySetDefaultValue(*Pin, FString(), true);
			}
			else
			{
				K2->TrySetDefaultObject(*Pin, nullptr, true);
			}
			return true;
		}
		const UClass* Base = Cast<UClass>(Pin->PinType.PinSubCategoryObject.Get());
		UObject* Obj = nullptr;
		if (bClass)
		{
			UClass* Class = FindClassByName(Want);
			if (!Class)
			{
				Error = FString::Printf(TEXT("找不到类 %s"), *Want);
				return false;
			}
			if (AmbiguousClass(Want, Class, Error))
			{
				return false;
			}
			if (Base && !Class->IsChildOf(Base))
			{
				Error = FString::Printf(TEXT("%s 不是 %s 的子类，这个引脚放不进去"), *Class->GetName(), *Base->GetName());
				return false;
			}
			Obj = Class;
		}
		else
		{
			Obj = LoadAsset(Want, Error);
			if (!Obj)
			{
				return false;
			}
			if (Base && !Base->HasAnyClassFlags(CLASS_Interface) && !Obj->IsA(Base))
			{
				Error = FString::Printf(TEXT("%s 是 %s，这个引脚要 %s"), *Obj->GetPathName(), *Obj->GetClass()->GetName(), *Base->GetName());
				return false;
			}
		}
		const FString Why = bSoft ? K2->IsPinDefaultValid(Pin, Obj->GetPathName(), nullptr, FText::GetEmpty()) : K2->IsPinDefaultValid(Pin, FString(), Obj, FText::GetEmpty());
		if (!Why.IsEmpty())
		{
			Error = FString::Printf(TEXT("编辑器不接受这个默认值：%s"), *Why);
			return false;
		}
		bOutSame = bSoft ? Pin->DefaultValue.Equals(Obj->GetPathName(), ESearchCase::CaseSensitive) : Pin->DefaultObject == Obj;
		if (bOutSame)
		{
			return true;
		}
		if (bSoft)
		{
			K2->TrySetDefaultValue(*Pin, Obj->GetPathName(), true);
			return true;
		}
		K2->TrySetDefaultObject(*Pin, Obj, true);
		const UEdGraphPin* Now = Node->FindPin(Name, EGPD_Input);
		if (!Now || Now->DefaultObject.Get() != Obj)
		{
			Error = FString::Printf(TEXT("%s 没写进去：这个引脚只能连线（关卡里的对象不能当默认值）"), *Obj->GetPathName());
			return false;
		}
		return true;
	}

	bool SetPinDefault(UEdGraphPin* Pin, const TSharedPtr<FJsonValue>& Value, FString& OutText, bool& bOutSame, FString& Error)
	{
		bOutSame = false;
		UEdGraphNode* Node = Pin ? Pin->GetOwningNodeUnchecked() : nullptr;
		const UEdGraphSchema* Schema = Node ? Node->GetSchema() : nullptr;
		if (!Schema)
		{
			Error = TEXT("这个引脚已经不在图里了");
			return false;
		}
		const FName Key = Pin->PinName;
		const FString PinName = Key.ToString();
		if (!Value.IsValid())
		{
			Error = FString::Printf(TEXT("没有给引脚 %s 的值（要清空写空字符串）"), *PinName);
			return false;
		}
		if (Pin->Direction != EGPD_Input || IsExec(Pin))
		{
			Error = FString::Printf(TEXT("%s 不是数据输入引脚，没有默认值可设"), *PinName);
			return false;
		}
		if (Pin->PinType.IsContainer())
		{
			Error = FString::Printf(TEXT("%s 是数组 / 集合 / 映射引脚，没有默认值可写：放一个 MakeArray 这类节点连上去"), *PinName);
			return false;
		}
		if (Pin->bDefaultValueIsIgnored)
		{
			Error = FString::Printf(TEXT("%s 只能连线，没有默认值可写"), *PinName);
			return false;
		}
		// 不在这里标脏：值可能和原来一样
		Node->Modify(false);
		FString Text;
		const UEdGraphSchema_K2* K2 = Cast<UEdGraphSchema_K2>(Schema);
		if (!K2)
		{
			// 不是蓝图图表（材质函数这类）：没有可用的校验，按文本写，写完回读
			if (!ScalarText(Value, Text))
			{
				Error = FString::Printf(TEXT("引脚 %s 不收对象或数组"), *PinName);
				return false;
			}
			const FString Was = PinDefaultText(Node, Key);
			Schema->TrySetDefaultValue(*Pin, Text, true);
			OutText = PinDefaultText(Node, Key);
			bOutSame = OutText.Equals(Was, ESearchCase::CaseSensitive);
			return true;
		}

		const FEdGraphPinType& Type = Pin->PinType;
		const FName Category = Type.PinCategory;
		if (Category == UEdGraphSchema_K2::PC_Object || Category == UEdGraphSchema_K2::PC_Interface || Category == UEdGraphSchema_K2::PC_Class || Category == UEdGraphSchema_K2::PC_SoftObject || Category == UEdGraphSchema_K2::PC_SoftClass)
		{
			if (!ScalarText(Value, Text))
			{
				Error = FString::Printf(TEXT("引脚 %s 要一个资源或类的路径"), *PinName);
				return false;
			}
			if (!SetObjectDefault(K2, Pin, Text, bOutSame, Error))
			{
				Error = FString::Printf(TEXT("引脚 %s：%s"), *PinName, *Error);
				return false;
			}
			OutText = PinDefaultText(Node, Key);
			return true;
		}

		bool bOk = false;
		const bool bText = Category == UEdGraphSchema_K2::PC_Text;
		FText NewText;
		UObject* Sub = Type.PinSubCategoryObject.Get();
		const UScriptStruct* Struct = Category == UEdGraphSchema_K2::PC_Struct ? Cast<UScriptStruct>(Sub) : nullptr;
		FString Raw;
		// 结构体写空字符串也是清空，和 null 一样
		if (Value->Type == EJson::Null || (Struct && Value->Type == EJson::String && Value->TryGetString(Raw) && Raw.TrimStartAndEnd().IsEmpty()))
		{
			bOk = true;
		}
		else if (Struct)
		{
			const FString StructName = Struct->GetName();
			const bool bRotator = StructName == TEXT("Rotator");
			if (bRotator || StructName == TEXT("Vector") || StructName == TEXT("Vector3f"))
			{
				double Nums[3] = { 0, 0, 0 };
				bOk = ReadTriple(Value, bRotator ? GUELinkAxisPYR : GUELinkAxisXYZ, Nums);
				Text = TripleText(Nums);
				if (!bOk)
				{
					Error = bRotator ? TEXT("旋转要写成 {Pitch,Yaw,Roll}、[俯仰,偏航,滚转] 或 \"俯仰,偏航,滚转\"") : TEXT("向量要写成 {X,Y,Z}、[x,y,z] 或 \"x,y,z\"");
				}
			}
			else if (StructName == TEXT("Transform"))
			{
				bOk = TransformText(Value, Text, Error);
			}
			else
			{
				bOk = StructText(Struct, Value, Text, Error);
			}
		}
		else if (!ScalarText(Value, Text))
		{
			Error = FString::Printf(TEXT("要 %s，不收对象或数组"), *PinTypeText(Type));
		}
		else if (const UEnum* Enum = Cast<UEnum>(Sub))
		{
			bOk = EnumText(Enum, Text, Text, Error);
		}
		else
		{
			bOk = true;
		}
		if (bOk && Category == UEdGraphSchema_K2::PC_Name && Text.Len() > GMaxStructWord)
		{
			// 编译时要做成 FName，太长引擎会断言
			bOk = false;
			Error = FString::Printf(TEXT("Name 最多 %d 字，收到 %d 字"), GMaxStructWord, Text.Len());
		}
		if (bOk)
		{
			// 编辑器自己的校验：它不通过时 TrySetDefaultValue 什么都不写、也不报错
			const FString Why = K2->IsPinDefaultValid(Pin, bText ? FString() : Text, nullptr, FText::GetEmpty());
			if (!Why.IsEmpty())
			{
				bOk = false;
				Error = FString::Printf(TEXT("编辑器不接受 %s：%s"), *Text.Left(200), *Why);
			}
		}
		if (bOk && bText)
		{
			const FString Words = Text;
			bOk = TextPinValue(Pin, Words, NewText, Text, bOutSame, Error);
		}
		if (!bOk)
		{
			Error = FString::Printf(TEXT("引脚 %s（%s）的默认值没写进去：%s"), *PinName, *PinTypeText(Type), *Error);
			return false;
		}
		if (!bText)
		{
			// 引脚上存的就是这份文字时不写：写一次引擎就把蓝图标成改过
			bOutSame = !Pin->DefaultObject && Pin->DefaultValue.Equals(Text, ESearchCase::CaseSensitive);
		}
		if (!bOutSame)
		{
			K2->TrySetDefaultValue(*Pin, Text, true);
			// 带 key 的写法引擎没认出来时会把整段当成要显示的字：宁可没有 key，也不能显示错。写完引脚可能重建过，按名字重新找
			UEdGraphPin* Now = bText ? Node->FindPin(Key, EGPD_Input) : nullptr;
			if (Now && !Now->DefaultTextValue.ToString().Equals(NewText.ToString(), ESearchCase::CaseSensitive))
			{
				K2->TrySetDefaultValue(*Now, NewText.ToString(), true);
			}
		}
		OutText = PinDefaultText(Node, Key);
		return true;
	}

	bool VariableDefaultText(UBlueprint* BP, const FName Name, const TSharedPtr<FJsonValue>& Value, FString& OutText, FString& Error)
	{
		if (!Value.IsValid() || Value->Type == EJson::Null)
		{
			OutText.Reset();
			return true;
		}
		UClass* Class = BP->SkeletonGeneratedClass ? BP->SkeletonGeneratedClass.Get() : BP->GeneratedClass.Get();
		FProperty* Prop = Class ? FindFProperty<FProperty>(Class, Name) : nullptr;
		if (!Prop)
		{
			Error = FString::Printf(TEXT("变量 %s 还没进生成的类，默认值写不进去：先编译通过再设"), *Name.ToString());
			return false;
		}
		void* Temp = Prop->AllocateAndInitializeValue();
		FString Why;
		bool bOk = FromJson(Prop, Temp, Value, Why);
		if (bOk)
		{
			OutText.Reset();
			bOk = FBlueprintEditorUtils::PropertyValueToString_Direct(Prop, static_cast<const uint8*>(Temp), OutText, nullptr, PPF_None);
			if (!bOk)
			{
				Why = TEXT("这个类型没法写成默认值文本");
			}
		}
		Prop->DestroyAndFreeValue(Temp);
		if (!bOk)
		{
			Error = FString::Printf(TEXT("变量 %s 的默认值没写进去：%s"), *Name.ToString(), *Why);
		}
		return bOk;
	}
}
