// JSON 写进属性（2.29.0 从 AgentPanelBridgeUtil.cpp 拆出来）。
// 引擎的 JSON 转换很宽松：认不出的文字当 0、结构体里不认识的字段直接跳过、给对象引用一个 JSON 对象会造一个挂在临时包下的
// 子对象（保存后变空），而且都报成功。这里先按属性类型核对并规整一遍，再在临时值上转换，成功了才拷回去。
#include "AgentPanelBridgeUtil.h"
#include "UELinkPropJson.h"

#include "JsonObjectConverter.h"
#include "Misc/OutputDevice.h"
#include "Misc/PackageName.h"
#include "UELinkCompat.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"

namespace AgentPanel
{
	// 不用匿名命名空间：单体编译时和别的文件的同名小函数会撞
	namespace JsonIn
	{
		constexpr int32 GJsonInMaxDepth = 64;
		/** FName 最长 1023 字，超过引擎直接断言 */
		constexpr int32 GJsonInMaxName = 1000;

		/** 接住 ImportText 报的警告和错误：默认写进输出日志，用户和 Agent 看不到 */
		struct FImportNote : public FOutputDevice
		{
			FString Text;
			virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName&) override
			{
				if ((Verbosity & ELogVerbosity::VerbosityMask) > ELogVerbosity::Warning)
				{
					return;
				}
				if (!Text.IsEmpty())
				{
					Text += TEXT("；");
				}
				Text += V;
			}
		};

		/**
		 * 文本是不是一个完整的数。引擎用 Atoi / Atod 读，"abc" 会悄悄变成 0，所以自己先看一遍。
		 * 小数允许结尾的 f（C++ 写法）和指数
		 */
		bool ParseNumber(const FString& In, bool bInteger, double& Out)
		{
			FString S = In.TrimStartAndEnd();
			if (!bInteger && S.Len() > 1 && (S.EndsWith(TEXT("f"), ESearchCase::IgnoreCase)))
			{
				S = S.Left(S.Len() - 1);
			}
			int32 i = 0;
			if (S.Len() > 0 && (S[0] == TEXT('+') || S[0] == TEXT('-')))
			{
				++i;
			}
			int32 Digits = 0;
			int32 ExpDigits = 0;
			bool bDot = false;
			bool bExp = false;
			for (; i < S.Len(); ++i)
			{
				const TCHAR C = S[i];
				if (FChar::IsDigit(C))
				{
					++(bExp ? ExpDigits : Digits);
				}
				else if (C == TEXT('.') && !bInteger && !bDot && !bExp)
				{
					bDot = true;
				}
				else if ((C == TEXT('e') || C == TEXT('E')) && !bInteger && !bExp && Digits > 0)
				{
					bExp = true;
					if (i + 1 < S.Len() && (S[i + 1] == TEXT('+') || S[i + 1] == TEXT('-')))
					{
						++i;
					}
				}
				else
				{
					return false;
				}
			}
			if (Digits == 0 || (bExp && ExpDigits == 0))
			{
				return false;
			}
			Out = FCString::Atod(*S);
			return true;
		}

		/** 窄整数能放下的范围；int64 / uint64 用 double 比不准，不查，返回 false */
		bool IntRange(const FProperty* Prop, double& Lo, double& Hi)
		{
			if (Prop->IsA<FByteProperty>()) { Lo = 0; Hi = MAX_uint8; return true; }
			if (Prop->IsA<FInt8Property>()) { Lo = MIN_int8; Hi = MAX_int8; return true; }
			if (Prop->IsA<FInt16Property>()) { Lo = MIN_int16; Hi = MAX_int16; return true; }
			if (Prop->IsA<FUInt16Property>()) { Lo = 0; Hi = MAX_uint16; return true; }
			if (Prop->IsA<FIntProperty>()) { Lo = MIN_int32; Hi = MAX_int32; return true; }
			if (Prop->IsA<FUInt32Property>()) { Lo = 0; Hi = MAX_uint32; return true; }
			return false;
		}

		FString Kind(EJson Type)
		{
			switch (Type)
			{
			case EJson::Null: return TEXT("null");
			case EJson::String: return TEXT("字符串");
			case EJson::Number: return TEXT("数字");
			case EJson::Boolean: return TEXT("布尔值");
			case EJson::Array: return TEXT("数组");
			case EJson::Object: return TEXT("对象");
			default: return TEXT("空值");
			}
		}

