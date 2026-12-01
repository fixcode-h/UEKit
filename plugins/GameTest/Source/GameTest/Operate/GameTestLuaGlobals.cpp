// Copyright Epic Games, Inc. All Rights Reserved.

#include "Operate/GameTestLuaGlobals.h"

#include "Core/Script/GameTestDiag.h"
#include "GameTestCompat.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace GameTestLuaGlobalsLocal
{
	bool IsNameStart(TCHAR C)
	{
		return FChar::IsAlpha(C) || C == TEXT('_');
	}

	bool IsNameChar(TCHAR C)
	{
		return FChar::IsAlnum(C) || C == TEXT('_');
	}

	/** 长括号 `[[` / `[==[` 的等号个数；不是长括号返回 -1。 */
	int32 LongBracketLevel(const FString& InText, int32 InAt)
	{
		if (InAt >= InText.Len() || InText[InAt] != TEXT('['))
		{
			return -1;
		}
		int32 Level = 0;
		int32 At = InAt + 1;
		while (At < InText.Len() && InText[At] == TEXT('='))
		{
			++Level;
			++At;
		}
		return At < InText.Len() && InText[At] == TEXT('[') ? Level : -1;
	}

	/** 跳过长括号内容，返回结束后的位置（找不到收尾时到文末）。 */
	int32 SkipLong(const FString& InText, int32 InAt, int32 InLevel, FString& OutBlank)
	{
		const FString Close = TEXT("]") + FString::ChrN(InLevel, TEXT('=')) + TEXT("]");
		const int32 End = InText.Find(Close, ESearchCase::CaseSensitive, ESearchDir::FromStart, InAt + InLevel + 2);
		const int32 Stop = End == INDEX_NONE ? InText.Len() : End + Close.Len();
		for (int32 At = InAt; At < Stop; ++At)
		{
			OutBlank.AppendChar(InText[At] == TEXT('\n') ? TEXT('\n') : TEXT(' '));
		}
		return Stop;
	}

	/**
	 * 注释换成空格、字符串内容换成 `s`（保留引号，`X["k"] =` 还认得出键），换行原样保留，之后按行号报。
	 * 字符串内容记在 OutStrings 里（按开头位置），取键名用。
	 */
	FString Blank(const FString& InCode, TMap<int32, FString>& OutStrings)
	{
		FString Out;
		Out.Reserve(InCode.Len());
		int32 At = 0;
		while (At < InCode.Len())
		{
			const TCHAR C = InCode[At];
			if (C == TEXT('-') && At + 1 < InCode.Len() && InCode[At + 1] == TEXT('-'))
			{
				const int32 Level = LongBracketLevel(InCode, At + 2);
				if (Level >= 0)
				{
					Out += TEXT("  ");
					At = SkipLong(InCode, At + 2, Level, Out);
					continue;
				}
				while (At < InCode.Len() && InCode[At] != TEXT('\n'))
				{
					Out.AppendChar(TEXT(' '));
					++At;
				}
				continue;
			}
			if (C == TEXT('"') || C == TEXT('\''))
			{
				const int32 Start = At;
				FString Content;
				Out.AppendChar(C);
				++At;
				while (At < InCode.Len() && InCode[At] != C && InCode[At] != TEXT('\n'))
				{
					if (InCode[At] == TEXT('\\') && At + 1 < InCode.Len())
					{
						Content.AppendChar(InCode[At + 1]);
						Out += TEXT("ss");
						At += 2;
						continue;
					}
					Content.AppendChar(InCode[At]);
					Out.AppendChar(TEXT('s'));
					++At;
				}
				if (At < InCode.Len() && InCode[At] == C)
				{
					Out.AppendChar(C);
					++At;
				}
				OutStrings.Add(Start, Content);
				continue;
			}
			const int32 Level = LongBracketLevel(InCode, At);
			if (Level >= 0)
			{
				At = SkipLong(InCode, At, Level, Out);
				continue;
			}
			Out.AppendChar(C);
			++At;
		}
		return Out;
	}

	int32 SkipSpaces(const FString& InText, int32 InAt)
	{
		while (InAt < InText.Len() && (InText[InAt] == TEXT(' ') || InText[InAt] == TEXT('\t') || InText[InAt] == TEXT('\r')))
		{
			++InAt;
		}
		return InAt;
	}

	FString ReadIdent(const FString& InText, int32& InOutAt)
	{
		const int32 Start = InOutAt;
		while (InOutAt < InText.Len() && IsNameChar(InText[InOutAt]))
		{
			++InOutAt;
		}
		return InText.Mid(Start, InOutAt - Start);
	}

	/** 前一个非空白字符（跨行）。 */
	TCHAR PrevChar(const FString& InText, int32 InAt)
	{
		for (int32 At = InAt - 1; At >= 0; --At)
		{
			if (!FChar::IsWhitespace(InText[At]))
			{
				return InText[At];
			}
		}
		return 0;
	}

	/** 前一个词（`local x.y` 不合法，但 `local x` 要排除的是声明本身）。 */
	FString PrevWord(const FString& InText, int32 InAt)
	{
		int32 End = InAt;
		while (End > 0 && FChar::IsWhitespace(InText[End - 1]))
		{
			--End;
		}
		int32 Start = End;
		while (Start > 0 && IsNameChar(InText[Start - 1]))
		{
			--Start;
		}
		return InText.Mid(Start, End - Start);
	}

	/** 局部名字：local 声明、函数参数、for 变量。不分作用域：同名的局部和全局按局部算（宁可漏报，不误报）。 */
	TSet<FString> CollectLocals(const FString& InText)
	{
		TSet<FString> Locals;
		auto ReadList = [&InText, &Locals](int32 InAt)
		{
			int32 At = InAt;
			while (At < InText.Len())
			{
				At = SkipSpaces(InText, At);
				if (At < InText.Len() && IsNameStart(InText[At]))
				{
					const FString Name = ReadIdent(InText, At);
					if (Name == TEXT("function") || Name == TEXT("in"))
					{
						return;
					}
					Locals.Add(Name);
					At = SkipSpaces(InText, At);
					// local x <const> 这类属性
					if (At < InText.Len() && InText[At] == TEXT('<'))
					{
						const int32 Close = InText.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, At);
						At = Close == INDEX_NONE ? InText.Len() : Close + 1;
						At = SkipSpaces(InText, At);
					}
					if (At < InText.Len() && InText[At] == TEXT(','))
					{
						++At;
						continue;
					}
				}
				return;
			}
		};
		for (int32 At = 0; At < InText.Len();)
		{
			if (!IsNameStart(InText[At]) || (At > 0 && IsNameChar(InText[At - 1])))
			{
				++At;
				continue;
			}
			const FString Word = ReadIdent(InText, At);
			if (Word == TEXT("local"))
			{
				int32 Next = SkipSpaces(InText, At);
				int32 Peek = Next;
				if (ReadIdent(InText, Peek) == TEXT("function"))
				{
					Peek = SkipSpaces(InText, Peek);
					Locals.Add(ReadIdent(InText, Peek));
					continue;
				}
				ReadList(Next);
			}
			else if (Word == TEXT("for"))
			{
				ReadList(At);
			}
			else if (Word == TEXT("function"))
			{
				const int32 Open = InText.Find(TEXT("("), ESearchCase::CaseSensitive, ESearchDir::FromStart, At);
				if (Open != INDEX_NONE)
				{
					ReadList(Open + 1);
				}
			}
		}
		return Locals;
	}

	int32 LineOf(const FString& InText, int32 InAt)
	{
		int32 Line = 1;
		for (int32 At = 0; At < InAt && At < InText.Len(); ++At)
		{
			if (InText[At] == TEXT('\n'))
			{
				++Line;
			}
		}
		return Line;
	}
}

