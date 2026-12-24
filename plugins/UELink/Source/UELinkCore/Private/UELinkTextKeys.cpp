// 写文字（FText）时留住本地化的身份（2.29.0）。
// JSON 里只有显示的那句话，引擎照它建出来的文字没有命名空间和 key：本地化收集不到它，以前的翻译也对不上，别的语言一律显示原文；
// 整份写数组、结构体时，连没打算改的那些文字也一起丢。所以 FromJson 转换完再过一遍：和原来一样的换回原来那个，真改了的配好 key。
#include "UELinkPropJson.h"

#include "Internationalization/Text.h"
#include "Internationalization/TextKey.h"
#include "Misc/Guid.h"
#include "Misc/OutputDeviceNull.h"
#include "UObject/Class.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"

namespace AgentPanel
{
	// 不用匿名命名空间：单体编译时和别的文件的同名小函数会撞
	namespace TextKeys
	{
		/** 结构体、容器最多往里看几层：结构体可以装着自己的数组，不设限会一直走 */
		constexpr int32 GTextKeysMaxDepth = 12;

		/** 这种属性里可能有文字：没有的（几万个浮点数的数组）不用逐个走 */
		bool MayHaveText(const FProperty* Prop, int32 Depth)
		{
			if (!Prop || Depth > 4)
			{
				// 太深看不清的按可能有算
				return Prop != nullptr;
			}
			if (const FStructProperty* SP = CastField<FStructProperty>(Prop))
			{
				for (TFieldIterator<FProperty> It(SP->Struct); It; ++It)
				{
					if (MayHaveText(*It, Depth + 1))
					{
						return true;
					}
				}
				return false;
			}
			if (const FArrayProperty* AP = CastField<FArrayProperty>(Prop))
			{
				return MayHaveText(AP->Inner, Depth + 1);
			}
			if (const FMapProperty* MP = CastField<FMapProperty>(Prop))
			{
				return MayHaveText(MP->ValueProp, Depth + 1);
			}
			return Prop->IsA<FTextProperty>();
		}

		/**
		 * 值里的每一段文字：At 是它在值里的位置（.字段、[下标]、{键}），新旧两份按位置对。
		 * 集合按哈希存，原地换掉里面的东西会找不到，不进去；映射只看值
		 */
		void ForEachText(const FProperty* Prop, void* Value, const FString& At, int32 Depth, TFunctionRef<void(const FTextProperty*, FText&, const FString&)> Visit)
		{
			if (!Prop || !Value || Depth > GTextKeysMaxDepth || !MayHaveText(Prop, 0))
			{
				return;
			}
			if (const FTextProperty* TextProp = CastField<FTextProperty>(Prop))
			{
				Visit(TextProp, *static_cast<FText*>(Value), At);
			}
			else if (const FStructProperty* SP = CastField<FStructProperty>(Prop))
			{
				for (TFieldIterator<FProperty> It(SP->Struct); It; ++It)
				{
					for (int32 Slot = 0; Slot < It->ArrayDim; ++Slot)
					{
						ForEachText(*It, It->ContainerPtrToValuePtr<void>(Value, Slot), FString::Printf(TEXT("%s.%s#%d"), *At, *It->GetName(), Slot), Depth + 1, Visit);
					}
				}
			}
			else if (const FArrayProperty* AP = CastField<FArrayProperty>(Prop))
			{
				FScriptArrayHelper H(AP, Value);
				for (int32 i = 0; i < H.Num(); ++i)
				{
					ForEachText(AP->Inner, H.GetRawPtr(i), FString::Printf(TEXT("%s[%d]"), *At, i), Depth + 1, Visit);
				}
			}
			else if (const FMapProperty* MP = CastField<FMapProperty>(Prop))
			{
				FScriptMapHelper H(MP, Value);
				for (int32 i = 0; i < H.GetMaxIndex(); ++i)
				{
					if (H.IsValidIndex(i))
					{
						FString Key;
						MP->KeyProp->ExportTextItem_Direct(Key, H.GetKeyPtr(i), nullptr, nullptr, PPF_None);
						ForEachText(MP->ValueProp, H.GetValuePtr(i), FString::Printf(TEXT("%s{%s}"), *At, *Key), Depth + 1, Visit);
					}
				}
			}
		}

		/** 定长数组的每一项都走到 */
		void ForEachTextIn(const FProperty* Prop, void* Value, TFunctionRef<void(const FTextProperty*, FText&, const FString&)> Visit)
		{
			const int32 Step = Prop->GetSize() / FMath::Max(1, Prop->ArrayDim);
			for (int32 i = 0; i < Prop->ArrayDim; ++i)
			{
				ForEachText(Prop, static_cast<uint8*>(Value) + i * Step, FString::Printf(TEXT("#%d"), i), 0, Visit);
			}
		}

		FString KeyOf(const FText& Text)
		{
			return FTextInspector::GetKey(Text).Get(FString());
		}

		/** 读出来的是当前语言显示的那句，原文可能是另一种语言：写回哪一种都算没改 */
		bool SameWords(const FText& Old, const FString& Words)
		{
			const FString* Source = FTextInspector::GetSourceString(Old);
			return Old.ToString().Equals(Words, ESearchCase::CaseSensitive) || (Source && Source->Equals(Words, ESearchCase::CaseSensitive));
		}

