# GameTest 配方

常见测试片段，**照抄改名字就能用**。每个配方一个意图，JSON 都是当前写法（schemaVersion 5）；类名、部件名、属性路径换成项目里真实的（面板 `ue_gametest look what=screen / widgets / props / vars` 查出来的），不要猜。
字段的完整说明见 [game-test.md](game-test.md)、[game-test-script.md](game-test-script.md)、[game-test-ref.md](game-test-ref.md)。

加新配方：一个 `##` 一个配方，标题写「做什么」，先一两句什么时候用，再一段 JSON，最后最多三条要点。新动作（截图对比、性能段、乱点……）上线时在这里加对应的配方。

## 点按钮等界面出现

点了按钮要等新界面出来再往下走。`click` 自己会等按钮可点，不用在前面加等待；等新界面写一步 `obj.wait`。

```json
{ "id": "s1", "action": "click", "target": { "obj": "main", "part": "BtnBag" }, "title": "点背包按钮" },
{ "id": "s2", "action": "obj.wait", "obj": "bag", "prop": "@:onScreen", "op": "is", "value": true, "title": "等背包打开" }
```

- `bag` 写在顶层 `objects`：`"bag": { "class": "WBP_Bag" }`。
- 不写 `wait seconds`；等多久由步骤 `timeoutMs` / 运行配置定，默认一直等到「停止」。

## 列表里点某一条

按条目数据认（Id、配置行），不按第几个。没滚到的条目会自动滚出来。

```json
"objects": {
  "bag": { "class": "WBP_Bag" },
  "sword": { "class": "WBP_BagEntry", "in": { "obj": "bag", "part": "ItemList" },
             "ident": [ { "prop": "@item.Data.ItemId", "op": "eq", "value": "$itemId" } ] }
},
"steps": [
  { "id": "s1", "action": "click", "target": { "obj": "sword", "part": "BtnUse" }, "title": "点铁剑的使用" }
]
```

- 数据对象绑了 Lua 的用 `@item#cfgId`；条目控件自己绑了 Lua 的用 `@#cfgId`。
- 没有数据对象、只能看字：`{ "prop": "@/TxtName:text", "op": "eq", "value": "铁剑" }`。

## 点弹窗里文字是「确定」的按钮

运行时生成、没有设计器名字的按钮，按类 + 在哪个界面里 + 文字认。

```json
{ "id": "s3", "action": "click", "title": "确认使用",
  "target": { "class": "Button", "in": { "obj": { "class": "WBP_Confirm" } },
              "ident": [ { "prop": "@:text", "op": "eq", "value": "确定" } ] } }
```

- 有部件名就直接写部件：`{ "obj": "confirm", "part": "BtnOk" }`。

## 拖摇杆、触控面板（触屏界面）

触屏游戏的摇杆、触控面板常常只实现了触摸委托（`OnTouchStarted` / `Moved` / `Ended`），鼠标拖了没反应、事件落到游戏视口。写 `via: "touch"` 用手指拖。

```json
{ "id": "s4", "action": "drag", "via": "touch", "target": { "obj": "hud", "part": "TouchPanel" },
  "at": [0.5, 0.5], "by": [0.15, 0], "title": "手指往右划" },
{ "id": "s5", "action": "drag", "via": "touch", "target": { "obj": "hud", "part": "Joystick" },
  "by": [0, -0.08], "holdMs": 3000, "title": "摇杆往前推 3 秒" },
{ "id": "s6", "action": "click", "via": "touch", "target": { "obj": "hud", "part": "BtnCharge" },
  "holdMs": 1500, "title": "长按蓄力" },
{ "id": "s7", "action": "drag", "via": "touch", "target": { "obj": "hud", "part": "Btn_Clink" },
  "by": [-0.12, 0], "pressMs": 300, "durationMs": 250, "holdMs": 100, "title": "长按按钮再拖到左边轨道" },
{ "id": "s8", "action": "wait", "until": "cond", "cond": { "obj": "game", "prop": "@#Gesture", "op": "ne", "value": "None" }, "title": "等出杯被收到" }
```