		TSharedPtr<FJsonValue> JText(const FString& S) { return MakeShared<FJsonValueString>(S); }

		/** 只写了包名的引用补上资源名（和 path 参数一致）；类属性指的是蓝图生成的类 */
		FString FullRef(const FString& In, bool bClass)
		{
			const FString Ref = In.TrimStartAndEnd();
			if (Ref.IsEmpty())
			{
				return TEXT("None");
			}
			if (!Ref.StartsWith(TEXT("/")) || Ref.Contains(TEXT(".")) || Ref.Contains(TEXT(":")))
			{
				return Ref;
			}
			return Ref + TEXT(".") + FPackageName::GetShortName(Ref) + (bClass ? TEXT("_C") : TEXT(""));
		}

		/** 软引用、惰性引用允许指向没加载、还不存在的，不查能不能找到 */
		bool RefMayBeMissing(const FProperty* Prop)
		{
			return Prop->IsA<FSoftObjectProperty>() || Prop->IsA<FLazyObjectProperty>();
		}

		/** 引用属性现在是不是空的 */
		bool RefIsNull(const FProperty* Prop, const void* Value)
		{
			if (const FObjectPropertyBase* OP = CastField<FObjectPropertyBase>(Prop))
			{
				return OP->GetObjectPropertyValue(Value) == nullptr;
			}
			if (const FInterfaceProperty* IP = CastField<FInterfaceProperty>(Prop))
			{
				return IP->GetPropertyValue(Value).GetObject() == nullptr;
			}
			return false;
		}

		/**
		 * 对象引用：只收路径或 null。引擎找不到路径时只写一行日志、把值清空，照样报成功，
		 * 数组和结构体里的那一项就悄悄变空了，所以在这里先试着找一遍，报得出是哪一项
		 */
		bool CheckRef(FProperty* Prop, const TSharedPtr<FJsonValue>& In, TSharedPtr<FJsonValue>& Out, const FString& At, FString& Error)
		{
			if (In->IsNull())
			{
				// 引擎对 null 是「跳过不改」，这里按清空办：读出来的空引用就是 null，照它写回去要真的变空
				Out = JText(TEXT("None"));
				return true;
			}
			if (In->Type != EJson::String)
			{
				Error = FString::Printf(TEXT("%s 是对象引用，给的是%s。对象引用写资源路径；新建内嵌对象用 class；改它的字段把路径写到字段上，如 Effect.Damage"), *At, *Kind(In->Type));
				return false;
			}
			const bool bClass = Prop->IsA<FClassProperty>() || Prop->IsA<FSoftClassProperty>();
			const FString Ref = FullRef(In->AsString(), bClass);
			FString BadPath;
			if (!SafeObjectPath(Ref, BadPath))
			{
				Error = At + TEXT("：") + BadPath;
				return false;
			}
			Out = JText(Ref);
			if (Ref == TEXT("None") || RefMayBeMissing(Prop))
			{
				return true;
			}
			const FTempValue Probe(Prop);
			FImportNote Note;
			if (Prop->ImportText_Direct(*Ref, Probe.Get(), nullptr, PPF_None, &Note) == nullptr || RefIsNull(Prop, Probe.Get()))
			{
				Error = FString::Printf(TEXT("%s 要的是 %s：找不到 %s，或者它不是这个类型%s"), *At, *TypeOf(Prop), *Ref, bClass ? TEXT("（蓝图类的路径以 _C 结尾，如 /Game/BP_Foo.BP_Foo_C）") : TEXT(""));
				return false;
			}
			return true;
		}

