// Copyright Epic Games, Inc. All Rights Reserved.

// events.watch 的 luaFn（2.15.0，X5）：把一个 Lua 函数包一层，每次被调就往缓冲里记一条（带参数），
// 每帧经 UELink lua.exec 取回来进录像带；run 结束（含中止）换回原函数。
// 纯 Lua 的状态机没有 C++ 委托可绑、也不一定打日志，「某个函数被调了、参数是什么」是最直接的事件。
// 不写 .lua 文件、不往 _G 加东西：缓冲挂在 package.loaded.__GameTestEvents（GameTest 硬规则，用户 2026-11-28）。

#include "AgentPanelBridge.h"
#include "GameTestCompat.h"
#include "Core/Events/GameTestEventWatch.h"
#include "Core/Events/Sources/GameTestEventSource.h"
#include "Core/Script/GameTestDiag.h"
#include "Core/Script/GameTestFlowContext.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "Operate/GameTestLuaChunk.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace GameTestEventLuaFnDetail
{
	/** 装 / 卸 / 取都应该马上返回。 */
	constexpr int32 GLuaFnTimeoutMs = 2000;

	/**
	 * 装钩子：按路径找到函数（先按最长的模块名找 package.loaded，找不到从全局表找），换成包装函数。
	 * 包装函数记 {name, args}（表只记第一层的标量字段，最多 30 个；冒号调用不记 self），再原样调原函数、原样返回。
	 * 缓冲最多 2000 条，取走前满了就记 dropped（录像带那边会看到序号断了）。
	 */
	const TCHAR* const GInstallLua = TEXT(R"LUA(
local reg = package.loaded.__GameTestEvents
if type(reg) ~= "table" then
  reg = { hooks = {}, buf = {}, dropped = {} }
  package.loaded.__GameTestEvents = reg
end
local parts, seps = {}, {}
for sep, seg in string.gmatch("." .. path, "([%.:])([^%.:]+)") do
  parts[#parts + 1] = seg
  seps[#seps + 1] = sep
end
if #parts == 0 then error("luaFn 的函数路径是空的", 0) end
local owner, start = nil, 1
for i = #parts - 1, 1, -1 do
  local key = table.concat(parts, ".", 1, i)
  if type(package.loaded[key]) == "table" then owner, start = package.loaded[key], i + 1; break end
end
if owner == nil then owner = _G end
for i = start, #parts - 1 do
  local nextOwner = owner[parts[i]]
  if type(nextOwner) ~= "table" then
    error(path .. "：" .. table.concat(parts, ".", 1, i) .. " 不是表（是 " .. type(nextOwner) .. "；模块要先 require 过）", 0)
  end
  owner = nextOwner
end
local last = parts[#parts]
local orig = rawget(owner, last)
if orig == nil then orig = owner[last] end
if type(orig) ~= "function" then error(path .. " 不是函数（是 " .. type(orig) .. "）", 0) end
local key = watch .. "|" .. path
local old = reg.hooks[key]
if old ~= nil and old.owner[old.last] == old.wrapper then old.owner[old.last] = old.orig end
local skipSelf = seps[#seps] == ":"
local function shallow(v)
  local tv = type(v)
  if tv == "nil" or tv == "boolean" or tv == "number" or tv == "string" then return v end
  if tv ~= "table" then return tostring(v) end
  local out, count = {}, 0
  for k, x in pairs(v) do
    local tx = type(x)
    if tx == "boolean" or tx == "number" or tx == "string" then
      out[tostring(k)] = x
      count = count + 1
      if count >= 30 then break end
    end
  end
  return out
end
local wrapper
wrapper = function(...)
  local buf = reg.buf[watch]
  if buf == nil then buf = {}; reg.buf[watch] = buf end
  if #buf < 2000 then
    local n = select("#", ...)
    local args = {}
    local first = skipSelf and 2 or 1
    for i = first, math.min(n, first + 7) do args[#args + 1] = shallow((select(i, ...))) end
    buf[#buf + 1] = { name = name, args = args }
  else
    reg.dropped[watch] = (reg.dropped[watch] or 0) + 1
  end
  return orig(...)
end
reg.hooks[key] = { owner = owner, last = last, orig = orig, wrapper = wrapper }
owner[last] = wrapper
return "ok"
)LUA");

	/** 取走缓冲：{watch: {items: [...], dropped}}，取完清空。 */
	const TCHAR* const GDrainLua = TEXT(R"LUA(
local reg = package.loaded.__GameTestEvents
if type(reg) ~= "table" then return nil end
local out, any = {}, false
for watch, buf in pairs(reg.buf) do
  if #buf > 0 or (reg.dropped[watch] or 0) > 0 then
    out[watch] = { items = buf, dropped = reg.dropped[watch] or 0 }
    any = true
  end
end
reg.buf = {}
reg.dropped = {}
if not any then return nil end
return out
)LUA");

	/** 卸钩子：只换回还是我们的包装的（项目代码后来自己又换过的不动）。watch 为空时全部卸。 */
	const TCHAR* const GUninstallLua = TEXT(R"LUA(
local reg = package.loaded.__GameTestEvents
if type(reg) ~= "table" then return 0 end
local n = 0
for key, h in pairs(reg.hooks) do
  if watch == "" or string.sub(key, 1, #watch + 1) == watch .. "|" then
    if h.owner[h.last] == h.wrapper then h.owner[h.last] = h.orig end
    reg.hooks[key] = nil
    if watch ~= "" then reg.buf[watch] = nil end
    n = n + 1
  end
end
if watch == "" then package.loaded.__GameTestEvents = nil end
return n
)LUA");

	struct FHook
	{
		FString Name;
		FString Path;
	};

	bool ParseOne(const TSharedPtr<FJsonValue>& InItem, FHook& OutHook, FString& OutError)
	{
		FString Text;
		if (InItem.IsValid() && InItem->TryGetString(Text))
		{
			OutHook.Path = Text;
		}
		else
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (!InItem.IsValid() || !InItem->TryGetObject(Object) || Object == nullptr || !Object->IsValid())
			{
				OutError = TEXT("luaFn 的每一项写成函数路径（\"Game.Clink.ClinkMgr:OnStateChanged\"），或 {fn, name}");
				return false;
			}
			for (const auto& Pair : (*Object)->Values)
			{
				if (Pair.Key != TEXT("fn") && Pair.Key != TEXT("name"))
				{
					OutError = FString::Printf(TEXT("luaFn 的项只认 fn、name，多写了 %s"), *Pair.Key);
					return false;
				}
			}
			(*Object)->TryGetStringField(TEXT("fn"), OutHook.Path);
			(*Object)->TryGetStringField(TEXT("name"), OutHook.Name);
		}
		OutHook.Path.TrimStartAndEndInline();
		if (OutHook.Path.IsEmpty())
		{
			OutError = TEXT("luaFn 要写函数路径：模块名.函数（M.Fn）或 模块名:方法（冒号调用的不记 self）");
			return false;
		}
		for (const TCHAR Char : OutHook.Path)
		{
			if (!(FChar::IsAlnum(Char) || Char == TEXT('_') || Char == TEXT('.') || Char == TEXT(':')))
			{
				OutError = FString::Printf(TEXT("luaFn 的函数路径只能有字母、数字、下划线、点和冒号：%s"), *OutHook.Path);
				return false;
			}
		}
		if (OutHook.Name.IsEmpty())
		{
			int32 Cut = INDEX_NONE;
			const int32 Dot = OutHook.Path.Find(TEXT("."), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
			const int32 Colon = OutHook.Path.Find(TEXT(":"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
			Cut = FMath::Max(Dot, Colon);
			OutHook.Name = Cut != INDEX_NONE ? OutHook.Path.Mid(Cut + 1) : OutHook.Path;
		}
		return true;
	}

	bool ParseAll(const TSharedPtr<FJsonValue>& InJson, TArray<FHook>& OutHooks, FString& OutError)
	{
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		if (InJson.IsValid() && InJson->TryGetArray(List) && List != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Item : *List)
			{
				if (!ParseOne(Item, OutHooks.AddDefaulted_GetRef(), OutError))
				{
					return false;
				}
			}
		}
		else if (!ParseOne(InJson, OutHooks.AddDefaulted_GetRef(), OutError))
		{
			return false;
		}
		if (OutHooks.Num() == 0)
		{
			OutError = TEXT("luaFn 至少写一个函数");
			return false;
		}
		return true;
	}

	/** 跑一段 Lua（经 GameTestLuaChunk 的外壳：返回值编成 JSON 文字带回来）。 */
	bool Exec(UWorld* InWorld, const FString& InCode, const TMap<FString, TSharedPtr<FJsonValue>>& InArgs, TSharedPtr<FJsonValue>& OutResult, FString& OutError)
	{
		const TSharedRef<FJsonObject> Op = MakeShared<FJsonObject>();
		Op->SetStringField(TEXT("world"), FAgentPanelBridge::WorldId(InWorld));
		Op->SetStringField(TEXT("code"), GameTestLuaChunk::BuildWrapper(InCode, TEXT("=GameTest:events"), InArgs, MakeShared<FJsonObject>()));
		Op->SetNumberField(TEXT("timeoutMs"), GLuaFnTimeoutMs);
		Op->SetNumberField(TEXT("depth"), 1);
		TSharedPtr<FJsonObject> Out;
		if (!FAgentPanelBridge::Get().CallOp(TEXT("lua.exec"), Op, Out, OutError))
		{
			return false;
		}
		OutResult.Reset();
		const TArray<TSharedPtr<FJsonValue>>* Results = nullptr;
		if (!Out.IsValid() || !Out->TryGetArrayField(TEXT("results"), Results) || Results == nullptr || Results->Num() == 0)
		{
			return true;
		}
		const TSharedPtr<FJsonObject> First = (*Results)[0].IsValid() ? (*Results)[0]->AsObject() : nullptr;
		FString Text;
		if (!First.IsValid() || !First->TryGetStringField(TEXT("v"), Text))
		{
			return true;
		}
		TArray<TSharedPtr<FJsonValue>> Wrapped;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(TEXT("[") + Text + TEXT("]"));
		if (FJsonSerializer::Deserialize(Reader, Wrapped) && Wrapped.Num() == 1)
		{
			OutResult = Wrapped[0];
		}
		return true;
	}

	class FLuaFnSource final : public IGameTestEventSource
	{
	public:
		virtual FName GetKey() const override { return TEXT("luaFn"); }
		virtual FString GetSummary() const override { return TEXT("Lua 函数每被调一次记一条，data.args 是参数（表只记第一层标量）"); }

		virtual bool Start(const FString& InWatch, const TSharedPtr<FJsonValue>& InJson, FGameTestFlowContext& InContext, FString& OutSummary, FString& OutError) override
		{
			TArray<FHook> Hooks;
			if (!ParseAll(InJson, Hooks, OutError))
			{
				return false;
			}
			if (InContext.World == nullptr)
			{
				OutError = TEXT("luaFn 要在游戏里挂（先 pie.start），现在没有游戏世界");
				return false;
			}
			TArray<FString> Done;
			for (const FHook& Hook : Hooks)
			{
				TMap<FString, TSharedPtr<FJsonValue>> Args;
				Args.Add(TEXT("watch"), MakeShared<FJsonValueString>(InWatch));
				Args.Add(TEXT("path"), MakeShared<FJsonValueString>(Hook.Path));
				Args.Add(TEXT("name"), MakeShared<FJsonValueString>(Hook.Name));
				TSharedPtr<FJsonValue> Result;
				FString Error;
				if (!Exec(InContext.World, GInstallLua, Args, Result, Error))
				{
					// 前面装上的这一卷的钩子一起卸掉，不留半截
					Uninstall(InContext.World, InWatch);
					OutError = FString::Printf(TEXT("luaFn 挂不上 %s：%s"), *Hook.Path, *Error);
					return false;
				}
				Done.Add(Hook.Path);
			}
			FWatchState& State = Watches.FindOrAdd(InWatch);
			State.World = InContext.World;
			OutSummary = FString::Printf(TEXT("记 Lua 函数 %s 的调用"), *FString::Join(Done, TEXT("、")));
			return true;
		}

		virtual void Tick(FGameTestFlowContext& InContext, double InNowSeconds) override
		{
			if (Watches.Num() == 0)
			{
				return;
			}
			UWorld* World = nullptr;
			for (const TPair<FString, FWatchState>& Pair : Watches)
			{
				World = Pair.Value.World.Get();
				if (World != nullptr)
				{
					break;
				}
			}
			if (World == nullptr)
			{
				// 游戏世界没了（PIE 停了）：Lua 状态跟着没了，钩子也就没了
				Watches.Reset();
				return;
			}
			Drain(World);
		}

		virtual void Stop(const FString& InWatch) override
		{
			FWatchState State;
			if (!Watches.RemoveAndCopyValue(InWatch, State))
			{
				return;
			}
			if (UWorld* World = State.World.Get())
			{
				Drain(World);
				Uninstall(World, InWatch);
			}
		}

		virtual void StopAll() override
		{
			UWorld* World = nullptr;
			for (const TPair<FString, FWatchState>& Pair : Watches)
			{
				World = World != nullptr ? World : Pair.Value.World.Get();
			}
			if (World != nullptr)
			{
				Drain(World);
				Uninstall(World, FString());
			}
			Watches.Reset();
		}

		virtual void Validate(const TSharedPtr<FJsonValue>& InJson, FGameTestDiagSink& InSink) const override
		{
			TArray<FHook> Hooks;
			FString Error;
			if (!ParseAll(InJson, Hooks, Error))
			{
				InSink.Error(TEXT("bad_type"), Error);
			}
		}

	private:
		struct FWatchState
		{
			TWeakObjectPtr<UWorld> World;
		};
		TMap<FString, FWatchState> Watches;

		static void Uninstall(UWorld* InWorld, const FString& InWatch)
		{
			TMap<FString, TSharedPtr<FJsonValue>> Args;
			Args.Add(TEXT("watch"), MakeShared<FJsonValueString>(InWatch));
			TSharedPtr<FJsonValue> Result;
			FString Error;
			// 卸不掉（Lua 状态已经没了）也不算错：钩子随状态一起没了
			Exec(InWorld, GUninstallLua, Args, Result, Error);
		}

		void Drain(UWorld* InWorld)
		{
			TSharedPtr<FJsonValue> Result;
			FString Error;
			if (!Exec(InWorld, GDrainLua, TMap<FString, TSharedPtr<FJsonValue>>(), Result, Error) || !Result.IsValid())
			{
				return;
			}
			const TSharedPtr<FJsonObject>* ByWatch = nullptr;
			if (!Result->TryGetObject(ByWatch) || ByWatch == nullptr || !ByWatch->IsValid())
			{
				return;
			}
			for (const auto& Pair : (*ByWatch)->Values)
			{
				const TSharedPtr<FJsonObject>* Entry = nullptr;
				if (!Pair.Value.IsValid() || !Pair.Value->TryGetObject(Entry) || Entry == nullptr || !Entry->IsValid())
				{
					continue;
				}
				const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
				if ((*Entry)->TryGetArrayField(TEXT("items"), Items) && Items != nullptr)
				{
					for (const TSharedPtr<FJsonValue>& Item : *Items)
					{
						const TSharedPtr<FJsonObject>* Call = nullptr;
						if (!Item.IsValid() || !Item->TryGetObject(Call) || Call == nullptr || !Call->IsValid())
						{
							continue;
						}
						FString Name;
						(*Call)->TryGetStringField(TEXT("name"), Name);
						TMap<FString, FGameTestValue> Data;
						Data.Add(TEXT("args"), FGameTestValue::FromJson((*Call)->TryGetField(TEXT("args"))));
						GameTestEventWatch::Note(GAMETEST_JSON_KEY(Pair.Key), Name, FGameTestValue::FromMap(MoveTemp(Data)));
					}
				}
				double Dropped = 0.0;
				if ((*Entry)->TryGetNumberField(TEXT("dropped"), Dropped) && Dropped > 0.0)
				{
					TMap<FString, FGameTestValue> Data;
					Data.Add(TEXT("count"), FGameTestValue::FromNumber(Dropped));
					GameTestEventWatch::Note(GAMETEST_JSON_KEY(Pair.Key), TEXT("$luaFnDropped"), FGameTestValue::FromMap(MoveTemp(Data)));
				}
			}
		}
	};
}

namespace GameTestBuiltin
{
	void RegisterEventSourceLuaFn()
	{
		GameTestEventSources::Get().Register(MakeShared<GameTestEventLuaFnDetail::FLuaFnSource>());
	}
}
