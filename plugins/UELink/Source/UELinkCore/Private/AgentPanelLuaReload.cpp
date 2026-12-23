// 兜底重载的配对和替换（2.27；2.28 起新表也换回旧表、一批模块只走一遍堆）。以前只把新函数拷回模块表，项目的类框架把方法拷进子类表、
// 实例表，或者回调表、local 缓存里存着旧函数时，重载回包说成功、游戏照样跑旧代码（2026-12-05 用户报 reload 不生效：
// 实例方法 debug.getinfo 还是旧的行号）。现在按函数、表的身份在整个 Lua 堆里替换，不依赖项目的类框架长什么样。
// 项目有自己的热重载方式时，面板「Lua 编译」设置里挂一个重载用的项目工具，就不走这里。
#include "AgentPanelLuaReload.h"

#if AGENT_PANEL_WITH_LUA

#include "AgentPanelLuaShared.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "lua.hpp"

namespace AgentPanelLuaImpl
{
	namespace
	{
		int ReloadDumpWriter(lua_State* L, const void* P, size_t Size, void* Ud)
		{
			TArray<uint8>* Out = static_cast<TArray<uint8>*>(Ud);
			if (Out != nullptr && P != nullptr && Size > 0)
			{
				Out->Append(static_cast<const uint8*>(P), static_cast<int32>(Size));
			}
			return 0;
		}

		/** 函数的字节码（去掉调试信息；函数头里的起止行还在）；C 函数或导不出时为空 */
		TArray<uint8> ReloadDump(lua_State* L, int Idx)
		{
			TArray<uint8> Out;
			if (lua_iscfunction(L, Idx))
			{
				return Out;
			}
			lua_pushvalue(L, Idx);
			lua_dump(L, ReloadDumpWriter, &Out, 1);
			lua_pop(L, 1);
			return Out;
		}

		/** 两个 Lua 函数不一样（比去掉调试信息的字节码：函数体或起止行变了都算；一模一样说明加载的还是旧代码） */
		bool ReloadCodeDiffers(lua_State* L, int A, int B)
		{
			const TArray<uint8> DA = ReloadDump(L, A);
			const TArray<uint8> DB = ReloadDump(L, B);
			return DA.Num() == 0 || DB.Num() == 0 || DA != DB;
		}

		/** 函数的来源（chunkname 去掉开头的 @） */
		FString ReloadFnSource(lua_State* L, int Idx)
		{
			lua_Debug Ar;
			lua_pushvalue(L, Idx);
			if (!lua_getinfo(L, ">S", &Ar) || !Ar.source)
			{
				return FString();
			}
			// UTF8_TO_TCHAR 是宏、会把实参直接套进强转，先算好指针再传，不把条件表达式塞进去
			const ANSICHAR* Src = (Ar.source[0] == '@' || Ar.source[0] == '=') ? Ar.source + 1 : Ar.source;
			return UTF8_TO_TCHAR(Src);
		}

		bool ReloadIsLuaFn(lua_State* L, int Idx)
		{
			return lua_isfunction(L, Idx) && !lua_iscfunction(L, Idx);
		}

		/** 两个都是 Lua 函数，而且写在同一个文件里 */
		bool ReloadSameSource(lua_State* L, int A, int B)
		{
			if (!ReloadIsLuaFn(L, A) || !ReloadIsLuaFn(L, B))
			{
				return false;
			}
			lua_Debug DA;
			lua_Debug DB;
			lua_pushvalue(L, A);
			const bool bA = lua_getinfo(L, ">S", &DA) != 0 && DA.source != nullptr;
			lua_pushvalue(L, B);
			const bool bB = lua_getinfo(L, ">S", &DB) != 0 && DB.source != nullptr;
			return bA && bB && FCStringAnsi::Strcmp(DA.source, DB.source) == 0;
		}