		bool CheckNumber(FProperty* Prop, bool bInteger, const TSharedPtr<FJsonValue>& In, TSharedPtr<FJsonValue>& Out, const FString& At, FString& Error)
		{
			double N = 0;
			if (In->Type == EJson::String)
			{
				if (!ParseNumber(In->AsString(), bInteger, N))
				{
					Error = FString::Printf(TEXT("%s 是%s（%s），「%s」不是"), *At, bInteger ? TEXT("整数") : TEXT("数字"), *TypeOf(Prop), *In->AsString().Left(80));
					return false;
				}
				// 整数留着原文：大于 2^53 的走 double 会丢精度
				Out = bInteger ? JText(In->AsString().TrimStartAndEnd()) : TSharedPtr<FJsonValue>(MakeShared<FJsonValueNumber>(N));
			}
			else if (In->Type == EJson::Boolean)
			{
				bool bValue = false;
				In->TryGetBool(bValue);
				N = bValue ? 1 : 0;
				Out = MakeShared<FJsonValueNumber>(N);
			}
			else if (In->Type != EJson::Number || !In->TryGetNumber(N))
			{
				Error = FString::Printf(TEXT("%s 是数字（%s），给的是%s"), *At, *TypeOf(Prop), *Kind(In->Type));
				return false;
			}
			if (bInteger && FMath::Abs(N - FMath::RoundToDouble(N)) > 1e-9)
			{
				Error = FString::Printf(TEXT("%s 是整数（%s），%s 会被截掉小数：写整数"), *At, *TypeOf(Prop), *JsonText(In));
				return false;
			}
			double Lo = 0;
			double Hi = 0;
			if (IntRange(Prop, Lo, Hi) && (N < Lo || N > Hi))
			{
				Error = FString::Printf(TEXT("%s（%s）放得下 %.0f 到 %.0f，%s 超出范围"), *At, *TypeOf(Prop), Lo, Hi, *JsonText(In));
				return false;
			}
			return true;
		}

		bool CheckBool(const TSharedPtr<FJsonValue>& In, TSharedPtr<FJsonValue>& Out, const FString& At, FString& Error)
		{
			if (In->Type == EJson::Boolean)
			{
				return true;
			}
			double N = 0;
			if (In->Type == EJson::Number && In->TryGetNumber(N))
			{
				Out = MakeShared<FJsonValueBoolean>(N != 0);
				return true;
			}
			if (In->Type == EJson::String)
			{
				// 引擎把认不出的文字一律当 false，这里只认这几种
				const FString S = In->AsString().TrimStartAndEnd().ToLower();
				const bool bTrue = S == TEXT("true") || S == TEXT("1") || S == TEXT("yes") || S == TEXT("on");
				if (bTrue || S == TEXT("false") || S == TEXT("0") || S == TEXT("no") || S == TEXT("off"))
				{
					Out = MakeShared<FJsonValueBoolean>(bTrue);
					return true;
				}
			}
			Error = FString::Printf(TEXT("%s 是布尔值，要写 true 或 false，给的是 %s"), *At, *JsonText(In).Left(80));
			return false;
		}

		/**
		 * 枚举写成数字时查是不是它有的值：引擎照单全收，存进去一个不存在的值，之后显示成空的、按它取数组还会越界。
		 * 名字对不对由转换那步报
		 */
		bool CheckEnum(const UEnum* Enum, const TSharedPtr<FJsonValue>& In, const FString& At, FString& Error)
		{
			FString Text;
			const bool bText = In->Type == EJson::String && In->TryGetString(Text);
			if (Text.Len() > GJsonInMaxName)
			{
				Error = FString::Printf(TEXT("%s 是枚举，值的名字太长了：%s…"), *At, *Text.Left(80));
				return false;
			}
			double N = 0;
			if (!Enum || !(bText ? ParseNumber(Text, true, N) : In->TryGetNumber(N)))
			{
				return true;
			}
			// 每个值都是 2 的幂、有三档以上的是位标记，能合起来写，不查。最后一项是自动加的 _MAX，不算它的值
			bool bFlags = true;
			int64 Top = 0;
			for (int32 i = 0; i < Enum->NumEnums() - 1; ++i)
			{
				const int64 One = Enum->GetValueByIndex(i);
				if (static_cast<double>(One) == N)
				{
					return true;
				}
				bFlags = bFlags && One >= 0 && (One & (One - 1)) == 0;
				Top = FMath::Max(Top, One);
			}
			if (bFlags && Top >= 4 && N >= 0 && N < static_cast<double>(Top) * 2)
			{
				return true;
			}
			TArray<FString> Names;
			for (int32 i = 0; i < Enum->NumEnums() - 1 && i < 30; ++i)
			{
				Names.Add(Enum->GetNameStringByIndex(i));
			}
			Error = FString::Printf(TEXT("%s 是枚举 %s，没有值为 %s 的项，写名字：%s"), *At, *Enum->GetName(), *JsonText(In), *FString::Join(Names, TEXT("、")));
			return false;
		}

