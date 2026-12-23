// lua.reload 兜底重载的自动化测试（编辑器「会话前端 → 自动化」里的 UELink.Lua.Reload）：每个用例一个单独新建的 lua_State，
// 不碰游戏里的 Lua 环境，不开游戏也能跑。用例写成 Lua：def 定义模块（再 def 一次就是改了文件），reload 重载，check 核对。
#include "AgentPanelLuaReload.h"

#if AGENT_PANEL_WITH_LUA && WITH_DEV_AUTOMATION_TESTS

#include "AgentPanelLuaShared.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "lua.hpp"

namespace AgentPanelLuaReloadTest
{
	struct FCase
	{
		const char* Name;
		const char* Script;
	};

	/** 每个用例前面都带上的小工具 */
	const char* const GReloadPrelude = R"LUA(
function def(name, src) package.preload[name] = assert(load(src, '@' .. name .. '.lua')) end
function check(ok, what) if not ok then error('不对：' .. what, 2) end end
function eq(a, b, what) if a ~= b then error(string.format('%s：得到 %s，应为 %s', what, tostring(a), tostring(b)), 2) end end
-- 重载一批，全部要成功；返回每个模块的计数和走堆的结果
function reload(...)
  local r = reload_batch({}, ...)
  for i = 1, r.n do if not r[i].ok then error(select(i, ...) .. ' 重载失败：' .. tostring(r[i].err), 2) end end
  return r
end
)LUA";

	const FCase GReloadCases[] = {
		{ "模块表字段", R"LUA(
def('Bag', [[local M = { count = 0 }
local cache = {}
function M.Inc() M.count = M.count + 1 end
function M.Get() return M.count end
function M.Put(k) cache[k] = true end
function M.Has(k) return cache[k] == true end
return M]])
local Bag = require 'Bag'
Bag.Inc() Bag.Inc() Bag.Inc() Bag.Put('sword')
def('Bag', [[local M = { count = 0, max = 99 }
local cache = {}
function M.Inc() M.count = M.count + 1; return 'new' end
function M.Get() return M.count end
function M.Put(k) cache[k] = true end
function M.Has(k) return cache[k] == true end
return M]])
local r = reload('Bag')
eq(r[1].functions, 4, '配上的函数') eq(r[1].changed, 1, '变了的函数') eq(r[1].tables, 1, '接回旧表的表')
eq(require 'Bag', Bag, 'require 到的还是原来那张表')
eq(Bag.count, 3, '旧数据留着') eq(Bag.Get(), 3, '新函数读到的也是旧数据')
eq(Bag.Inc(), 'new', '走新代码') eq(Bag.count, 4, '外面看得到') eq(Bag.Get(), 4, '里面看得到')
Bag.count = 100
eq(Bag.Get(), 100, '外面改的里面看得到')
eq(Bag.max, 99, '新加的字段补上') eq(Bag.Has('sword'), false, '顶部 local 重新初始化')
)LUA" },
		{ "子表", R"LUA(
local src = [[local M = { cfg = { volume = 5, deep = { a = { b = { n = 0 } } } } }
local Items = {}
M.Items = Items
M.Inner = {}
function M.Add(k, v) Items[k] = v end
function M.Volume() return M.cfg.volume end
function M.Inner.Hit() M.cfg.deep.a.b.n = M.cfg.deep.a.b.n + %d; return M.cfg.deep.a.b.n end
return M]]
def('Store', src:format(1))
local S = require 'Store'
local items, inner, hit = S.Items, S.Inner, S.Inner.Hit
S.Add('a', 1) S.cfg.volume = 8 S.Inner.Hit()
def('Store', src:format(10))
local r = reload('Store')
eq(S.Items, items, '子表还是原来那张') eq(S.Inner, inner, '套着的类表还是原来那张')
S.Add('b', 2)
eq(items.b, 2, '新函数写的是原来那张子表') eq(items.a, 1, '子表里的旧数据留着')
eq(S.Volume(), 8, '子表里的旧数据新函数读得到')
eq(S.Inner.Hit(), 11, '套四层的子表也是同一份，走新代码')
check(hit ~= S.Inner.Hit, '套着的函数换了')
)LUA" },
		{ "外部引用", R"LUA(
local src = [[local M = { n = 1 }
function M.F() return M.n, '%s' end
function M.OnHit() return '%s' end
M.list = { M }
_G.Current = M
return M]]
def('Ref', src:format('old', 'old'))
local M = require 'Ref'
local F = M.F                                   -- 外面 local 缓存的旧函数
local holder = { cb = M.OnHit, deep = { M.F } } -- 回调表里存的旧函数
_G.Holder = holder
local listeners = { [M.OnHit] = 'who' }         -- 拿旧函数当键登记的
_G.Listeners = listeners
_G.CallF = function() return F() end
M.n = 7
def('Ref', src:format('new', 'new'))
local r = reload('Ref')
eq(Current, M, '顶部写进全局的新表换回旧表') eq(M.list[1], M, '子表里的自引用是旧表')
local n, tag = CallF()
eq(tag, 'new', 'local 缓存的旧函数换成新的') eq(n, 7, '读到旧数据')
eq(holder.cb(), 'new', '回调表里的旧函数换成新的') eq(select(2, holder.deep[1]()), 'new', '套着的也换')
eq(listeners[M.OnHit], 'who', '拿函数当键登记的跟着换')
local count = 0 for _ in pairs(listeners) do count = count + 1 end
eq(count, 1, '旧键不留着') check(r[1].patched >= 4, '回包里有换了几处：' .. r[1].patched)
)LUA" },
		{ "冒号方法和类实例", R"LUA(
local src = [[local C = { total = 0 }
C.__index = C
function C.new(hp) C.total = C.total + 1; return setmetatable({ hp = hp }, C) end
function C:Hurt(n) self.hp = self.hp - n * %d; return self.hp end
C.default = C.new(1)
return C]]
def('Actor', src:format(1))
local C = require 'Actor'
local a = C.new(100)
local bound = a.Hurt
_G.Pool = { a, sub = setmetatable({}, { __index = C }), copied = { Hurt = C.Hurt } }
a:Hurt(10)
def('Actor', src:format(2))
reload('Actor')
eq(getmetatable(a), C, '实例的元表还是原来的类') eq(a.hp, 90, '实例数据不动') eq(a:Hurt(10), 70, '实例走新代码')
eq(Pool.sub.Hurt, C.Hurt, '继承来的是新代码') eq(Pool.copied.Hurt, C.Hurt, '拷进子类的也换了')
eq(C.new(5):Hurt(1), 3, '新建的实例走新代码') eq(C.total, 3, '计数接着旧的往下走')
eq(getmetatable(C.default), C, '模块里存的实例也是原来的类')
)LUA" },
		{ "元表", R"LUA(
local src = [[local Base = { kind = 'base' }
function Base.Hello() return 'hello %s' end
local M = setmetatable({}, { __index = Base, __call = function(self, x) return x * %d end })
M.weak = setmetatable({}, { __mode = 'k' })
function M.Kind() return M.kind end
return M]]
def('Meta', src:format('old', 1))
local M = require 'Meta'
local mt, weak = getmetatable(M), M.weak
eq(M(3), 3, '重载前')
def('Meta', src:format('new', 10))
reload('Meta')
eq(getmetatable(M), mt, '元表还是原来那张') eq(M(3), 30, '元方法走新代码') eq(M.Hello(), 'hello new', '继承来的走新代码')
eq(M.Kind(), 'base', '新函数读得到继承来的字段') eq(M.weak, weak, '子表') eq(getmetatable(weak).__mode, 'k', '子表的元表留着')
-- 以前没有元表、改完才加上继承
def('Late', [[local M = {} function M.A() return 1 end return M]])
local L = require 'Late'
def('Late', [[local Meta = require 'Meta' local M = setmetatable({}, { __index = Meta }) function M.A() return 2 end return M]])
reload('Late')
eq(L.A(), 2, '新代码') eq(L.Hello(), 'hello new', '新加的继承装上了')
)LUA" },
		{ "不碰别的模块和共用的表", R"LUA(
def('Class', [[local Class = { made = 0 }
Class.MT = { __index = function(t, k) return k == 'who' and 'class' or nil end }
function Class.Of() Class.made = Class.made + 1; return setmetatable({}, Class.MT) end
return Class]])
def('Item', [[local M = { all = {} } M.__index = M function M.Name() return 'item' end return M]])
local Class, Item = require 'Class', require 'Item'
_G.Shared = { v = 1 }
def('User', [[local M = require('Class').Of()
M.cur = { name = 'none' }
M.shared = {}
M.dep = {}
function M.Cur() return M.cur end
return M]])
local U = require 'User'
local obj = setmetatable({ name = 'sword' }, Item)
U.cur = obj              -- 运行中换成了别的类的对象
U.shared = Shared        -- 运行中指到了共用的表
U.dep = Item             -- 运行中指到了别的模块
local other = Class.Of()
def('User', [[local M = setmetatable({}, { __index = function(t, k) return k == 'who' and 'user' or nil end })
M.cur = setmetatable({ name = 'none' }, { __index = function() return 'x' end })
M.shared = _G.Shared
M.dep = { extra = 1 }
function M.Cur() return M.cur end
return M]])
reload('User')
eq(U.Cur(), obj, '运行中的对象留着') eq(getmetatable(obj), Item, '对象还是它自己的类') eq(Item.Name(), 'item', '别的类没被改坏')
eq(rawget(Item, '__index'), Item, '别的类的继承没被改坏') eq(rawget(Item, 'extra'), nil, '没往别的模块表里加东西')
eq(other.who, 'class', '类库共用的元表没被改坏') eq(U.who, 'user', '自己换了元表')
eq(Shared.v, 1, '共用的表') eq(U.shared, Shared, '共用的表还是它') eq(U.dep, Item, '指着别的模块的留着')
)LUA" },
		{ "别的模块的函数不跟着换", R"LUA(
def('UI', [[local M = {} function M.OnDone() return 'ui' end return M]])
def('Util', [[local M = {} function M.Info() return 'info' end function M.Debug() return 'debug' end return M]])
def('Class', [[local M = {}
function M.New() local c = {} c.__index = c; c.New = function() return setmetatable({}, c) end; c.Of = function(o) return getmetatable(o) == c end; return c end
return M]])
local UI, Util = require 'UI', require 'Util'
local src = [[local M = require('Class').New()
M.OnDone = function() return 'default' end
M.Log = require('Util').%s
function M.Two() return '%s' end
return M]]
def('Task', src:format('Info', 'old'))
local Task = require 'Task'
local obj = Task.New()
_G.KeepTask = { Task.Two, Task.New }
Task.OnDone = UI.OnDone                          -- 运行中换上去的回调
def('Task', src:format('Debug', 'new'))
reload('Task')
eq(Task.Two(), 'new', '新代码') eq(KeepTask[1](), 'new', '自己的旧函数换了') eq(Task.Log(), 'debug', '改了别名')
eq(UI.OnDone(), 'ui', '回调的主人没被换成默认的空函数') eq(Util.Info(), 'info', '别名原来指的函数没被改坏')
-- 换成按文件加载：来源变了也认得出哪些是自己的
Task.OnDone = UI.OnDone
write_file(src:format('Info', 'file'))
local r = reload_batch({ Task = TempFile }, 'Task')
eq(r[1].ok, true, tostring(r[1].err)) eq(KeepTask[1](), 'file', '自己的旧函数换了') eq(obj.Two(), 'file', '实例走新代码')
eq(getmetatable(KeepTask[2]()), Task, '类库现造的方法也换了') eq(UI.OnDone(), 'ui', '回调的主人没动') eq(Util.Debug(), 'debug', '别名')
def('Task', src:format('Info', 'again'))
reload('Task')
eq(KeepTask[1](), 'again', '再换回 require 也一样')
)LUA" },
		{ "循环引用", R"LUA(
local src = [[local M = { a = {}, b = {} }
M.self = M
M.a.b = M.b
M.b.a = M.a
M.b.up = M
function M.a.F() return M.b.a.x, '%s' end
return M]]
def('Loop', src:format('old'))
local M = require 'Loop'
local a, b = M.a, M.b
a.x = 5
def('Loop', src:format('new'))
reload('Loop')
eq(M.self, M, '指回自己') eq(M.a, a, 'a') eq(M.b, b, 'b') eq(a.b, b, 'a.b') eq(b.a, a, 'b.a') eq(b.up, M, 'b.up')
local x, tag = M.a.F()
eq(x, 5, '绕一圈还是旧数据') eq(tag, 'new', '新代码')
)LUA" },
		{ "多个模块互相引用", R"LUA(
_G.Order = {}
local bus = [[local M = { handlers = {}, sent = 0 }
function M.On(name, fn) M.handlers[name] = fn end
function M.Send(name, ...) M.sent = M.sent + 1; local f = M.handlers[name] return f and f(...) end
M.ver = %d
return M]]
local quest = [[local Bus = require 'Bus'
local M = { done = 0 }
function M.Finish() M.done = M.done + %d; return M.done end
function M.Bag() return require('Pack').Size() end
Bus.On('finish', M.Finish)
Bus.On('late%d', function() return M.done end)
return M]]
local pack = [[local Quest = require 'Quest'
local M = { items = { 1, 2 } }
local Finish = Quest.Finish
function M.Size() return #M.items end
function M.Use() return Finish(), '%s' end
return M]]
def('Bus', bus:format(1)) def('Quest', quest:format(1, 1)) def('Pack', pack:format('old'))
local Bus, Quest, Pack = require 'Bus', require 'Quest', require 'Pack'
Bus.Send('finish') Pack.items[3] = 3
def('Bus', bus:format(2)) def('Quest', quest:format(10, 2)) def('Pack', pack:format('new'))
local r = reload('Bus', 'Quest', 'Pack')
eq(r.n, 3, '三个都重载了') check(r.nodes > 0, '走了堆') eq(r.truncated, false, '走完了')
eq(Bus.Send('finish'), 11, '事件走新代码、接旧数据') eq(Bus.sent, 2, '总线的计数接着走')
eq(Bus.Send('late2'), 11, '同一批里后面的模块在顶部登记的没丢')
local n, tag = Pack.Use()
eq(n, 21, '模块顶部缓存的别的模块的函数') eq(tag, 'new', '新代码') eq(Quest.done, 21, '同一份数据') eq(Quest.Bag(), 3, '反过来引用')
)LUA" },
		{ "模块返回函数", R"LUA(
def('Fn', [[local n = 0 return function(x) n = n + 1; return x + 1, n end]])
local f = require 'Fn'
_G.Keep = { f } f(1)
local Call = function() return f(1) end
_G.CallFn = Call
def('Fn', [[local n = 0 return function(x) n = n + 1; return x + 100, n end]])
local r = reload('Fn')
eq(r[1].functions, 1, '算一个函数') eq(r[1].changed, 1, '变了')
eq((require 'Fn')(1), 101, 'require 到新函数') eq(Keep[1](1), 101, '存着的换了') eq((CallFn()), 101, 'local 缓存的换了')
-- 从函数改成表：没有旧表可接，用新的
def('Fn', [[local M = {} function M.F() return 'table' end return M]])
reload('Fn')
eq(require('Fn').F(), 'table', '换成表也能用')
)LUA" },
		{ "脚本报错时旧状态不变", R"LUA(
local good = [[local M = { n = 0, sub = { k = 1 } }
function M.F() M.n = M.n + 1; return M.n, '%s' end
return M]]
def('Good', good:format('old')) def('Bad', good:format('old'))
local Good, Bad = require 'Good', require 'Bad'
local F = Bad.F
_G.KeepF = { F }
Good.F() Bad.F() Bad.sub.k = 9
def('Good', good:format('new'))
def('Bad', [[local M = { n = 100, sub = { k = 100 } }
function M.F() return 'broken' end
error('顶部出错')
return M]])
local r = reload_batch({}, 'Bad', 'Good')
eq(r[1].ok, false, '报错的那个失败') check(r[1].err:find('顶部出错', 1, true), '带上原因：' .. tostring(r[1].err))
eq(r[2].ok, true, '别的照常重载')
eq(require 'Bad', Bad, '旧模块放回去') eq(Bad.F, F, '旧函数没换') eq(KeepF[1], F, '堆里的也没换')
eq(Bad.sub.k, 9, '旧数据') local n, tag = Bad.F() eq(n, 2, '接着旧数据') eq(tag, 'old', '跑旧代码')
n, tag = Good.F() eq(n, 2, '另一个接着旧数据') eq(tag, 'new', '另一个跑新代码')
-- 语法错误：文件都没执行
package.preload.Bad = nil
package.searchers = { function() return function() error('加载不了') end end }
r = reload_batch({}, 'Bad')
eq(r[1].ok, false, '加载不了') eq(package.loaded.Bad, Bad, '旧模块还在') eq(r.nodes, 0, '没有要换的不走堆')
)LUA" },
		{ "按文件加载", R"LUA(
def('ByFile', [[local M = { n = 1 } function M.F() return M.n, 'old' end return M]])
local M = require 'ByFile'
M.n = 5
write_file([[local M = { n = 1 } function M.F() return M.n, 'file' end return M]])
local r = reload_batch({ ByFile = TempFile }, 'ByFile')
eq(r[1].ok, true, tostring(r[1].err))
local n, tag = M.F() eq(n, 5, '接着旧数据') eq(tag, 'file', '用的是文件里的代码')
write_file('local M = {')
r = reload_batch({ ByFile = TempFile }, 'ByFile')
eq(r[1].ok, false, '语法错误') eq(package.loaded.ByFile, M, '旧模块还在') eq(select(2, M.F()), 'file', '旧代码还能用')
r = reload_batch({ ByFile = TempFile .. '.none' }, 'ByFile')
eq(r[1].ok, false, '文件不在') eq(package.loaded.ByFile, M, '旧模块还在')
)LUA" },
		{ "重载多次", R"LUA(
local src = [[local M = { n = 0, log = {} }
local Log = M.log
function M.F() M.n = M.n + 1; Log[#Log + 1] = %d; return %d end
return M]]
def('Many', src:format(0, 0))
local M = require 'Many'
local log = M.log
local F = M.F
_G.Run = function() return F() end
M.F()
for i = 1, 20 do
  def('Many', src:format(i, i))
  reload('Many')
  eq(Run(), i, '第 ' .. i .. ' 次') eq(M.n, i + 1, '数据接着走') eq(#log, i + 1, '子表接着走')
end
collectgarbage() collectgarbage()
eq(M.F(), 20, '回收之后照常')
)LUA" },
	};

	FString GReloadTempFile;

	int WriteFileFn(lua_State* L)
	{
		size_t Size = 0;
		const char* Text = luaL_checklstring(L, 1, &Size);
		FFileHelper::SaveStringToFile(AgentPanelLuaImpl::FromUtf8(Text, Size), *GReloadTempFile, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		return 0;
	}

	/** reload_batch({模块名 = 文件}, 模块名...)：一批一起重载，回 { n, nodes, truncated, [i] = { ok, err, functions, changed, patched, tables } } */
	int ReloadBatchFn(lua_State* L)
	{
		const int Count = lua_gettop(L) - 1;
		lua_newtable(L);
		const int Out = lua_gettop(L);
		{
			AgentPanelLuaImpl::FLuaReloadBatch Batch(L);
			TArray<int32> Loaded;
			TArray<FString> Errors;
			for (int I = 1; I <= Count; ++I)
			{
				size_t Size = 0;
				const char* Text = lua_tolstring(L, I + 1, &Size);
				const FString Name = AgentPanelLuaImpl::FromUtf8(Text, Size);
				lua_getfield(L, 1, Text);
				const char* File = lua_tostring(L, -1);
				const FString FilePath = File != nullptr ? FString(UTF8_TO_TCHAR(File)) : FString();
				lua_pop(L, 1);
				FString Error;
				Loaded.Add(Batch.Load(Name, FilePath, Error));
				Errors.Add(Error);
			}
			Batch.Finish();
			for (int I = 0; I < Count; ++I)
			{
				lua_newtable(L);
				const bool bOk = Loaded[I] != INDEX_NONE;
				lua_pushboolean(L, bOk ? 1 : 0);
				lua_setfield(L, -2, "ok");
				if (!bOk)
				{
					AgentPanelLuaImpl::PushStr(L, Errors[I]);
					lua_setfield(L, -2, "err");
				}
				else
				{
					const AgentPanelLuaImpl::FReloadPatch& Patch = Batch.Patch(Loaded[I]);
					lua_pushinteger(L, Patch.Functions);
					lua_setfield(L, -2, "functions");
					lua_pushinteger(L, Patch.Changed);
					lua_setfield(L, -2, "changed");
					lua_pushinteger(L, Patch.Patched);
					lua_setfield(L, -2, "patched");
					lua_pushinteger(L, Patch.Tables);
					lua_setfield(L, -2, "tables");
				}
				lua_rawseti(L, Out, I + 1);
			}
			lua_pushinteger(L, Count);
			lua_setfield(L, Out, "n");
			lua_pushinteger(L, Batch.GetWalk().Nodes);
			lua_setfield(L, Out, "nodes");
			lua_pushboolean(L, Batch.GetWalk().bTruncated ? 1 : 0);
			lua_setfield(L, Out, "truncated");
		}
		// 批析构时栈回到建它之前：正好只剩结果表在最上面
		return 1;
	}

	/** 跑一个用例，通过返回空串 */
	FString RunCase(const FCase& InCase)
	{
		lua_State* L = luaL_newstate();
		if (L == nullptr)
		{
			return TEXT("建不了 lua_State");
		}
		luaL_openlibs(L);
		lua_register(L, "reload_batch", ReloadBatchFn);
		lua_register(L, "write_file", WriteFileFn);
		AgentPanelLuaImpl::PushStr(L, GReloadTempFile);
		lua_setglobal(L, "TempFile");
		FString Failed;
		if (luaL_dostring(L, GReloadPrelude) != LUA_OK || luaL_dostring(L, InCase.Script) != LUA_OK)
		{
			Failed = AgentPanelLuaImpl::PopError(L);
		}
		lua_close(L);
		return Failed;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUELinkLuaReloadTest, "UELink.Lua.Reload", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUELinkLuaReloadTest::RunTest(const FString& Parameters)
{
	using namespace AgentPanelLuaReloadTest;
	GReloadTempFile = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UELink/lua-reload-test.lua"));
	for (const FCase& Case : GReloadCases)
	{
		const FString Failed = RunCase(Case);
		if (!Failed.IsEmpty())
		{
			AddError(FString::Printf(TEXT("%s：%s"), UTF8_TO_TCHAR(Case.Name), *Failed));
		}
	}
	IFileManager::Get().Delete(*GReloadTempFile, /*RequireExists=*/false, /*EvenReadOnly=*/true, /*Quiet=*/true);
	return true;
}

#endif