FString GameTestLuaGlobals::CodeOf(const FJsonObject& InParams)
{
	FString Code;
	if (InParams.TryGetStringField(TEXT("code"), Code))
	{
		return Code;
	}
	// 一行一个元素的写法（方便按行改）：拼回多行
	const TArray<TSharedPtr<FJsonValue>>* Lines = nullptr;
	if (InParams.TryGetArrayField(TEXT("code"), Lines) && Lines != nullptr)
	{
		TArray<FString> Parts;
		for (const TSharedPtr<FJsonValue>& Line : *Lines)
		{
			FString Text;
			Parts.Add(Line.IsValid() && Line->TryGetString(Text) ? Text : FString());
		}
		return FString::Join(Parts, TEXT("\n"));
	}
	return FString();
}

TArray<FGameTestLuaGlobalWrite> GameTestLuaGlobals::Scan(const FString& InCode, const TArray<FString>& InLocals)
{
	using namespace GameTestLuaGlobalsLocal;
	TArray<FGameTestLuaGlobalWrite> Out;
	TMap<int32, FString> Strings;
	const FString Text = Blank(InCode, Strings);
	TSet<FString> Locals = CollectLocals(Text);
	Locals.Append(InLocals);
	// 外壳放进环境表的名字：写它们的字段不碰游戏
	for (const TCHAR* Own : { TEXT("self"), TEXT("gt"), TEXT("fn"), TEXT("_ENV") })
	{
		Locals.Add(Own);
	}
	TSet<FString> Seen;
	for (int32 At = 0; At < Text.Len();)
	{
		if (!IsNameStart(Text[At]) || (At > 0 && IsNameChar(Text[At - 1])))
		{
			++At;
			continue;
		}
		const int32 Start = At;
		const TCHAR Before = PrevChar(Text, Start);
		const FString Root = ReadIdent(Text, At);
		// 别人的字段（a.b 里的 b）、方法名、局部声明都不是根；`function A.B.C()` 等于 `A.B.C = function`，照样算
		const FString Word = PrevWord(Text, Start);
		const bool bFuncDecl = Word == TEXT("function");
		if (Before == TEXT('.') || Before == TEXT(':') || Word == TEXT("local") || Locals.Contains(Root))
		{
			continue;
		}
		TArray<FString> Segments = { Root };
		bool bLiteralKeys = true;
		int32 Cursor = At;
		while (true)
		{
			const int32 Next = SkipSpaces(Text, Cursor);
			if (Next < Text.Len() && Text[Next] == TEXT('.') && Next + 1 < Text.Len() && Text[Next + 1] != TEXT('.'))
			{
				int32 NameAt = SkipSpaces(Text, Next + 1);
				const FString Name = ReadIdent(Text, NameAt);
				if (Name.IsEmpty())
				{
					break;
				}
				Segments.Add(Name);
				Cursor = NameAt;
				continue;
			}
			if (Next < Text.Len() && Text[Next] == TEXT('['))
			{
				const int32 Close = Text.Find(TEXT("]"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Next);
				if (Close == INDEX_NONE)
				{
					break;
				}
				const int32 KeyAt = SkipSpaces(Text, Next + 1);
				if (const FString* Key = Strings.Find(KeyAt))
				{
					Segments.Add(*Key);
				}
				else
				{
					Segments.Add(TEXT("[…]"));
					bLiteralKeys = false;
				}
				Cursor = Close + 1;
				continue;
			}
			break;
		}
		const int32 Eq = SkipSpaces(Text, Cursor);
		if (bFuncDecl && Eq < Text.Len() && Text[Eq] == TEXT(':'))
		{
			// function A.B:Method()：写的是 A.B.Method
			int32 NameAt = SkipSpaces(Text, Eq + 1);
			const FString Method = ReadIdent(Text, NameAt);
			if (!Method.IsEmpty())
			{
				Segments.Add(Method);
			}
		}
		const bool bAssign = Segments.Num() >= 2
			&& (bFuncDecl || (Eq < Text.Len() && Text[Eq] == TEXT('=') && !(Eq + 1 < Text.Len() && Text[Eq + 1] == TEXT('='))));
		At = FMath::Max(At, Cursor);
		if (!bAssign)
		{
			continue;
		}
		FGameTestLuaGlobalWrite Write;
		Write.Path = FString::Join(Segments, TEXT("."));
		if (Seen.Contains(Write.Path))
		{
			continue;
		}
		Seen.Add(Write.Path);
		Write.Line = LineOf(Text, Start);
		// 中间有算出来的键（X[i].y = …）时运行时比不了那张表：只比到根
		Write.Table = bLiteralKeys ? TArray<FString>(Segments.GetData(), Segments.Num() - 1) : TArray<FString>({ Root });
		Out.Add(MoveTemp(Write));
	}
	return Out;
}

void GameTestLuaGlobals::Validate(const FJsonObject& InParams, FGameTestDiagSink& InSink)
{
	TArray<FString> ArgNames;
	const TSharedPtr<FJsonObject>* Args = nullptr;
	if (InParams.TryGetObjectField(TEXT("args"), Args) && Args != nullptr && Args->IsValid())
	{
		for (const auto& Pair : (*Args)->Values)
		{
			ArgNames.Add(GAMETEST_JSON_KEY(Pair.Key));
		}
	}
	FGameTestDiagSink::FScope Scope(InSink, TEXT("code"));
	for (const FGameTestLuaGlobalWrite& Write : Scan(CodeOf(InParams), ArgNames))
	{
		InSink.Warning(TEXT("lua_global_write"), FString::Printf(
			TEXT("第 %d 行改了游戏的全局表 %s：节点代码在沙箱里跑，但给已有全局表的字段赋值会改到游戏本身，测试会污染游戏状态。")
			TEXT("取对象用 {\"lua\": \"@luaG.路径:GetX()\"} 或 obj.find，调接口用 obj.call；要复用的代码放面板函数库（luafn）。确实要改（调试开关）就留着，运行时会记进报告 globalsTouched"),
			Write.Line, *Write.Path));
	}
}