		bool Check(FProperty* Prop, const TSharedPtr<FJsonValue>& In, TSharedPtr<FJsonValue>& Out, const FString& At, int32 Depth, FString& Error);

		/** 结构体：字段名不分大小写对上声明的名字；对不上的报错并列出有哪些字段（引擎会直接跳过，看起来像改成功了） */
		bool CheckStruct(const FStructProperty* SP, const TSharedPtr<FJsonObject>& In, TSharedPtr<FJsonValue>& Out, const FString& At, int32 Depth, FString& Error)
		{
			// 这个结构体本来就装任意 JSON
			if (!SP->Struct || SP->Struct->GetName() == TEXT("JsonObjectWrapper"))
			{
				return true;
			}
			TArray<FProperty*> Fields;
			for (TFieldIterator<FProperty> It(SP->Struct); It; ++It)
			{
				Fields.Add(*It);
			}
			if (Fields.Num() == 0 && In->Values.Num() > 0)
			{
				Error = FString::Printf(TEXT("%s（%s）没有开放给反射的字段，写不进 JSON 对象：改用 UE 文本格式的字符串，照 get 回的写法"), *At, *SP->Struct->GetName());
				return false;
			}
			TSharedPtr<FJsonObject> Fixed = MakeShared<FJsonObject>();
			for (const auto& Pair : In->Values)
			{
				const FString Key = UELINK_JSON_KEY(Pair.Key);
				FProperty* Field = nullptr;
				for (FProperty* F : Fields)
				{
					if (F->GetAuthoredName().Equals(Key, ESearchCase::IgnoreCase) || F->GetName().Equals(Key, ESearchCase::IgnoreCase))
					{
						Field = F;
						break;
					}
				}
				if (!Field)
				{
					TArray<FString> Names;
					for (FProperty* F : Fields)
					{
						Names.Add(F->GetAuthoredName());
					}
					if (Names.Num() > 40)
					{
						Names.SetNum(40);
						Names.Add(TEXT("…"));
					}
					Error = FString::Printf(TEXT("%s（%s）没有字段 %s，有：%s"), *At, *SP->Struct->GetName(), *Key, *FString::Join(Names, TEXT("、")));
					return false;
				}
				TSharedPtr<FJsonValue> One;
				if (!Check(Field, Pair.Value, One, At + TEXT(".") + Field->GetAuthoredName(), Depth + 1, Error))
				{
					return false;
				}
				Fixed->SetField(Field->GetAuthoredName(), One);
			}
			Out = MakeShared<FJsonValueObject>(Fixed);
			return true;
		}

		/** 一个数组的每一项都按 Elem 核对 */
		bool CheckItems(FProperty* Elem, const TArray<TSharedPtr<FJsonValue>>& In, TSharedPtr<FJsonValue>& Out, const FString& At, int32 Depth, FString& Error)
		{
			TArray<TSharedPtr<FJsonValue>> Items;
			Items.Reserve(In.Num());
			for (int32 i = 0; i < In.Num(); ++i)
			{
				TSharedPtr<FJsonValue> One;
				if (!Check(Elem, In[i], One, FString::Printf(TEXT("%s[%d]"), *At, i), Depth + 1, Error))
				{
					return false;
				}
				Items.Add(One);
			}
			Out = MakeShared<FJsonValueArray>(Items);
			return true;
		}

		bool CheckMap(const FMapProperty* MP, const TSharedPtr<FJsonObject>& In, TSharedPtr<FJsonValue>& Out, const FString& At, int32 Depth, FString& Error)
		{
			TSharedPtr<FJsonObject> Fixed = MakeShared<FJsonObject>();
			for (const auto& Pair : In->Values)
			{
				const FString Key = UELINK_JSON_KEY(Pair.Key);
				const FString Where = FString::Printf(TEXT("%s[\"%s\"]"), *At, *Key);
				// 键在 JSON 里都是字符串：整数键写成文字时引擎会变成 0
				TSharedPtr<FJsonValue> K;
				TSharedPtr<FJsonValue> V;
				if (!Check(MP->KeyProp, JText(Key), K, Where + TEXT(" 的键"), Depth + 1, Error) || !Check(MP->ValueProp, Pair.Value, V, Where, Depth + 1, Error))
				{
					return false;
				}
				FString Text = Key;
				if (K.IsValid() && K->Type == EJson::String)
				{
					K->TryGetString(Text);
				}
				Fixed->SetField(Text, V);
			}
			Out = MakeShared<FJsonValueObject>(Fixed);
			return true;
		}

