// require 兜底重载的补丁（2.27）：重载后把旧函数换成新函数。以前只把新函数拷回模块表，项目的类框架把方法拷进子类表、
// 实例表，或者回调表、local 缓存里存着旧函数时，重载回包说成功、游戏照样跑旧代码（2026-12-05 用户报 reload 不生效：
// 实例方法 debug.getinfo 还是旧的行号）。现在按函数身份在整个 Lua 堆里替换，不依赖项目的类框架长什么样。
// 项目有自己的热重载方式时，面板「Lua 编译」设置里挂一个重载用的项目工具，就不走这里。
#include "AgentPanelLua.h"

#if AGENT_PANEL_WITH_LUA

#include "AgentPanelLuaShared.h"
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

		/** 新旧表里同一个键的函数配对（Map 是栈上的「旧函数 → 新函数」表），新函数和旧表没有的键拷回旧表；子表最多再往下两层 */
		void ReloadPairTables(lua_State* L, int Old, int New, int Map, int32 Depth, TSet<const void*>& Seen, FReloadPatch& P)
		{
			if (!lua_checkstack(L, 8) || Seen.Contains(lua_topointer(L, Old)))
			{
				return;
			}
			Seen.Add(lua_topointer(L, Old));
			lua_pushnil(L);
			while (lua_next(L, New))
			{
				const int V = lua_gettop(L);
				const int K = V - 1;
				lua_pushvalue(L, K);
				lua_rawget(L, Old);
				const int O = lua_gettop(L);
				if (lua_isfunction(L, V))
				{
					if (lua_isfunction(L, O) && !lua_iscfunction(L, O) && !lua_rawequal(L, O, V))
					{
						lua_pushvalue(L, O);
						lua_pushvalue(L, V);
						lua_rawset(L, Map);
						++P.Functions;
						if (ReloadCodeDiffers(L, O, V))
						{
							++P.Changed;
						}
					}
					if (P.Source.IsEmpty() && !lua_iscfunction(L, V))
					{
						P.Source = ReloadFnSource(L, V);
					}
					lua_pushvalue(L, K);
					lua_pushvalue(L, V);
					lua_rawset(L, Old);
				}
				else if (lua_isnil(L, O))
				{
					// 新加的数据字段补上；旧表已有的数据字段不动（运行中的状态）
					lua_pushvalue(L, K);
					lua_pushvalue(L, V);
					lua_rawset(L, Old);
				}
				else if (Depth < 3 && lua_istable(L, V) && lua_istable(L, O) && !lua_rawequal(L, O, V))
				{
					// 模块里套着的类表（M.Inner = {...}）同样配对
					ReloadPairTables(L, O, V, Map, Depth + 1, Seen, P);
				}
				lua_settop(L, K);
			}
		}

		/** 广度优先走 Lua 堆，把指向旧函数的引用换成新函数 */
		struct FReloadSwapWalk
		{
			lua_State* L = nullptr;
			int Map = 0;
			int Queue = 0;
			int Seen = 0;
			int32 Count = 0;
			int32 Max = 0;
			bool bTruncated = false;

			/** Idx 处的表 / 函数没见过就排进队列 */
			void Enqueue(int Idx)
			{
				const int T = lua_type(L, Idx);
				if (T != LUA_TTABLE && T != LUA_TFUNCTION)
				{
					return;
				}
				lua_pushvalue(L, Idx);
				lua_rawget(L, Seen);
				const bool bSeen = !lua_isnil(L, -1);
				lua_pop(L, 1);
				if (bSeen)
				{
					return;
				}
				if (Count >= Max)
				{
					bTruncated = true;
					return;
				}
				lua_pushvalue(L, Idx);
				lua_pushboolean(L, 1);
				lua_rawset(L, Seen);
				lua_pushvalue(L, Idx);
				lua_rawseti(L, Queue, ++Count);
			}

			/** Idx 处的值是旧函数时把对应的新函数压栈、返回 true；不是时什么也不压 */
			bool PushReplacement(int Idx)
			{
				if (!lua_isfunction(L, Idx))
				{
					return false;
				}
				lua_pushvalue(L, Idx);
				lua_rawget(L, Map);
				if (lua_isnil(L, -1))
				{
					lua_pop(L, 1);
					return false;
				}
				return true;
			}
		};
	}

	FReloadPatch PatchReloadedModule(lua_State* L, int Old, int New)
	{
		FReloadPatch P;
		if (L == nullptr || !lua_checkstack(L, 32))
		{
			return P;
		}
		FTop Guard(L);
		Old = lua_absindex(L, Old);
		New = lua_absindex(L, New);
		if (!lua_istable(L, Old) || !lua_istable(L, New) || lua_rawequal(L, Old, New))
		{
			return P;
		}
		lua_newtable(L);
		const int Map = lua_gettop(L);
		TSet<const void*> Paired;
		ReloadPairTables(L, Old, New, Map, 1, Paired, P);
		if (P.Functions == 0)
		{
			return P;
		}

		FReloadSwapWalk W;
		W.L = L;
		W.Map = Map;
		// 堆比找实例时走得更全（要换掉所有引用），上限放宽到设置的 5 倍，最多 200 万
		W.Max = FMath::Clamp(LuaConfig().MaxVisit * 5, 200000, 2000000);
		lua_newtable(L);
		W.Queue = lua_gettop(L);
		lua_newtable(L);
		W.Seen = lua_gettop(L);
		// 旧函数自己不往里走（它的 upvalue 是旧模块的 local，换了也没人用）；几张临时表也不走
		lua_pushnil(L);
		while (lua_next(L, Map))
		{
			lua_pop(L, 1);
			lua_pushvalue(L, -1);
			lua_pushboolean(L, 1);
			lua_rawset(L, W.Seen);
		}
		for (const int Own : { Map, W.Queue, W.Seen })
		{
			lua_pushvalue(L, Own);
			lua_pushboolean(L, 1);
			lua_rawset(L, W.Seen);
		}
		// 注册表里有 _G、package.loaded、UnLua 的对象表（绑了 UObject 的实例表），从它出发就够了
		lua_pushvalue(L, LUA_REGISTRYINDEX);
		W.Enqueue(lua_gettop(L));
		lua_pop(L, 1);

		const int64 EntryBudget = static_cast<int64>(W.Max) * 10;
		int64 Entries = 0;
		for (int32 I = 1; I <= W.Count; ++I)
		{
			if (!lua_checkstack(L, 16))
			{
				P.bTruncated = true;
				break;
			}
			lua_rawgeti(L, W.Queue, I);
			const int V = lua_gettop(L);
			if (lua_istable(L, V))
			{
				lua_pushnil(L);
				while (lua_next(L, V))
				{
					const int Val = lua_gettop(L);
					const int Key = Val - 1;
					if (W.PushReplacement(Val))
					{
						// 遍历中给已有的键赋值是允许的（lua_next 的约定），不影响接着往下走
						lua_pushvalue(L, Key);
						lua_insert(L, -2);
						lua_rawset(L, V);
						++P.Patched;
					}
					else
					{
						W.Enqueue(Val);
					}
					W.Enqueue(Key);
					lua_settop(L, Key);
					if (++Entries >= EntryBudget)
					{
						W.bTruncated = true;
						lua_pop(L, 1);
						break;
					}
				}
				if (lua_getmetatable(L, V))
				{
					W.Enqueue(lua_gettop(L));
					lua_pop(L, 1);
				}
			}
			else if (lua_isfunction(L, V) && !lua_iscfunction(L, V))
			{
				// 模块外 local 缓存的旧函数（local Fn = M.Fn）在 upvalue 里；upvalue 是共用的格子，换一次所有闭包都用上
				for (int U = 1; U <= 255; ++U)
				{
					const char* Name = lua_getupvalue(L, V, U);
					if (!Name)
					{
						break;
					}
					const int Up = lua_gettop(L);
					if (W.PushReplacement(Up))
					{
						lua_setupvalue(L, V, U);
						++P.Patched;
					}
					else
					{
						W.Enqueue(Up);
					}
					lua_settop(L, V);
				}
			}
			lua_settop(L, V - 1);
			if (Entries >= EntryBudget)
			{
				break;
			}
		}
		P.bTruncated = P.bTruncated || W.bTruncated;
		return P;
	}
}

#endif