		/**
		 * 旧表是不是新表的上一版：有同一个键两边都是同一个文件里的 Lua 函数（或者 __index 指的表是）。
		 * 元表和继承来的表用它认：运行中字段可能换成了别的类的对象，把新元表并进别的类的元表会把那个类改坏。
		 */
		bool ReloadSameOrigin(lua_State* L, int Old, int New, int32 Depth)
		{
			if (!lua_istable(L, Old) || !lua_istable(L, New) || !lua_checkstack(L, 8))
			{
				return false;
			}
			bool bSame = false;
			int32 Looked = 0;
			lua_pushnil(L);
			while (!bSame && lua_next(L, New))
			{
				const int V = lua_gettop(L);
				const int K = V - 1;
				lua_pushvalue(L, K);
				lua_rawget(L, Old);
				const int O = lua_gettop(L);
				bSame = ReloadSameSource(L, O, V) || (Depth > 0 && lua_istable(L, V) && !lua_rawequal(L, O, V) && ReloadSameOrigin(L, O, V, Depth - 1));
				lua_settop(L, K);
				if (++Looked >= 200)
				{
					break;
				}
			}
			return bSame;
		}

		/**
		 * 旧模块自己的函数写在哪个来源里：新函数的来源 → 旧函数该有的来源。同一个来源里有一对新旧相同就是没变（运行中换上去的回调来源不同，不算数）；
		 * 都不同（以前是 require 的、这次按文件加载，来源会变）取最多的那个。
		 */
		TMap<FString, FString> ReloadHomes(lua_State* L, int Old, int New, const TSet<const void*>& Born)
		{
			TMap<FString, FString> Homes;
			TMap<FString, TMap<FString, int32>> Counts;
			lua_pushnil(L);
			while (lua_next(L, New))
			{
				const int V = lua_gettop(L);
				const int K = V - 1;
				lua_pushvalue(L, K);
				lua_rawget(L, Old);
				const int O = lua_gettop(L);
				if (ReloadIsLuaFn(L, O) && ReloadIsLuaFn(L, V) && (Born.Num() == 0 || Born.Contains(lua_topointer(L, V))))
				{
					++Counts.FindOrAdd(ReloadFnSource(L, V)).FindOrAdd(ReloadFnSource(L, O));
				}
				lua_settop(L, K);
			}
			for (const TPair<FString, TMap<FString, int32>>& Pair : Counts)
			{
				FString& Home = Homes.Add(Pair.Key, Pair.Key);
				if (Pair.Value.Contains(Pair.Key))
				{
					continue;
				}
				int32 Most = 0;
				for (const TPair<FString, int32>& One : Pair.Value)
				{
					if (One.Value > Most)
					{
						Most = One.Value;
						Home = One.Key;
					}
				}
			}
			return Homes;
		}

		/**
		 * 旧函数是不是这个模块自己的，是才能在整个堆里换成新函数。同一个键上的旧函数也可能是别人的：运行中换上去的回调（M.OnDone = UI.OnDone）、
		 * 别的模块的函数起的别名（M.Log = Util.Info 改成 Util.Debug）——那种只改这张表的字段，在堆里换会把别的模块自己的函数换掉。
		 * bGuess：看不出来时当不当成自己的；元表里的常是类库共用的元方法，不猜。
		 */
		bool ReloadOwnFn(lua_State* L, int Old, int New, const TSet<const void*>& Born, const TMap<FString, FString>& Homes, bool bGuess)
		{
			if (!ReloadIsLuaFn(L, Old))
			{
				return false;
			}
			const FString OldSource = ReloadFnSource(L, Old);
			if (Born.Num() > 0 && !Born.Contains(lua_topointer(L, New)))
			{
				// 新的是别处早就有的函数（别名）：旧的是模块自己写的才换
				for (const TPair<FString, FString>& Pair : Homes)
				{
					if (Pair.Value == OldSource)
					{
						return true;
					}
				}
				return false;
			}
			const FString NewSource = ReloadFnSource(L, New);
			const FString* Home = Homes.Find(NewSource);
			return Home != nullptr ? *Home == OldSource : (bGuess || OldSource == NewSource);
		}

		/** 元表的 __index 是 C 函数：UE 类的元表（UnLua 绑定时装上去的），不碰 */
		bool ReloadNativeMeta(lua_State* L, int Meta)
		{
			lua_pushstring(L, "__index");
			lua_rawget(L, Meta);
			const bool bNative = lua_iscfunction(L, -1) != 0;
			lua_pop(L, 1);
			return bNative;
		}