- 整个项目都是触屏操作时，运行配置写 `"clickVia": "touch"`，`click` 和 `drag` 不写 `via` 也用触摸。
- 结果里 `handler` 是接住触摸按下的控件，不是目标就会失败；只支持一根手指。
- 摇杆：`by` 定方向和幅度，`holdMs` 定推多久；要看滑动速度的写 `durationMs`（从起点移到终点花多久）；要先长按才能拖的按钮写 `pressMs`。
- 从按钮上按下（`target` 写按钮），不要写整屏的触控层：触控层的中心不一定在按钮上。按下被游戏视口接住不算失败（触摸交给游戏自己的触摸输入），拖完一定跟一步等效果的断言。

## 不定时弹出的界面（引导、公告、断线重连）

写成守护，不在主流程里到处插「有就关掉」。全局的写在 `_settings.json` 的 `guards`，只这份脚本要的写在顶层 `guards`。

```json
"guards": [
  { "id": "g1", "name": "登录公告",
    "when": { "obj": { "class": "WBP_Notice" }, "prop": "@:onScreen", "op": "is", "value": true },
    "do": [ { "action": "obj.close", "obj": { "class": "WBP_Notice" } } ] }
]
```

- `do` 里也可以 `call` 公共库（`common/界面/翻完引导`）。
- 正在操作的那一步的目标就在这个界面里时守护不触发（`unlessStepTargets`，默认开）。

## 等到某个状态（数据刷新、动画、加载）

等的就是那件事本身，条件写成它，不写秒数。

```json
{ "id": "s4", "action": "wait", "until": "cond", "title": "等第 2 回合结算",
  "cond": { "value": "@luaMod.Game.Clink.ClinkMgr.Inst:GetRoundResult(2)", "ne": "" } },
{ "id": "s5", "action": "api", "api": "Wait.Loading", "title": "等地图加载完" }
```

- 按具体那一次等（第 2 回合），不按累计数（结算 ≥ 2 次）。
- 界面刚打开数据会晚到：判断加 `"settleMs": 500`（稳住多久才算）。

## 同一时刻的几项检查合成一步

数据和界面两头看，写一个 `assert`。失败时报告的 `payload.cond` 照样列出每一项的实际值。

```json
{ "id": "s6", "action": "assert", "title": "金币到账、按钮变灰",
  "cond": { "all": [
    { "expr": "@ps.Gold >= $gold0 + 500" },
    { "obj": "today", "prop": "@/BtnClaim:enabled", "op": "is", "value": false },
    { "expr": "len(Log.Errors()) == 0" }
  ] } }
```

## 调接口顺带判断

调函数拿返回值只为了马上判断，直接写 `expect`，不 `saveAs` 再加一步 `assert`。

```json
{ "id": "s7", "action": "obj.call", "obj": "@sub.QuestSubsystem", "function": "GetQuestState",
  "args": { "QuestId": "$questId" }, "expect": { "equals": "Finished" }, "title": "任务已完成" }
```

## 某段逻辑真的跑了（盯事件）

点了按钮后某个委托有没有触发、Lua 有没有打某行日志，用 `events.watch` 记下来再等 / 断言，不去翻日志猜。**监听挂在触发之前**。

```json
{ "id": "w1", "action": "events.watch", "obj": "@sub.QuestSubsystem", "events": ["OnQuestFinished"],
  "log": ["LogQuest: finish"], "as": "quest", "title": "开始记任务完成事件" },
{ "id": "s8", "action": "click", "target": { "obj": "quest", "part": "BtnSubmit" }, "title": "点提交" },
{ "id": "s9", "action": "events.wait", "watch": "quest", "name": ["OnQuestFinished", "LogQuest: finish"], "title": "等任务完成" },
{ "id": "s10", "action": "events.expect", "watch": "quest", "count": { "name": "OnQuestFinished", "equals": 1 }, "title": "只完成了一次" }
```