		/** 单个值（不管它是不是定长数组的一项）。Out 进来时已经等于 In，需要规整才换掉 */
		bool CheckOne(FProperty* Prop, const TSharedPtr<FJsonValue>& In, TSharedPtr<FJsonValue>& Out, const FString& At, int32 Depth, FString& Error)
		{
			const TSharedPtr<FJsonObject>* AsObj = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* AsArr = nullptr;
			const bool bObj = In->Type == EJson::Object && In->TryGetObject(AsObj) && AsObj && AsObj->IsValid();
			const bool bArr = In->Type == EJson::Array && In->TryGetArray(AsArr) && AsArr;
			if (bObj && Bool(*AsObj, TEXT("_truncated"), false))
			{
				Error = FString::Printf(TEXT("%s 给的是读的时候截断过的摘要，不是完整的值：把 get 的 maxChars 调大读全再写，或者只改里面的字段"), *At);
				return false;
			}
			if (Prop->IsA<FObjectPropertyBase>() || Prop->IsA<FInterfaceProperty>())
			{
				return CheckRef(Prop, In, Out, At, Error);
			}
			// 可选值（TOptional）的 null 就是「没有值」，交给引擎
			if (In->IsNull() && Prop->GetClass()->GetName() != TEXT("OptionalProperty"))
			{
				Error = FString::Printf(TEXT("%s（%s）不能写 null：只有对象引用能用 null 清空"), *At, *TypeOf(Prop));
				return false;
			}
			if (Prop->IsA<FBoolProperty>())
			{
				return CheckBool(In, Out, At, Error);
			}
			const FByteProperty* Byte = CastField<FByteProperty>(Prop);
			if (Prop->IsA<FEnumProperty>() || (Byte && Byte->Enum))
			{
				if (In->Type != EJson::String && In->Type != EJson::Number)
				{
					Error = FString::Printf(TEXT("%s 是枚举（%s），要写值的名字，给的是%s"), *At, *TypeOf(Prop), *Kind(In->Type));
					return false;
				}
				const UEnum* Enum = nullptr;
				if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
				{
					Enum = EnumProp->GetEnum();
				}
				else if (Byte)
				{
					Enum = Byte->Enum;
				}
				return CheckEnum(Enum, In, At, Error);
			}
			if (const FNumericProperty* NP = CastField<FNumericProperty>(Prop))
			{
				return CheckNumber(Prop, NP->IsInteger(), In, Out, At, Error);
			}
			if (Prop->IsA<FStrProperty>() || Prop->IsA<FNameProperty>() || Prop->IsA<FTextProperty>())
			{
				// 引擎把数组、对象写成空字符串还报成功；FText 的对象是各语言的文字，引擎认
				if (bArr || (bObj && !Prop->IsA<FTextProperty>()))
				{
					Error = FString::Printf(TEXT("%s 是文字（%s），给的是%s"), *At, *TypeOf(Prop), *Kind(In->Type));
					return false;
				}
				FString Name;
				if (Prop->IsA<FNameProperty>() && In->TryGetString(Name) && Name.Len() > GJsonInMaxName)
				{
					Error = FString::Printf(TEXT("%s 是 FName，最多 %d 个字，给了 %d 个"), *At, GJsonInMaxName, Name.Len());
					return false;
				}
				return true;
			}
			if (const FStructProperty* SP = CastField<FStructProperty>(Prop))
			{
				if (bObj)
				{
					return CheckStruct(SP, *AsObj, Out, At, Depth, Error);
				}
				if (In->Type != EJson::String)
				{
					Error = FString::Printf(TEXT("%s 是结构体（%s），要写 {字段: 值} 或 UE 文本格式的字符串，给的是%s"), *At, *TypeOf(Prop), *Kind(In->Type));
					return false;
				}
				return true;
			}
			const FArrayProperty* AP = CastField<FArrayProperty>(Prop);
			const FSetProperty* SetP = CastField<FSetProperty>(Prop);
			if (AP || SetP)
			{
				if (bArr)
				{
					return CheckItems(AP ? AP->Inner : SetP->ElementProp, *AsArr, Out, At, Depth, Error);
				}
				if (In->Type != EJson::String)
				{
					Error = FString::Printf(TEXT("%s 是%s（%s），要写 [..]，给的是%s"), *At, AP ? TEXT("数组") : TEXT("集合"), *TypeOf(Prop), *Kind(In->Type));
					return false;
				}
				return true;
			}
			if (const FMapProperty* MP = CastField<FMapProperty>(Prop))
			{
				if (bObj)
				{
					return CheckMap(MP, *AsObj, Out, At, Depth, Error);
				}
				if (In->Type != EJson::String)
				{
					Error = FString::Printf(TEXT("%s 是映射（%s），要写 {键: 值}，给的是%s"), *At, *TypeOf(Prop), *Kind(In->Type));
					return false;
				}
			}
			return true;
		}