		/** File 是相对项目目录或绝对路径；读不到返回 false。.lua 源码和 luac 字节码都认（luaL_loadbufferx 模式 "bt"），跳过 UTF-8 BOM */
		bool ReloadLoadFile(lua_State* L, const FString& File, FString& Error)
		{
			const FString Full = FPaths::IsRelative(File) ? FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / File) : File;
			TArray<uint8> Bytes;
			if (!FFileHelper::LoadFileToArray(Bytes, *Full))
			{
				Error = FString::Printf(TEXT("读不到要加载的文件 %s：检查重载工具输出的路径"), *Full);
				return false;
			}
			const int32 Skip = Bytes.Num() >= 3 && Bytes[0] == 0xEF && Bytes[1] == 0xBB && Bytes[2] == 0xBF ? 3 : 0;
			FTCHARToUTF8 Chunk(*(TEXT("@") + Full));
			if (luaL_loadbufferx(L, reinterpret_cast<const char*>(Bytes.GetData()) + Skip, Bytes.Num() - Skip, Chunk.Get(), "bt") != LUA_OK)
			{
				// luac 版本或编译选项和游戏里的 Lua 不一致、加了密的 luac 都会在这里报
				Error = TEXT("加载不了 ") + Full + TEXT("：") + PopError(L) + TEXT("（luac 要和游戏里的 Lua 版本、编译选项一致，加密的要工具先解出来）");
				return false;
			}
			return true;
		}

		/**
		 * 执行模块期间新建了哪些表和函数：在 Lua 的分配器外面包一层记下来。新建对象时分配器收到的 osize 就是对象的类型（Lua 5.2 起的约定）。
		 * 只有新建的表才能换回旧表；看不出来的（分配器不给类型的改版 Lua）记不到，那时只认模块表本身。
		 */
		struct FReloadBirths
		{
			lua_Alloc Prev = nullptr;
			void* PrevUd = nullptr;
			bool bOn = true;
			TSet<const void*> Born;