- 委托的参数、日志里的 `键=值` 都进 `data`，按数据等：`"match": "@e.data.QuestId == 1001"`（日志写 `{"has": "LogQuest: finish", "name": "finish", "fields": "kv"}`）。
- 按顺序发生：`events.expect` 写 `"seq": ["OnQuestAccepted", "OnQuestFinished"]`；不该发生：`"none": ["OnQuestFailed"]`。

## 只停留一小会的状态（瞬态、同一帧就绪）

几秒就过去的状态（碰杯的 Opening、倒计时窗口、同一帧的就绪）不要用 `wait` 去轮询：步间隔、稳住的几百毫秒里它就过去了。先挂录像带盯着这个值，再从录像带里找——等待开始前变过的也算。

```json
{ "id": "w1", "action": "events.watch", "as": "clink", "title": "盯碰杯阶段",
  "track": [ { "name": "phase", "value": "@luaMod.Game.Clink.ClinkMgr.Inst.Phase" } ],
  "log": [ { "has": "ClinkState", "name": "state", "fields": "kv" } ] },
{ "id": "s3", "action": "click", "target": "BtnClink", "title": "点碰杯" },
{ "id": "s4", "action": "events.wait", "watch": "clink", "name": "phase", "match": "@e.data.to == 'Opening'", "from": "step:s3", "title": "等到 Opening（早就到了也算）" },
{ "id": "s5", "action": "events.wait", "watch": "clink", "seq": [
    { "name": "phase", "match": "@e.data.to == 'Raise'" },
    { "name": "state", "match": "@e.data.State == 'PlayGame'" } ], "title": "按顺序进到 Raise、PlayGame" }
```

- 回包 `earlyMs` 是事件比这一步开始早了多少；失败分诊是 `missed_transient` 时说明状态出现过只是没看着，**不要加大 timeoutMs**。
- 纯 Lua 的状态机没有日志、没有委托时盯函数调用：`"luaFn": ["Game.Clink.ClinkMgr:SetPhase"]`，`@e.data.args[1]` 是第一个参数。
- 事件来了要马上操作（Opening 里点「举杯」）：守护写 `on`，见下一条。

## 事件来了马上做（守护 on）

```json
"guards": [
  { "id": "raise", "on": { "event": "clink", "name": "phase", "match": "@e.data.to == 'Opening'" },
    "do": [ { "action": "click", "target": "BtnRaise" } ], "after": "skip" }
]
```

- 每条事件触发一次（守护自己的游标），默认不冷却、不限次数；`do` 下一帧执行。
- 事件名、字段写进场景根的 `_events.json` 并在 `events.watch` 写 `contract`，写错名字 validate 就报出来。

## 断言对象在某个位置

摆位、传送、走路之后直接断言实际坐标。

```json
{ "id": "s10", "action": "assert", "title": "玩家站到了 NPC 旁边",
  "cond": { "at": { "obj": "@pawn", "point": [1200, -340, 88], "tol": 50, "axes": "xy" } } }
```

## 三段骨架

预备准备环境 + 只读的前置检测，开始按玩家流程走，结束收拾现场。游戏（PIE）GameTest 自动开，不写 `pie.start`。

```json
{
  "kind": "gametest-scenario", "schemaVersion": 5, "name": "背包使用道具",
  "params": { "itemId": { "default": 1001, "type": "int", "note": "要用的道具 Id" } },
  "setup": [
    { "id": "prep", "action": "group", "title": "准备环境", "do": [
      { "id": "p1", "action": "call", "script": "common/地图/进入主城并等就绪", "title": "进主城" },
      { "id": "p2", "action": "gm.run", "gm": { "kind": "custom", "name": "add-item" }, "args": { "ItemId": "$itemId" }, "title": "发道具" } ] },
    { "id": "check", "action": "group", "title": "前置检测", "do": [
      { "id": "c1", "action": "assert", "cond": { "api": "DataTable.Field", "args": { "table": "/Game/Data/DT_Item", "row": "$itemId", "field": "Usable" }, "equals": true }, "title": "查道具能用" } ] }
  ],
  "steps": [ "… 打开背包、点道具、确认、检查结果 …" ],
  "teardown": [ { "id": "t1", "action": "obj.close", "obj": { "class": "WBP_Bag" }, "title": "关背包" } ]
}
```