		/** UE 的文字写法：带着命名空间和 key、指向字符串表，或者声明不用翻译 */
		bool IsTextMacro(const FString& Words)
		{
			for (const TCHAR* Head : { TEXT("NSLOCTEXT("), TEXT("LOCTABLE("), TEXT("INVTEXT("), TEXT("LOCGEN_") })
			{
				if (Words.StartsWith(Head, ESearchCase::CaseSensitive))
				{
					return true;
				}
			}
			return false;
		}

		/** 换了内容的文字该用哪个 key。人起的 key 接着用（译文按它找）；自动生成的、写在 C++ 里的换新的：前者复制一行后两行共用，后者改了会和代码里的默认值打架 */
		FText WithKey(const FText& Old, const FString& Words)
		{
#if WITH_EDITOR
			const FString Space = FTextInspector::GetNamespace(Old).Get(FString());
			const FString Key = KeyOf(Old);
			// 资源里的文字，命名空间末尾带着这个包的标记 [XXXX]；没有的是 C++ 里 LOCTEXT 写的
			const bool bOwnedByPackage = Space.EndsWith(TEXT("]")) && Space.Contains(TEXT("["));
			FGuid Auto;
			const bool bAutoKey = Key.IsEmpty() || FGuid::Parse(Key, Auto);
			if (bOwnedByPackage && !bAutoKey)
			{
				return FText::ChangeKey(FTextKey(Space), FTextKey(Key), FText::FromString(Words));
			}
			// 标过「不翻译」的（INVTEXT）换了内容也不翻译
			if (Old.IsCultureInvariant() && !Old.IsEmpty())
			{
				return FText::AsCultureInvariant(Words);
			}
			// 命名空间留空：存盘时引擎自己补上这个包的标记，和在细节面板里打字一样
			return FText::ChangeKey(FTextKey(FString()), FTextKey(FGuid::NewGuid().ToString()), FText::FromString(Words));
#else
			return FText::FromString(Words);
#endif
		}
	}

	bool KeepTextIds(FProperty* Prop, const void* Old, void* New, FString& Error)
	{
		if (!Prop || !Old || !New || !TextKeys::MayHaveText(Prop, 0))
		{
			return true;
		}
		TMap<FString, FText> OldAt;
		TArray<FText> OldAll;
		// 只读不改，走同一个遍历所以去掉 const
		TextKeys::ForEachTextIn(Prop, const_cast<void*>(Old), [&OldAt, &OldAll](const FTextProperty*, FText& Text, const FString& At)
		{
			OldAt.Add(At, Text);
			if (!Text.IsEmpty())
			{
				OldAll.Add(Text);
			}
		});
		bool bOk = true;
		TextKeys::ForEachTextIn(Prop, New, [&OldAt, &OldAll, &bOk, &Error, Prop](const FTextProperty* TextProp, FText& Text, const FString& At)
		{
			// 没写到的字段是从原值拷来的，key 还在；空文字不用翻译
			if (!bOk || Text.IsEmpty() || Text.IsFromStringTable() || !TextKeys::KeyOf(Text).IsEmpty())
			{
				return;
			}
			const FString Words = Text.ToString();
			const FText* Before = OldAt.Find(At);
			if (Before && TextKeys::SameWords(*Before, Words))
			{
				Text = *Before;
				return;
			}
			// 数组里插了、删了一项，后面的位置都挪了：别处有一模一样的就用它
			for (const FText& One : OldAll)
			{
				if (TextKeys::SameWords(One, Words))
				{
					Text = One;
					return;
				}
			}
			if (TextKeys::IsTextMacro(Words))
			{
				FText Read;
				FOutputDeviceNull Quiet;
				// 括号、引号写错时引擎把整段当普通文字，照样算读成功：读出来还是原样就是没读懂
				if (TextProp->ImportText_Direct(*Words, &Read, nullptr, PPF_None, &Quiet) == nullptr || Read.ToString().Equals(Words, ESearchCase::CaseSensitive))
				{
					bOk = false;
					Error = FString::Printf(TEXT("%s 的文字写法读不懂：%s。要写成 NSLOCTEXT(\"命名空间\", \"key\", \"文字\")、LOCTABLE(\"字符串表路径\", \"key\") 或 INVTEXT(\"不翻译的文字\")"), *Prop->GetAuthoredName(), *Words.Left(200));
					return;
				}
				Text = Read;
				return;
			}
			if (Before && Before->IsFromStringTable())
			{
				bOk = false;
				Error = FString::Printf(TEXT("%s 里「%s」这段文字来自字符串表，直接写会断开和表的关系、丢掉所有翻译，没有改：去改字符串表里的那一条；确实要换成独立的文字就写 INVTEXT(\"…\") 或 NSLOCTEXT(\"命名空间\", \"key\", \"…\")"), *Prop->GetAuthoredName(), *Before->ToString().Left(60));
				return;
			}
			Text = TextKeys::WithKey(Before ? *Before : FText::GetEmpty(), Words);
		});
		return bOk;
	}
}