			static void* Alloc(void* Ud, void* Ptr, size_t OldSize, size_t NewSize)
			{
				FReloadBirths* Self = static_cast<FReloadBirths*>(Ud);
				void* Out = Self->Prev(Self->PrevUd, Ptr, OldSize, NewSize);
				if (Self->bOn && Ptr == nullptr && Out != nullptr && (OldSize == static_cast<size_t>(LUA_TTABLE) || OldSize == static_cast<size_t>(LUA_TFUNCTION)))
				{
					Self->Born.Add(Out);
				}
				return Out;
			}
		};
	}

	FLuaReloadBatch::FLuaReloadBatch(lua_State* InState)
	{
		if (InState == nullptr || !lua_checkstack(InState, 64))
		{
			return;
		}
		State = InState;
		Base = lua_gettop(State);
		lua_newtable(State);
		Marks = lua_gettop(State);
		lua_newtable(State);
		Queue = lua_gettop(State);
		lua_newtable(State);
		Keys = lua_gettop(State);
		lua_newtable(State);
		Roots = lua_gettop(State);
		// 堆比找实例时走得更全（要换掉所有引用），上限放宽到设置的 5 倍，最多 200 万
		MaxNodes = FMath::Clamp(LuaConfig().MaxVisit * 5, 200000, 2000000);
	}

	FLuaReloadBatch::~FLuaReloadBatch()
	{
		if (State != nullptr)
		{
			lua_settop(State, Base);
		}
	}

	int32 FLuaReloadBatch::Load(const FString& InName, const FString& InFile, FString& OutError)
	{
		if (State == nullptr || !lua_checkstack(State, 40))
		{
			OutError = TEXT("Lua 栈不够用了：游戏里的 Lua 可能正卡在很深的递归里，停一下游戏再重载");
			return INDEX_NONE;
		}
		FTop Guard(State);
		lua_pushcfunction(State, TracebackFn);
		const int Msgh = lua_gettop(State);
		lua_getfield(State, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
		const int Loaded = lua_gettop(State);
		CollectFixed(Loaded);
		FTCHARToUTF8 ModName(*InName);
		lua_getfield(State, Loaded, ModName.Get());
		const int Old = lua_gettop(State);
		if (InFile.IsEmpty())
		{
			lua_getglobal(State, "require");
		}
		else if (!ReloadLoadFile(State, InFile, OutError))
		{
			return INDEX_NONE;
		}
		lua_pushlstring(State, ModName.Get(), ModName.Length());
		lua_pushnil(State);
		lua_setfield(State, Loaded, ModName.Get());

		TUniquePtr<FReloadBirths> Births = MakeUnique<FReloadBirths>();
		FReloadBirths* Watch = Births.Get();
		Watch->Prev = lua_getallocf(State, &Watch->PrevUd);
		lua_setallocf(State, &FReloadBirths::Alloc, Watch);
		lua_Hook OldHook = lua_gethook(State);
		const int OldMask = lua_gethookmask(State);
		const int OldCount = lua_gethookcount(State);
		GDeadline = FPlatformTime::Seconds() + 10.0;
		lua_sethook(State, TimeoutHook, LUA_MASKCOUNT, 10000);
		const int Status = lua_pcall(State, 1, 1, Msgh);
		RestoreHookAfterTimeout(State, OldHook, OldMask, OldCount);
		Watch->bOn = false;
		void* CurrentUd = nullptr;
		if (lua_getallocf(State, &CurrentUd) == &FReloadBirths::Alloc && CurrentUd == Watch)
		{
			lua_setallocf(State, Watch->Prev, Watch->PrevUd);
		}
		else
		{
			// 脚本执行期间别人（内存分析工具）又在外面包了一层：它还会调到我们这一层，留着只管转发，不能删
			Watch = Births.Release();
		}

		if (Status != LUA_OK)
		{
			OutError = PopError(State);
			// 重载失败：旧模块放回去，游戏照旧跑旧代码
			lua_pushvalue(State, Old);
			lua_setfield(State, Loaded, ModName.Get());
			return INDEX_NONE;
		}
		if (!InFile.IsEmpty())
		{
			// 照 require 的约定：文件返回了值就是模块；没返回时看它自己有没有写 package.loaded，都没有记成 true
			if (lua_isnil(State, -1))
			{
				lua_pop(State, 1);
				lua_getfield(State, Loaded, ModName.Get());
				if (lua_isnil(State, -1))
				{
					lua_pop(State, 1);
					lua_pushboolean(State, 1);
				}
			}
			lua_pushvalue(State, -1);
			lua_setfield(State, Loaded, ModName.Get());
		}

		const int New = lua_gettop(State);
		const int32 Index = Patches.AddDefaulted();
		if (lua_istable(State, Old) && lua_istable(State, New) && !lua_rawequal(State, Old, New))
		{
			PairModule(Old, New, Watch->Born, Index);
			lua_pushvalue(State, Old);
			lua_setfield(State, Loaded, ModName.Get());
			lua_pushvalue(State, Old);
			lua_rawseti(State, Roots, ++RootCount);
		}
		else if (ReloadIsLuaFn(State, New))
		{
			// 模块返回的是函数：存着旧函数的地方都换成新函数
			Patches[Index].Source = ReloadFnSource(State, New);
			PairFunction(Old, New, true, Index);
		}
		return Index;
	}

	/** 别的模块的表、按名字登记的元表：它们有自己的主人，不能当成「这个模块里某张表的上一版」去并 */
	void FLuaReloadBatch::CollectFixed(int InLoaded)
	{
		if (bFixedReady)
		{
			return;
		}
		bFixedReady = true;
		lua_pushvalue(State, LUA_REGISTRYINDEX);
		const int Registry = lua_gettop(State);
		for (const int From : { InLoaded, Registry })
		{
			if (!lua_istable(State, From))
			{
				continue;
			}
			lua_pushnil(State);
			while (lua_next(State, From))
			{
				if (lua_type(State, -2) == LUA_TSTRING && lua_istable(State, -1))
				{
					Fixed.Add(lua_topointer(State, -1));
				}
				lua_pop(State, 1);
			}
		}
		lua_pop(State, 1);
	}

	/** 从模块表开始逐对并：新函数进旧表，新表登记「换回旧表」；排队做，套多深都行、互相引用也不会绕圈 */
	void FLuaReloadBatch::PairModule(int InOld, int InNew, const TSet<const void*>& InBorn, int32 InIndex)
	{
		FPairing Pairing;
		Pairing.Born = &InBorn;
		Pairing.Index = InIndex;
		Pairing.Homes = ReloadHomes(State, InOld, InNew, InBorn);
		lua_newtable(State);
		Pairing.Pairs = lua_gettop(State);
		// 模块返回的可能是一张早就有的表（类库按名字登记的）：函数照样拷回去，但不能把那张表全堆换掉
		const void* NewPtr = lua_topointer(State, InNew);
		AddPair(InOld, InNew, EPair::Fields, InBorn.Num() > 0 ? InBorn.Contains(NewPtr) : !Fixed.Contains(NewPtr), Pairing);
		for (int32 I = 0; I < Pairing.Kinds.Num(); ++I)
		{
			const EPair Kind = Pairing.Kinds[I];
			lua_rawgeti(State, Pairing.Pairs, I * 2 + 1);
			const int Old = lua_gettop(State);
			lua_rawgeti(State, Pairing.Pairs, I * 2 + 2);
			const int New = lua_gettop(State);
			MergeFields(Old, New, Kind, Pairing);
			if (Kind == EPair::Fields)
			{
				MergeMeta(Old, New, I == 0, Pairing);
			}
			lua_settop(State, Old - 1);
		}
		RebindNew(Pairing);
		lua_settop(State, Pairing.Pairs - 1);
	}

	/** 记一对；bInSwap：新表也登记进对照表，凡是指向它的地方都换成旧表 */
	void FLuaReloadBatch::AddPair(int InOld, int InNew, EPair InKind, bool bInSwap, FPairing& InOut)
	{
		const int32 At = InOut.Kinds.Num() * 2;
		lua_pushvalue(State, InOld);
		lua_rawseti(State, InOut.Pairs, At + 1);
		lua_pushvalue(State, InNew);
		lua_rawseti(State, InOut.Pairs, At + 2);
		InOut.Kinds.Add(InKind);
		if (bInSwap)
		{
			lua_pushvalue(State, InNew);
			lua_pushvalue(State, InOld);
			lua_rawset(State, Marks);
			Owners.Add(lua_topointer(State, InNew), InOut.Index);
			++Patches[InOut.Index].Tables;
		}
	}

	/** 两边都是表而且能配：配上（或者早就是这一对）返回 true */
	bool FLuaReloadBatch::TryPair(int InOld, int InNew, EPair InKind, FPairing& InOut)
	{
		if (!lua_istable(State, InOld) || !lua_istable(State, InNew))
		{
			return false;
		}
		lua_pushvalue(State, InNew);
		lua_rawget(State, Marks);
		const bool bPaired = lua_istable(State, -1);
		const bool bSamePair = bPaired && lua_rawequal(State, -1, InOld);
		lua_pop(State, 1);
		if (bPaired)
		{
			return bSamePair;
		}
		const bool bNewborn = InOut.Born->Contains(lua_topointer(State, InNew));
		const bool bUnknown = InOut.Born->Num() == 0;
		if (InOut.Kinds.Num() >= MaxNodes || (!bNewborn && !bUnknown))
		{
			return false;
		}
		// 旧的那张有自己的主人（别的模块的表、登记了名字的元表），或者记不到哪些是新建的：里面有同一个文件的函数才认是上一版
		if ((bUnknown || Fixed.Contains(lua_topointer(State, InOld))) && !ReloadSameOrigin(State, InOld, InNew, 0))
		{
			return false;
		}
		AddPair(InOld, InNew, InKind, true, InOut);
		return true;
	}

	/** 把新表的字段并进旧表：函数用新的，旧表没有的补上，旧表已有的数据不动（运行中的状态），两边都是表的往下配 */
	void FLuaReloadBatch::MergeFields(int InOld, int InNew, EPair InKind, FPairing& InOut)
	{
		if (!lua_checkstack(State, 16))
		{
			return;
		}
		lua_pushnil(State);
		while (lua_next(State, InNew))
		{
			const int V = lua_gettop(State);
			const int K = V - 1;
			lua_pushvalue(State, K);
			lua_rawget(State, InOld);
			const int O = lua_gettop(State);
			bool bWrite = false;
			if (lua_isfunction(State, V))
			{
				PairFunction(O, V, ReloadOwnFn(State, O, V, *InOut.Born, InOut.Homes, InKind == EPair::Fields), InOut.Index);
				FReloadPatch& P = Patches[InOut.Index];
				if (P.Source.IsEmpty() && !lua_iscfunction(State, V))
				{
					P.Source = ReloadFnSource(State, V);
				}
				bWrite = true;
			}
			else if (lua_isnil(State, O))
			{
				bWrite = true;
			}
			else if (lua_istable(State, V) && !lua_rawequal(State, O, V))
			{
				if (InKind == EPair::Fields)
				{
					TryPair(O, V, EPair::Fields, InOut);
				}
				else if (lua_type(State, K) == LUA_TSTRING)
				{
					// 元表里只有继承链跟着新代码走：基类是同一个文件里的就接着配，换了别的就用新的
					const char* Name = lua_tostring(State, K);
					const bool bChain = FCStringAnsi::Strcmp(Name, "__index") == 0 || FCStringAnsi::Strcmp(Name, "__newindex") == 0;
					lua_pushvalue(State, V);
					lua_rawget(State, Marks);
					const bool bPaired = lua_istable(State, -1);
					lua_pop(State, 1);
					bWrite = bChain && !((bPaired || ReloadSameOrigin(State, O, V, 0)) && TryPair(O, V, EPair::Fields, InOut));
				}
			}
			if (bWrite)
			{
				lua_pushvalue(State, K);
				lua_pushvalue(State, V);
				lua_rawset(State, InOld);
			}
			lua_settop(State, K);
		}
	}

	/** 元表：旧的没有就装上新的；两边都有时把新的并进旧的（已经绑好的对象、实例都还指着旧元表） */
	void FLuaReloadBatch::MergeMeta(int InOld, int InNew, bool bInModule, FPairing& InOut)
	{
		if (!lua_getmetatable(State, InNew))
		{
			return;
		}
		const int NewMeta = lua_gettop(State);
		if (!lua_getmetatable(State, InOld))
		{
			lua_pushvalue(State, NewMeta);
			lua_setmetatable(State, InOld);
			lua_settop(State, NewMeta - 1);
			return;
		}
		const int OldMeta = lua_gettop(State);
		if (!lua_rawequal(State, OldMeta, NewMeta) && !ReloadNativeMeta(State, OldMeta))
		{
			// 认得出是同一处来的才并：旧元表可能是大家共用的（类库的、运行中换上去的别的类的），并进去会把别人改坏
			if (!(ReloadSameOrigin(State, OldMeta, NewMeta, 1) && TryPair(OldMeta, NewMeta, EPair::Meta, InOut)) && bInModule)
			{
				// 认不出（只有数据、或者换了基类）：模块表的元表是它自己的代码装的，跟新代码走；模块里的表留着旧的
				lua_pushvalue(State, NewMeta);
				lua_setmetatable(State, InOld);
			}
		}
		lua_settop(State, NewMeta - 1);
	}

	/** 同一个位置的旧函数、新函数；bInSwap：整个堆里指向旧函数的地方都换成新函数 */
	void FLuaReloadBatch::PairFunction(int InOld, int InNew, bool bInSwap, int32 InIndex)
	{
		if (!ReloadIsLuaFn(State, InOld) || lua_rawequal(State, InOld, InNew))
		{
			return;
		}
		FReloadPatch& P = Patches[InIndex];
		++P.Functions;
		if (ReloadCodeDiffers(State, InOld, InNew))
		{
			++P.Changed;
		}
		if (bInSwap)
		{
			lua_pushvalue(State, InOld);
			lua_pushvalue(State, InNew);
			lua_rawset(State, Marks);
			Owners.Add(lua_topointer(State, InOld), InIndex);
		}
	}

	/**
	 * 新代码里指向新表的先换回旧表（只走这次执行新建的东西，和整个堆多大无关）。不等到 Finish：同一批里后面的模块在顶部就可能调它
	 * （Bus.On(...)、Config.Register(...)），那时还写在新表上，Finish 之后就丢了。
	 */
	void FLuaReloadBatch::RebindNew(const FPairing& InPairing)
	{
		OnlyBorn = InPairing.Born;
		QueueCount = 0;
		EntriesLeft = static_cast<int64>(MaxNodes) * 10;
		for (int32 I = 1; I <= InPairing.Kinds.Num(); ++I)
		{
			lua_rawgeti(State, InPairing.Pairs, I * 2);
			lua_rawseti(State, Queue, ++QueueCount);
		}
		WalkQueue();
		// 「见过」的记号擦掉：Finish 还要再走到它们，后面的模块要换的东西可能也在这里
		for (int32 I = 1; I <= QueueCount; ++I)
		{
			lua_rawgeti(State, Queue, I);
			lua_pushvalue(State, -1);
			lua_rawget(State, Marks);
			const bool bSeen = lua_isboolean(State, -1);
			lua_pop(State, 1);
			if (bSeen)
			{
				lua_pushnil(State);
				lua_rawset(State, Marks);
			}
			else
			{
				lua_pop(State, 1);
			}
			lua_pushnil(State);
			lua_rawseti(State, Queue, I);
		}
		QueueCount = 0;
		OnlyBorn = nullptr;
	}

	void FLuaReloadBatch::Finish()
	{
		if (State == nullptr || Owners.Num() == 0)
		{
			return;
		}
		const double StartAt = FPlatformTime::Seconds();
		// 走堆时停掉垃圾回收：工作表涨大会触发回收，回收又会跑脚本的 __gc，正在遍历的表可能被它改掉
		const bool bGcOn = lua_gc(State, LUA_GCISRUNNING, 0) == 1;
		if (bGcOn)
		{
			lua_gc(State, LUA_GCSTOP, 0);
		}
		Walk = FReloadWalk();
		QueueCount = 0;
		EntriesLeft = static_cast<int64>(MaxNodes) * 10;
		// 先走重载的模块自己：堆太大走不完时，至少它们是新的
		for (int32 I = 1; I <= RootCount; ++I)
		{
			const int Top = lua_gettop(State);
			lua_rawgeti(State, Roots, I);
			Visit(Top + 1);
			lua_settop(State, Top);
		}
		// 注册表里有 _G、package.loaded、UnLua 的对象表（绑了 UObject 的实例表），从它出发就够了
		lua_pushvalue(State, LUA_REGISTRYINDEX);
		Visit(lua_gettop(State));
		lua_pop(State, 1);
		WalkQueue();
		if (bGcOn)
		{
			lua_gc(State, LUA_GCRESTART, 0);
		}
		Owners.Reset();
		Walk.Nodes = QueueCount;
		Walk.Ms = (FPlatformTime::Seconds() - StartAt) * 1000.0;
	}

	/** 看一眼 InIdx 处的值：要换的把替换压栈、返回 true；没见过的表和函数排进队列；别的什么也不做 */
	bool FLuaReloadBatch::Visit(int InIdx)
	{
		const int Type = lua_type(State, InIdx);
		if (Type != LUA_TTABLE && (Type != LUA_TFUNCTION || lua_iscfunction(State, InIdx)))
		{
			return false;
		}
		lua_pushvalue(State, InIdx);
		lua_rawget(State, Marks);
		int Found = lua_type(State, -1);
		if (Found != LUA_TTABLE && Found != LUA_TFUNCTION)
		{
			lua_pop(State, 1);
			if (Found == LUA_TNIL)
			{
				Enqueue(InIdx);
			}
			return false;
		}
		// 换上去的那个自己可能也要换（新代码把别的模块的函数拿来当自己的，那个模块也在这一批里）：跟到底。
		// 两个函数互换位置会绕成圈，所以跟有限的几步就停
		for (int Hop = 0; Hop < 8; ++Hop)
		{
			lua_pushvalue(State, -1);
			lua_rawget(State, Marks);
			Found = lua_type(State, -1);
			if (Found != LUA_TTABLE && Found != LUA_TFUNCTION)
			{
				lua_pop(State, 1);
				break;
			}
			lua_remove(State, -2);
		}
		if (Type == LUA_TFUNCTION)
		{
			if (const int32* Owner = Owners.Find(lua_topointer(State, InIdx)))
			{
				++Patches[*Owner].Patched;
			}
		}
		return true;
	}

	void FLuaReloadBatch::Enqueue(int InIdx)
	{
		if (OnlyBorn != nullptr && !OnlyBorn->Contains(lua_topointer(State, InIdx)))
		{
			return;
		}
		if (QueueCount >= MaxNodes)
		{
			Walk.bTruncated = true;
			return;
		}
		lua_pushvalue(State, InIdx);
		lua_pushboolean(State, 1);
		lua_rawset(State, Marks);
		lua_pushvalue(State, InIdx);
		lua_rawseti(State, Queue, ++QueueCount);
	}

	/** 广度优先：队列里的逐个看，看的时候把没见过的接在后面 */
	void FLuaReloadBatch::WalkQueue()
	{
		for (int32 I = 1; I <= QueueCount; ++I)
		{
			if (EntriesLeft <= 0 || !lua_checkstack(State, 16))
			{
				Walk.bTruncated = true;
				break;
			}
			lua_rawgeti(State, Queue, I);
			const int Item = lua_gettop(State);
			if (lua_istable(State, Item))
			{
				WalkTable(Item);
			}
			else
			{
				WalkFunction(Item);
			}
			lua_settop(State, Item - 1);
		}
	}

	void FLuaReloadBatch::WalkTable(int InTable)
	{
		int32 KeyCount = 0;
		lua_pushnil(State);
		while (lua_next(State, InTable))
		{
			const int Val = lua_gettop(State);
			const int Key = Val - 1;
			if (Visit(Val))
			{
				// 遍历中给已有的键赋值是允许的（lua_next 的约定），不影响接着往下走
				lua_pushvalue(State, Key);
				lua_insert(State, -2);
				lua_rawset(State, InTable);
			}
			if (Visit(Key))
			{
				// 键（按类表、按函数登记的表）遍历完再换：遍历中加新键会打乱 lua_next
				lua_rawseti(State, Keys, KeyCount * 2 + 2);
				lua_pushvalue(State, Key);
				lua_rawseti(State, Keys, KeyCount * 2 + 1);
				++KeyCount;
			}
			lua_settop(State, Key);
			if (--EntriesLeft <= 0)
			{
				// 这张表没看完；正好是队列里最后一张时外层循环不会再报
				Walk.bTruncated = true;
				lua_pop(State, 1);
				break;
			}
		}
		if (KeyCount > 0)
		{
			SwapKeys(InTable, KeyCount);
		}
		if (lua_getmetatable(State, InTable) && Visit(lua_gettop(State)))
		{
			lua_setmetatable(State, InTable);
		}
	}

	/** t[旧键] 挪到 t[换成的键]。那个键上已经有值时：按类表登记的（注册表、单例表）旧数据留着，函数用新的 */
	void FLuaReloadBatch::SwapKeys(int InTable, int32 InKeyCount)
	{
		for (int32 I = 0; I < InKeyCount; ++I)
		{
			lua_rawgeti(State, Keys, I * 2 + 1);
			const int From = lua_gettop(State);
			lua_rawgeti(State, Keys, I * 2 + 2);
			const int To = lua_gettop(State);
			lua_pushvalue(State, From);
			lua_rawget(State, InTable);
			const int Val = lua_gettop(State);
			lua_pushvalue(State, To);
			lua_rawget(State, InTable);
			if (lua_isnil(State, -1) || (lua_istable(State, From) && lua_isfunction(State, Val)))
			{
				lua_pushvalue(State, To);
				lua_pushvalue(State, Val);
				lua_rawset(State, InTable);
			}
			lua_pushvalue(State, From);
			lua_pushnil(State);
			lua_rawset(State, InTable);
			lua_settop(State, From - 1);
		}
	}

	/** 模块外 local 缓存的旧函数（local Fn = M.Fn）、新函数里写的 M 都在 upvalue 里；upvalue 是共用的格子，换一次所有闭包都用上 */
	void FLuaReloadBatch::WalkFunction(int InFunction)
	{
		for (int U = 1; U <= 255; ++U)
		{
			if (lua_getupvalue(State, InFunction, U) == nullptr)
			{
				break;
			}
			if (Visit(lua_gettop(State)))
			{
				lua_setupvalue(State, InFunction, U);
			}
			lua_settop(State, InFunction);
		}
	}
}

#endif