		bool Check(FProperty* Prop, const TSharedPtr<FJsonValue>& In, TSharedPtr<FJsonValue>& Out, const FString& At, int32 Depth, FString& Error)
		{
			if (!Prop || !In.IsValid())
			{
				Error = FString::Printf(TEXT("%s 没有给值"), *At);
				return false;
			}
			if (Depth > GJsonInMaxDepth)
			{
				Error = FString::Printf(TEXT("%s 嵌套超过 %d 层"), *At, GJsonInMaxDepth);
				return false;
			}
			Out = In;
			if (Prop->ArrayDim <= 1)
			{
				return CheckOne(Prop, In, Out, At, Depth, Error);
			}
			// C++ 的定长数组（int32 Slots[4]）：引擎只写给到的那几项，单个值只写第一项
			const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
			if (In->Type != EJson::Array || !In->TryGetArray(Arr) || !Arr || Arr->Num() > Prop->ArrayDim)
			{
				Error = FString::Printf(TEXT("%s 是固定 %d 项的数组，要写不超过 %d 项的 [..]"), *At, Prop->ArrayDim, Prop->ArrayDim);
				return false;
			}
			TArray<TSharedPtr<FJsonValue>> Items;
			for (int32 i = 0; i < Arr->Num(); ++i)
			{
				TSharedPtr<FJsonValue> One = (*Arr)[i];
				if (!One.IsValid() || !CheckOne(Prop, (*Arr)[i], One, FString::Printf(TEXT("%s[%d]"), *At, i), Depth, Error))
				{
					return false;
				}
				Items.Add(One);
			}
			Out = MakeShared<FJsonValueArray>(Items);
			return true;
		}

		/**
		 * 字符串除了 UE 文本格式还有没有别的写法：颜色认 #RRGGBB、时间认 ISO 格式、枚举认显示名，这些由引擎的 JSON 转换处理。
		 * 别的结构体和容器没有，再交给它只会把同一段文本重读一遍、读不懂也报成功
		 */
		bool HasOtherTextForm(const FProperty* Prop)
		{
			if (const FStructProperty* SP = CastField<FStructProperty>(Prop))
			{
				const FString Name = SP->Struct ? SP->Struct->GetName() : FString();
				return Name == TEXT("Color") || Name == TEXT("LinearColor") || Name == TEXT("DateTime");
			}
			return !Prop->IsA<FArrayProperty>() && !Prop->IsA<FSetProperty>() && !Prop->IsA<FMapProperty>();
		}