- 预备里的检测不过 = 前置不满足（`outcome: blocked`），开始段不跑；不在预备里「修」配置。
- 结束段在通过、失败、停止后都跑，失败只记警告；里面的步骤要能在任何中途状态下执行。

## 公共库：进地图并等就绪

和被测功能无关、别的测试也会走的一段，放进场景根 `common/<功能>/`，用 `call` 调。库脚本把自己要等的就绪条件写在顶层 `pie.readyWhen`。

```json
{
  "kind": "gametest-scenario", "schemaVersion": 5, "name": "进主城并等就绪",
  "_note": "前提：游戏在跑（任意地图）；结束时：主城加载完、玩家可操作",
  "params": { "map": { "default": "/Game/Maps/MainCity", "type": "string" } },
  "pie": { "readyWhen": { "obj": { "class": "WBP_HUD" }, "prop": "@:onScreen", "op": "is", "value": true } },
  "steps": [
    { "id": "l1", "action": "api", "api": "World.Open", "args": { "map": "$map" }, "title": "切到主城" },
    { "id": "l2", "action": "obj.wait", "obj": { "class": "WBP_Loading" }, "prop": "@:exists", "op": "is", "value": false, "title": "等 Loading 消失" },
    { "id": "l3", "action": "assert", "cond": { "expr": "Object.IsValid(Player.Pawn())" }, "title": "玩家已生成" }
  ]
}
```

## 翻页数不固定

`loop until` + `max` 兜底，条件挑「最后一页才出现」的状态。

```json
{ "id": "lp1", "action": "loop", "title": "翻到最后一页", "max": 20,
  "until": { "obj": "book", "prop": "@/BtnNext:enabled", "op": "is", "value": false },
  "do": [ { "id": "lp1a", "action": "click", "target": { "obj": "book", "part": "BtnNext" }, "title": "下一页" } ] }
```

## 逐条检查列表

```json
{ "id": "lp2", "action": "loop", "title": "每条任务都显示了名字",
  "each": { "obj": "tracker", "part": "QuestList" }, "as": "q", "max": 50,
  "do": [ { "id": "lp2a", "action": "assert", "title": "名字不为空",
            "cond": { "obj": "$q", "prop": "@/TxtName:text", "op": "ne", "value": "" } } ] }
```

## 准备状态：执行 GM、对象调用

准备状态（发道具、改等级、跳任务）按这个顺序选：已有 GM → 对象上的业务接口 → 最后才写 Lua。被测的操作本身不这样做，按玩家流程走界面。

```json
{ "id": "p3", "action": "gm.run", "gm": { "kind": "custom", "name": "quest-jump" }, "args": { "QuestId": "$questId", "Step": 3 }, "title": "任务跳到第 3 步" },
{ "id": "p4", "action": "obj.do", "obj": "BagMgr", "title": "发两件测试道具", "ops": [
  { "kind": "call", "function": "AddItem", "args": { "ItemId": "$itemId", "Count": 2 } },
  { "kind": "get", "prop": "@.ItemCount", "saveAs": "count0" } ] }
```

- `gm.run` 的 `run`、`obj.do` 的 `run` 由面板存盘时展开，不手写。

## 拿到 Lua 框架自己 new 的对象（子模块、门面、测试接口）

`lua:模块` 按类找不到（元表不在 `package.loaded`）时，按游戏里取它的那条链写成 `{"lua": 路径}`，再 `obj.call` 调它的接口。不要往游戏全局表里注入辅助函数。