		/**
		 * 整份写数组前先清空：引擎是在旧元素上合并着写的，没写的字段留着旧值——删掉第 2 项再写回去，后面的顶上来却带着它的字段。
		 * 结构体只写给到的字段，所以要往里找；集合和映射引擎自己会清
		 */
		void EmptyWrittenArrays(const FProperty* Prop, void* Value, const TSharedPtr<FJsonValue>& Json, int32 Depth)
		{
			if (!Json.IsValid() || Depth > GJsonInMaxDepth)
			{
				return;
			}
			if (const FArrayProperty* AP = CastField<FArrayProperty>(Prop))
			{
				if (Json->Type == EJson::Array)
				{
					FScriptArrayHelper H(AP, Value);
					H.EmptyValues();
				}
				return;
			}
			const FStructProperty* SP = CastField<FStructProperty>(Prop);
			const TSharedPtr<FJsonObject>* Obj = nullptr;
			if (!SP || Json->Type != EJson::Object || !Json->TryGetObject(Obj) || !Obj || !Obj->IsValid())
			{
				return;
			}
			for (TFieldIterator<FProperty> It(SP->Struct); It; ++It)
			{
				const TSharedPtr<FJsonValue> Field = (*Obj)->TryGetField(It->GetAuthoredName());
				if (!Field.IsValid())
				{
					continue;
				}
				if (It->ArrayDim <= 1)
				{
					EmptyWrittenArrays(*It, It->ContainerPtrToValuePtr<void>(Value), Field, Depth + 1);
					continue;
				}
				const TArray<TSharedPtr<FJsonValue>>* Slots = nullptr;
				if (Field->Type == EJson::Array && Field->TryGetArray(Slots) && Slots)
				{
					for (int32 i = 0; i < Slots->Num() && i < It->ArrayDim; ++i)
					{
						EmptyWrittenArrays(*It, It->ContainerPtrToValuePtr<void>(Value, i), (*Slots)[i], Depth + 1);
					}
				}
			}
		}

		/** 在临时值上转换。Old 是原来的值：文本格式转到一半失败时先放回去，再试 JSON 那条路 */
		bool Convert(FProperty* Prop, void* Temp, const void* Old, const TSharedPtr<FJsonValue>& Json, FString& Error)
		{
			const bool bTextual = Prop->IsA<FStrProperty>() || Prop->IsA<FNameProperty>() || Prop->IsA<FTextProperty>();
			const bool bRef = Prop->IsA<FObjectPropertyBase>() || Prop->IsA<FInterfaceProperty>();
			FImportNote Note;
			bool bOk = false;
			bool bTryJson = true;
			if (Json->Type == EJson::String && !bTextual)
			{
				const FString Text = Json->AsString();
				bOk = Prop->ImportText_Direct(*Text, Temp, nullptr, PPF_None, &Note) != nullptr;
				if (bOk && bRef)
				{
					// 找不到、类型不对的在 CheckRef 里已经拦了
					return true;
				}
				// 结构体文本里有不认识的字段、找不到的资源时，引擎只写一行警告照样算成功，那一项其实没写上
				bOk = bOk && Note.Text.IsEmpty();
				if (!bOk)
				{
					Prop->CopyCompleteValue(Temp, Old);
					bTryJson = HasOtherTextForm(Prop);
				}
			}
			if (bOk)
			{
				return true;
			}
			if (Prop->ArrayDim <= 1)
			{
				EmptyWrittenArrays(Prop, Temp, Json, 0);
			}
			if (bTryJson && FJsonObjectConverter::JsonValueToUProperty(Json, Prop, Temp))
			{
				return true;
			}
			Error = FString::Printf(TEXT("值写不进 %s（类型 %s）：%s%s"), *Prop->GetAuthoredName(), *TypeOf(Prop), *JsonText(Json).Left(500), Note.Text.IsEmpty() ? TEXT("") : *(TEXT("。原因：") + Note.Text.Left(300)));
			return false;
		}
	}

	bool FromJson(FProperty* Prop, void* Value, const TSharedPtr<FJsonValue>& Json, FString& Error)
	{
		if (!Prop || !Value || !Json.IsValid())
		{
			Error = TEXT("没有给值");
			return false;
		}
		TSharedPtr<FJsonValue> Fixed;
		if (!JsonIn::Check(Prop, Json, Fixed, Prop->GetAuthoredName(), 0, Error))
		{
			return false;
		}
		const FTempValue Temp(Prop, Value);
		if (!JsonIn::Convert(Prop, Temp.Get(), Value, Fixed, Error) || !KeepTextIds(Prop, Value, Temp.Get(), Error))
		{
			return false;
		}
		Prop->CopyCompleteValue(Value, Temp.Get());
		return true;
	}
}