```json
"objects": { "ti": { "lua": "@luaG._SP.ModuleManager.CurrentModule:GetSubModule('ClinkGlasses'):GetTestInterface()" } },
{ "id": "p6", "action": "obj.find", "obj": "ti", "saveAs": "ti", "title": "拿测试接口" },
{ "id": "p7", "action": "obj.call", "obj": "$ti", "function": "Debug_GetState", "saveAs": "st", "title": "读玩法状态" },
{ "id": "c1", "action": "assert", "cond": { "value": "$st.State", "equals": "PlayGame" } }
```

- 链上的 `:Fn('参数')` 和条件里的写法一样；需要 UELink ≥ 2.26.0（旧版报「先升级 UELink」）。
- `obj.find` 存进变量后整次运行用同一个对象；不存就每次用到时现取。
- 条件里直接写 `"$ti:Debug_GetState().State"` 也行，但要 `_settings.json` 开 `allowLuaInCond`。

## 写一小段 Lua（最后手段）

GM 和对象调用都做不到时才写。代码存在脚本里，不建 .lua 文件。

```json
{ "id": "q1", "action": "lua", "title": "取任务状态", "args": { "questId": "$questId" },
  "code": "local Quest = require('Game.Quest.QuestMgr')\nreturn Quest.GetState(questId)",
  "saveAs": "state", "expect": { "equals": "Doing" } }
```

## 固定随机结果

抽卡、掉落这类：开头固定种子，或用 GM 把结果定死；检查只看数量和范围，不比具体值。

```json
{ "id": "p5", "action": "api", "api": "Random.Seed", "args": { "n": 42 }, "title": "固定随机种子" }
```

## 收尾：先判断再退出

收尾段要能在任何中途状态下跑：先看玩法还在不在，在才退出。

```json
"teardown": [
  { "id": "t1", "action": "if", "title": "还在玩法里就退出",
    "cond": { "obj": { "class": "WBP_ClinkPanel" }, "prop": "@:onScreen", "op": "is", "value": true },
    "then": [ { "id": "t1a", "action": "obj.close", "obj": { "class": "WBP_ClinkPanel" }, "title": "关碰杯界面" } ] }
]
```

## 已达成就跳过

点开关、领奖励这类「已经是那个样子再点反而坏事」的步骤，加 `skipIf`。

```json
{ "id": "s11", "action": "click", "target": { "obj": "reward", "part": "BtnClaim" }, "title": "领奖励",
  "skipIf": { "cond": { "obj": "reward", "prop": "@/BtnClaim:text", "op": "eq", "value": "已领取" }, "also": 1 } }
```

## 测编辑器里的操作

只测编辑器工具（资源编辑器按钮、编译保存），不开 PIE：脚本顶层 `"pie": "none"`。

```json
{ "id": "e1", "action": "editor.open", "asset": "/Game/UI/WBP_Shop", "title": "打开商店蓝图" },
{ "id": "e2", "action": "editor.compile", "asset": "/Game/UI/WBP_Shop", "title": "编译" },
{ "id": "e3", "action": "editor.assert", "asset": "/Game/UI/WBP_Shop", "check": "compiled", "title": "编译通过" }
```

## 新界面乱点一遍

新界面、大改过的界面先乱点一遍找「点着点着就报错 / 卡死 / 退不出」的问题，不用先写流程。会花钱、删东西、退出游戏的按钮默认不点，项目里别的危险按钮写进 `deny`。

```json
{ "id": "x1", "action": "explore", "in": { "obj": "shop" }, "clicks": 40, "deny": ["分享", "邀请"], "title": "商店里乱点 40 下" }
```

- 失败时结果的 `repro.steps` 就是复现步骤，面板「存成脚本」一键另存；同一个 `seed` 点的顺序一样。
- 游戏的返回键不是 Esc 时写 `backKey`（PIE 里没人接住的 Esc 会停止 PIE）；没有返回键写 `"backKey": ""`。
- 只想收集问题不想这一步失败：`"failOnProblem": false, "stopOnProblem": false, "saveAs": "x"`，后面 `assert` 判 `len($x.problems) == 0`。
