# GameTest 附录：历史写法、版本和迁移

[game-test.md](game-test.md)、[game-test-script.md](game-test-script.md)、[game-test-ref.md](game-test-ref.md) 只写**当前写法**（schemaVersion 5）。这里收着以前的写法、每样能力从哪个版本开始有、旧脚本怎么改，给看旧脚本、查报错 `*_old` / `*_removed`、对照面板兼容判断的人用。**写新脚本不用看这份**；面板 `ue_gametest look what=docs` 不打包它。

每一版具体改了什么见 `plugins/GameTest/CHANGELOG.md`。

## 1. 场景格式的版本

| schemaVersion | GameTest | 变化 |
| --- | --- | --- |
| 1 | 1.0 | 平铺步骤 + 字符串选择器，`click` / `type` 默认代码点击 |
| 2 | 1.1 | `click` / `type` 默认真实输入 + 自动等待（第 9 节） |
| 3 | 1.9–1.11 | 脚本化：块、变量、统一条件、表达式、守护、`invoke`、对象定位器、接口库 |
| 4 | 2.0 | 对象引用（类 + 唯一标识组）取代选择器和定位器 |
| 5 | 2.1 起 | 属性路径 v5（`@.X`、`@/部件:状态`、`@#Lua字段`） |

2.1.0 起只认 5，别的版本报 `schema_old`，**不迁移**（2.0 的「升级脚本」已删），按当前文档重写。

### 1.1 v3 → v5 改了什么

2.0.0（schemaVersion 4）、2.1.0（schemaVersion 5）改了脚本协议里定位、判断、操作对象的部分（下面的「第 N 节」指 game-test-script.md 当时的小节）：

- 场景只认 `schemaVersion: 5`，别的版本报 `schema_old`（不迁移，按新写法重写）。
- 属性路径是 v5（game-test-ref.md 3.1）：`@.X`、`@/部件.X`、`@/部件:状态`、`@#Lua字段`、`@item.X`、`@item#X`、`@:状态`；本文里的 `@self.X`、`@lua.X`、`:状态` 这些旧写法报 `path_old`（取值来源 `@pawn`、`@sub.X`、`@luaMod.X` 这类不是属性路径，不变）。
- 选择器字符串（`WBP_X:Root/Btn`、`$item>BtnClaim`）全部换成部件写法 `{"obj": 引用, "part": "部件名"}`（`selector_removed`）。
- 第 4.1 节按控件写的判断（`target` + `visible` / `text` / `field`…）换成 `{obj, prop, op, value}`（`cond_removed`），第 3 节的 `text(sel)` 这类函数换成 `prop(引用, "@/部件:状态")`（`expr_removed`）。
- 第 6 节 `invoke` → `obj.call`（`object` 改名 `obj`），`widget.close` / `widget.call` → `obj.close`，`find` → `obj.find`（`action_removed`）。
- 第 7 节对象定位器换成对象引用（`class` + `ident`），`objectKeys` → `identRules`，`object_not_found` / `object_ambiguous` 改名 `ref_not_found` / `ref_ambiguous`。
- `skipIf` 写 `{cond, also?, settleMs?, verify?, verifyTimeoutMs?}`；`set from` 的 `target` 是部件写法。

## 2. 旧写法 → 新写法（报错对照）

| 报错 | 旧写法 | 改成 |
| --- | --- | --- |
| `schema_old` | `schemaVersion` 不是 5 | 按当前文档重写 |
| `selector_removed` | 字符串选择器 `WBP_X:Root/Btn`、`$item>BtnClaim` | 部件写法 `{"obj": 引用, "part": "部件名"}` |
| `path_old` | `@self.X`、`@lua.X`、`@itemLua.X`、`@部件.X`、`@部件:状态`、开头的 `:状态` | `@.X`、`@#X`、`@item#X`、`@/部件.X`（按部件）或 `@.部件.X`（按属性）、`@/部件:状态`、`@:状态` |
| `cond_removed` | 条件 / `assert` / `skipIf` 里 `target` + `exists` / `visible` / `enabled` / `checked` / `selected` / `text` / `textContains` / `textLike` / `textMatches` / `image` / `count` / `number` / `field` / `onScreen`；`wait until=widget` / `widgetGone` | 对象判断 `{obj, prop, op, value}`（`@/部件:exists`、`@/部件:shown`、`@/部件:text`、`@.X`……）；`wait until=cond` 或 `obj.wait` |
| `expr_removed` | 表达式里 `text(sel)` `number(sel)` `visible(sel)` `enabled(sel)` `exists(sel)` `onScreen(sel)` `checked(sel)` `count(sel)` | `prop(引用, "@/部件:状态")`（数字用 `num(prop(…))`） |
| `action_removed` | `invoke`、`find`、`widget.close`、`widget.call` | `obj.call`（`object` 改名 `obj`）、`obj.find`、`obj.close` |
| `settings_old` | `_settings.json` 的 `itemKeys`、`objectKeys` | `identRules` |
| `blockers_removed` 等 | `_settings.json` 的 `blockers` | `guards`（第 5 节） |

错误码改名：`selector_missing` → `part_missing`，`object_not_found` / `object_ambiguous` → `ref_not_found` / `ref_ambiguous`；`migrate_todo` 随迁移一起删了。

## 3. 选择器（1.x 的 `target` 写法，现在只在录制内部用）


下面的选择器文本是 1.x 场景的 `target` 写法，2.0.0 起写进场景报 `selector_removed`。录制器录制期间仍按它记目标（挑条目标识、问人都按它），存盘时改写成对象引用（game-test-ref.md 第 8 节）。

| 写法 | 意思 |
| --- | --- |
| `屏名:路径` | 先按屏名挑屏，再走路径。屏名可以写 WBP 类名（去掉 `_C`）、控件名，或资源路径（`/Game/UI/Menu/WBP_MainMenu`），忽略大小写；`*` 表示任意屏 |
| `路径` | 不写屏名：在所有屏里找，多个命中算歧义 |
| `@句柄` | 之前 `find` 捕获的控件，不再重新解析 |
| `A>B` | `A` 落在一个嵌套的 WBP 实例（或列表条目）上，`B` 从**这个实例自己的**控件树根开始走。同一个通用按钮 WBP 用了十次也不会歧义，因为前面的父链已经唯一 |
| `容器/#类名#序号>B` | 没有 UMG 父面板、挂在某个控件 Slate 上的子界面（DynamicEntryBox 的条目、不是 UListView 的自定义列表、Lua 或 C++ 直接塞进 Slate 的 WBP）。快照把它们排在容器的 UMG 子控件后面，按 Slate 里的顺序数（1.2.0-beta.4 起） |
| `A>>Slate段` | 在 `A` 的 Slate 子树（包括它弹出的菜单窗口）里找纯 Slate 控件，如下拉框的选项、菜单行 |
| `>>Slate段` | 不挂在 UMG 上：在游戏窗口和它弹出的子窗口里找 |

路径段（用 `/` 分隔）：

| 段 | 意思 |
| --- | --- |
| `名字` | 设计器里起的控件名 |
| `#类名`、`#类名#序号` | 按类找；有多个同类时用序号 |
| `text=子串` | 按显示的文字找（受当前语言影响，能用名字就别用它） |
| `*` / `..` / `.` | 任一子节点 / 任一后代 / 就是这个屏本身（`WBP_Hud:.` 指整个屏） |
| `列表名[序号]` | ListView 族的第几个条目（从 0 数，只认已经生成出来的条目控件） |
| `列表名[属性=值]` | 数据项属性等于这个值的条目（比序号稳，列表顺序变了也不会点错） |
| `容器[条件,条件]` | 任意容器（ListView 族、格子和其他 UMG 面板、DynamicEntryBox、挂在 Slate 上的条目）里按**唯一标识**认条目（1.4.0 起），见下面「条目标识」 |

**条目标识**（1.4.0 起）：方括号里写 `字段=值`，多个条件用逗号连（都要满足）。不写来源时 ListView 族看条目的**数据对象**，别的容器看**条目控件自己**；要看别处写 `@来源`：

| 来源 | 读哪里 |
| --- | --- |
| `@item.路径` | ListView 条目的数据对象（ListView 的默认来源） |
| `@itemLua.路径` | 数据对象绑的 UnLua 实例表 |
| `@self.路径` | 条目控件自己的字段（非 ListView 容器的默认来源） |
| `@lua.路径` | 条目控件绑的 UnLua 实例表 |
| `@text=文字` | 条目里显示的文字 |
| `@row=行`、`@col=列` | 格子（UniformGridPanel、GridPanel）里的行列 |

路径可以用点进结构体（`Data.ItemId`），大小写不敏感；值按数字、字符串（忽略大小写）比较。只读字段（反射属性、Lua 表里的值），不调函数。按条件一个都找不到时报错并列出现有的值，找到多个时报错让你再加一个字段，**不退回按序号**。ListView 里命中的条目没生成（没滚到）时先滚出来再操作。

Slate 段写成 `类型[text=子串][序号]`（后两个可选），多段用 `/` 分隔，每段在上一段的任意深度里找。只认 Slate 类型名和文字，不认指针，跨次运行稳定。

例子：

| 场景 | 选择器 |
| --- | --- |
| 主菜单里的开始按钮 | `WBP_MainMenu:Root/Menu/BtnStart` |
| 开始按钮本身是嵌套的 WBP，点它里面真正接住点击的控件 | `WBP_MainMenu:Root/Menu/BtnStart>Root/HitArea` |
| 背包第 3 格的「使用」 | `WBP_Bag:Root/ItemList[2]>BtnUse` |
| 背包里 ItemId=1001 那格的「使用」 | `WBP_Bag:Root/ItemList[ItemId=1001]>BtnUse` |
| 设置页画质下拉里的「高」 | `WBP_Settings:Root/QualityCombo>>STableRow[text=高]` |
| 按资源路径指定屏 | `/Game/UI/Menu/WBP_MainMenu:Root/Menu/BtnStart` |

解析失败一律报错并给出候选，不做「取第一个匹配」。唯一的例外是带录制线索的步骤，见下面「按录制线索消歧」。写不准时用 `gt.inspect`（见「操作」）看光标下的控件该怎么写。

## 4. 1.x 的跳过条件和断言字段

条件（1.x 写法，和 `assert` 共用；写在同一个对象里都要成立）：

| 字段 | 说明 |
| --- | --- |
| `exists` / `visible` / `enabled` | 在不在、看不看得见、能不能点 |
| `text` / `textContains` | 文字完全一样 / 包含 |
| `textLike` | 文字「完全一样」或「忽略数字和标点后一样」。**不按包含比**：「已领取」包含「领取」，按包含比会把没领的当成领过了。按钮这类控件读它里面（和叠在它上面）的字 |
| `checked` | 勾选状态：UCheckBox，以及 CommonUI 可选中按钮的选中（GameTestCommonUI 模块，快照 state 的 `selected`）。自己拼的勾（一张图显隐）用 `visible` 看那张图，或用 `field` 看存状态的字段 |
| `field` + `equals` | 读控件所在 WBP 的字段：`@self.路径`（WBP 的 UPROPERTY）、`@lua.路径`（它的 UnLua 实例表）、`@item.路径` / `@itemLua.路径`（作为列表条目显示的数据对象和它的 Lua 表）。只读字段，不调函数 |
| `image` | UImage 当前贴图的资源名包含这段（勾是换图的项目） |
| `count`、`selected`、`selectedProperty`、`stateKey` + `equals` | 同 `assert` |
| `any` | `[条件对象, …]`，任一成立就算成立 |

配置字段：`target`（条件看的控件，省略 = 这一步自己的 `target`）、`also`（跳过时连后面几步一起跳过，0–20）、`settleMs`（稳住多久才下结论，默认 300，最多 10000）、`verify`（做完核对，默认开）、`verifyTimeoutMs`（核对等多久，默认 5000，最多 120000）、`by`（`auto` = 录制自动加的，给人看）。

1.x 的统一条件里按控件写的判断：

旧的条件对象（1.6 起的 `exists` / `visible` / `field` / `any` …）2.0.0 起报 `cond_removed`，改写成对象判断：

| 1.x | 写法 → 现在 |
| --- | --- |
| ~~界面在不在屏上~~（1.x） | `target`（界面选择器 `WBP_X:.`）+ `onScreen: true/false` → 2.1.0：`{obj, prop: "@:onScreen", op: "is", value}` |
| ~~控件~~（1.x） | `target` + `exists` / `visible` / `enabled` / `checked` / `selected` / `text` / `textContains` / `textLike` / `textMatches` / `image` / `count` → 2.1.0：`prop` 写 `@/部件:exists` / `@/部件:shown` / `@/部件:text`… |
| ~~文字里的数字、控件的字段~~（1.x） | `target` + `number` / `field` → 2.1.0：`prop` 写 `@/部件:text`（数字用 `expr: "num(prop(…)) > 3"`）/ `@.X` |

## 5. 阻挡界面（`blockers`）→ 守护

`blockers` 是**阻挡界面**：公告、新手引导、活动弹窗、断线重连这类不定时弹出、会挡住后面步骤的界面。运行期间（每 0.2 秒看一次）规则里的界面一出现在屏上就处理掉：

| 字段 | 说明 |
| --- | --- |
| `widget` | 类名（`WBP_Notice`，带不带 `_C` 都行）或资产路径（`/Game/UI/WBP_Notice`）；它的子类也算 |
| `action` | `close`（默认）：`RemoveFromParent`，直接挂在 Slate 上移不掉的再折叠；`call`：调这个界面上的无参函数 `function`（蓝图里的函数名，有返回值可以、有输入参数不行）；`command`：执行控制台指令 `command`（先交给本地玩家控制器，GM、作弊管理器上的 exec 都能走到，没有玩家控制器再交给引擎） |
| `delayMs` | 出现后过多久再处理，给打开动画留时间（默认 0，最多 60000） |
| `enabled` | `false` 时暂时不用这条 |
| `note` | 给人看的说明 |

- 正在等的那一步要操作的就是这个界面（选择器里写着它的类名）时不处理它：场景里明写了「点公告的确定」，就不该被规则抢先关掉。
- 同一个界面实例一次运行只处理一次；处理后 1 秒还在屏上，记一条 `ok: false`「处理后还在」，不反复处理。
- 每次处理都记进当时那一步结果的 `payload.blockers`（两步之间发生的记在下一步上）：`[{widget, rule, action, ok, message, note?}]`，同时写一行 LogGameTest。面板的步骤详情里显示「自动关掉了哪些阻挡界面」。
- 配置写错（缺字段、action 不认识）时整次运行不开始，报哪一条错了：规则没生效却照跑，弹窗挡住时只会看到一串莫名其妙的等待。

1.9.0 起读到 `_settings.json` 里只有 `blockers` 时一次性改写成 `guards`，原文件存成 `_settings.json.bak`（已存在就 `.bak.1`…）；文件写不了（只读、P4 没签出）时这次按改写后的跑，下次再试。`blockers` 和 `guards` 同时出现时报错。对照：

| `blockers[]` | `guards[]` |
| --- | --- |
| `widget: "WBP_X"` | `when: {"obj": {"class": "WBP_X"}, "prop": "@:onScreen", "op": "is", "value": true}`（2.1.0 起的路径写法） |
| `delayMs` | `when.settleMs` |
| `action: "close"` | `do: [{"action": "obj.close", "obj": {"class": "WBP_X"}, "how": [{"by": "remove"}]}]` |
| `action: "call"` + `function` | `do: [{"action": "obj.close", "obj": {"class": "WBP_X"}, "how": [{"by": "call", "function": "…"}]}]` |
| `action: "command"` + `command` | `do: [{"action": "console", "command": "…"}]` |
| `name` | `name`；`id` 按 `b1`、`b2` 补 |
| 处理同一实例只一次 | `cooldownMs` + 处理完核对 |

`payload.blockers` 不再写，改成 `payload.guards`。

## 6. 1.x 的条目规则、对象定位器

运行配置 `itemKeys`（1.4.0 起）是**条目怎么认**的规则：录制时点到这类条目先按它拼条件，见「列表、格子里的条目怎么认」。

对象定位器（schemaVersion 3）：

```json
{ "class": "BP_ShopNpc_C", "in": "world", "key": { "NpcId": 1001 }, "component": null, "near": null, "client": 0 }
```

| 字段 | 说明 |
| --- | --- |
| `class` | 类名（`BP_X_C`、`ANpc`、`U` / `A` 前缀可省）或路径；子类也算 |
| `in` | `world`（默认：关卡里的 Actor）/ `widgets`（屏上的界面）/ 来源路径（`@sub.UQuestSubsystem.ActiveQuests`：容器属性里的对象）/ `all`（`TObjectIterator`，最后才用） |
| `key` | `{路径: 值}`，都要等于（`$var`、表达式可用）；路径同第 4.3 节，Lua 字段写 `@lua.id` |
| `component` | 在找到的 Actor 上再取组件（类名或名字） |
| `near` | `[x, y, z]` 或 `$var` 或 `@pawn`：多个时取最近的 |

- 解析：按 `in` + `class` 找候选，按 `key` 过滤。0 个：等到超时（受步骤的 `timeoutMs`）。1 个：用它。多个：有 `near` 取最近；没 `key` 取**第一个**（排序固定：关卡里放的在前，再按名字），报告标 `byFirst: true`；有 `key` 还多个报 `object_ambiguous`，列出每个候选的标识值。
- `_settings.json` 的 `objectKeys: [{class, by: [路径…]}]`：抓这一类时默认勾这些。
- 报告：`payload.object: {name?, class, picked, by, byFirst?}`。

## 7. `invoke`（1.x 的调函数）

```json
{ "action": "invoke", "object": "@sub.UQuestSubsystem", "function": "AcceptQuest",
  "args": { "QuestId": "$questId", "bForce": false }, "saveAs": "ok", "expect": { "equals": true } }
```

- `object`：第 4.3 节的来源、`{"target": "WBP_Bag:."}`（界面）、`{"$obj": "名字"}`、`$var`、`@luaMod.路径`（模块表，`function` 是模块上的函数）、`@lua` 配 `target`（界面绑的 Lua 实例）。省略 `object` 且 `function` 写成 `类名.函数` 时调静态函数（蓝图函数库、`static UFUNCTION`）。
- 能调的：`BlueprintCallable`、`BlueprintPure`、`Exec`（含 CheatManager）UFUNCTION；Lua 表上的函数（`_settings.json` `allowLuaInvoke`，默认 true）。私有、`DevelopmentOnly` 在 Shipping、编辑器专用函数在游戏进程里报 `fn_not_callable`。
- `WorldContextObject` / `meta=(WorldContext=…)` 参数自动填当前世界。
- `args` 按参数名给（Lua 函数按顺序，也可以给数组）。参数类型：

| 类型 | 写法 |
| --- | --- |
| bool / 整数 / 浮点 / FString / FName / FText | JSON 值或表达式 |
| 枚举 | `"EQuestType::Main"` 或 `"Main"` 或整数 |
| 结构体（字段都可构造：FVector、FRotator、FVector2D、FLinearColor、FColor、FTransform、FGameplayTag、FGameplayTagContainer、项目 USTRUCT） | JSON 对象（`FJsonObjectConverter`）或引擎文本 `"(X=1,Y=2,Z=3)"`（`ImportText`）；FGameplayTag 写 `"Tag.A.B"` |
| 数组 / Set / Map（元素是上面这些） | JSON 数组 / 对象 |
| 资产、类、软引用 | 路径字符串（`/Game/…`），类写类名或路径 |
| UObject（Actor、组件、界面、数据对象） | 只能是能重新找到的：`{"$obj": "名字"}`、`$var`（这次运行里拿到的对象）、`{"target": "…"}`（界面 / 控件）、`@来源` |
| 委托、接口（`TScriptInterface`）、原始指针、`out` 的复杂引用 | 不支持：`gt.vars` 里标 `callable: false` + `why` |

- 返回：`saveAs` 存返回值；有输出参数时存成 `{ReturnValue, 参数名…}`。`expect` 是统一条件，对返回值判断（判断里不写 `target` / `value` 时就是看返回值本身）。
- 报告：`payload.invoke: {object, function, args, returned, ms}`（值超长截到 500 字）。
- 实现：参数打包和 `ProcessEvent` 复用 UELink 调函数（`ue.call`）同一份代码。

## 8. 项目接口（2.9.0 起停用）

2.9.0 起不再认项目接口：不许为了测试专门写 C++ / Lua 接口（`Source/**/GameTestApi`、`GameTestApi/*.lua`），测试调项目实际的业务接口（用户 2026-11-28 定）。

- 编辑器启动、编译后不再自动扫 C++ 项目接口；`gt.api.scan` 只留给面板迁移时列出旧接口。
- 场景根的 `_api.json` 里还有接口时，`gt.api` 的 `loadError` 说明已停用、怎么改；脚本里调 `项目.*` 接口报 `api_missing`。
- 改法：能用 GM 的用「执行 GM」；业务对象上的函数用「对象调用」（`obj.do`）；都不行再写节点内 Lua（`lua`）或面板函数库（`luafn`）。面板 UE 插件的「迁出测试接口」把旧的 Lua 接口搬进函数库。

## 9. 1.1.0 升级到 schemaVersion 2

1.1.0 把场景格式升到 `schemaVersion: 2`，旧文件不用改：

| 内容 | 处理 |
| --- | --- |
| `schemaVersion: 1` 的文件 | 照常能跑。读进来时没写 `via` 的 `click` / `type` 自动补上 `via: "code"`（只改内存，不改文件），行为和以前一样；旧选择器全部有效（新语法是超集） |
| 想让旧场景改用真实点击、真实打字 | 整份换：把 `schemaVersion` 改成 2，并去掉步骤里的 `via: "code"`。只换几步：保持 1，在那几步上写 `via: "pointer"`（click）或 `via: "keys"`（type），写了 `via` 的步骤不会被补。真实点击会检查遮挡和禁用，以前「被挡住也点成功」的步骤可能会失败，这暴露的正是真实玩家会遇到的问题 |
| 新录的、新写的 | `schemaVersion: 2`，`click` / `type` 默认真实输入 + 自动等待；确实要绕过遮挡做准备工作时单步写 `via: "code"` |
| 以前录成坐标的场景（`input.cursor` + `key`） | 照常能回放；想换成控件步骤就用 1.1.0 重新录一遍 |
| 以前录的 UI 操作之间的 `wait seconds` | 照常执行；v2 的 UI 动作自己会等，可以删掉 |

旧版插件遇到 `schemaVersion: 2` 的文件会报「schemaVersion 高于本插件支持的版本」并拒绝运行，不会跑错。

## 10. 各能力从哪个版本开始有

脚本（game-test-script.md）：

- GameTest 1.9.0：本文全部（GameTestEditor 模块里的 `_api.json` 扫描、`gt.widgets` 读资产也在 1.9.0）。
- 需要 UELink ≥ 2.12.0（调函数复用 `ue.call` 的参数打包，读 Lua 模块、调 Lua 函数、看 Lua 报错用 UELink 的操作）。
- 面板 UE 插件按 `gt.health.version` 判断：低于 1.9.0 时编辑页只读、提示升级。
- GameTest 2.0.0：对象引用（schemaVersion 4），见 [game-test-ref.md](game-test-ref.md)。
- GameTest 2.3.0：`gm.run`、`hooks`（附带 GM）、接口 `Gm.Run` / `Gm.Lua`、记录的 `warn` 和报告的 `warned`。面板低于 2.3.0 时「执行 GM」节点和附带 GM 只能编辑、提示升级后再跑。
- GameTest 2.9.0：`obj.do`（对象调用）、`lua` / `luafn`（节点内 Lua、函数库），项目接口停用。面板低于 2.9.0 时这三种节点只能编辑、提示升级后再跑。
- GameTest 1.10.0：`gt.pick`、`gt.watch`（从游戏里抓控件、此刻的结果实时推送）；`gt.inspect` 多 `widgetClass`、`kind`、`rect`、`screen`、`screenClass`。低于 1.10.0 时面板的「从游戏里抓」提示升级，条件的此刻结果退回「现在核对」问一次。

对象引用（game-test-ref.md）：

- GameTest 2.11.0：按规则选控件（1.1）：`in: screen` 收列表 / DynamicEntryBox 的条目控件和普通控件，`in: {obj: 界面}` 找界面里面的控件，普通控件类默认在屏上找。
- GameTest 2.0.0：本文全部（实现和本文不同的地方已在对应小节写明：`obj.close` 的 `click` 只做代码点击、关闭方式同步做一次再跨帧核对、`gt.highlight` 不避开截图、`gt.props` 没有 `changing`、`gt.tree` 和引用的 `client` 没做、skipIf 不再自动把没生成的列表条目滚出来）。需要 UELink ≥ 2.12.0（不变）。
- GameTest 2.1.6：`ident` 条件组（3.5）、判断项 `not`、路径里的函数带常量参数（3.1）、`gt.props` 的 `functions` 给带参数的 `path` 和 `args`。
- GameTest 2.1.4：`gt.props` 的 `class` 模式给默认值。
- GameTest 2.4.0：`gt.classes` 的 `all: true` 整表。
- GameTest 2.1.3：`gt.classes` 的 Lua 按目录列（`dir`、`dirs`）；`gt.props` 收 `path`、`class` 给资产路径时加载蓝图；`gt.resolve` 候选带 `path`。
- GameTest 2.1.0：schemaVersion 5（属性路径 v5，3.1；旧写法报 `path_old`，不迁移）、引用的 `in` 数组 / `lua` / `class: "lua:…"`、`objects` 收来源字符串和中文名、`{"$obj": 名}` 当引用、`gt.classes`、`gt.step objects`、`obj.call each`、`gt.vars` 的 `objectClass`、`gt.props` 的 `cat`。
- 面板 UE 插件按 `gt.health.version` 判断：低于 2.1.0 时编辑页只读、提示升级 GameTest；脚本不是 v5 时提示按新写法重写。

其他（面板据此判断旧版缺什么）：

- 1.2.0：失败证据、批量运行、运行历史、运行配置 `_settings.json`（beta.6）、`clickVia`（beta.7）
- 1.3.0：`move`、录制工具栏和 Alt+数字；1.3.2：录制截图、按钮上的字
- 1.7.0：`skipIf`；1.10.0：录制 `group` / `insert`、Alt+6 / Alt+7、`gt.pick` / `gt.watch`；1.11.0：录编辑器操作 `editor.*`；1.11.3：`max` / `timeoutMs` 写 0 = 不限
- 2.5.0：PIE 默认开进选中的视口、`pieWindow`
- 2.6.0：步骤 `title`；2.7.0：收尾段 `teardown`；2.8.0：三段（界面上 2026-11-30 前叫执行前 / 执行 / 执行后，现在叫预备 / 开始 / 结束）、`outcome: blocked`
- 2.10.0：`pie` 自动管 PIE、`pie.ensure`、`events.watch`、`failFast`、判断 `at`、`through`、`to` 写段名、`outcome: aborted`、环境事件
- 2.11.0：按规则选屏上控件（game-test-ref.md 1.1）；2.12.0：运行配置 `overlay`（画面上标出步骤和点击）
- 2.15.0：块上和脚本顶层的 `timeScale`、报告每步 `timing`；改了两个默认：步间隔 `stepDelayMs` 只停在看得见的动作后面（以前每步都停）、读代码值的条件（`value` / `expr` / `api`）没写 `settleMs` / `elseSettleMs` 时是 0（以前 300 / 1000）。旧脚本里为了凑节奏写的 `wait until=seconds` 可以删；依赖「每步都隔 1 秒」才过的脚本，在要等的地方写 `obj.wait` / `wait until=cond`，或给条件写 `settleMs`。事件录像带：`events.watch` 加 `track`、`luaFn`、`keep`、`contract`，`log` 可写对象按 `键=值` / 正则拆字段，委托参数进 `data`；新动作 `events.wait`、`events.expect`，来源 `@e`，守护 `on`，判断 `{event}`，失败类别 `missed_transient`，场景根 `_events.json`。行为变化：GameTest / UELink / AgentPanel 自己的日志不再算进 `log`（以前挂监听时打的那行会让计数多 1，为抵掉它写的「基线变量」要删掉）；`@events.<as>.seq` 只含录像带里还留着的（超过 `keep` 的被挤掉，以前固定 500）；引用 `{"lua": 路径}` 按路径取 Lua 对象、`obj` 字段和来源字符串认 `:Fn(参数)`、`lua:` 模块名认 `/a/b/c`、Lua 节点改全局表的 `lua_global_write` / `globalsTouched`（链式取对象要 UELink 2.26.0）
- 2.21.0：人为停止的运行 `outcome: aborted` + `cancelled: true`，不自动重跑、历史和批量不算失败（以前算一次失败，会被 `rerunOnFail` 重跑）；报告没写成时带 `reportError`；产物目录名改成 `<名字>[-<行>]-<UTC 时间>-<序号>`（以前是 `<名字>-<UTC 时间>`，同一秒的几次会撞）；旧 run 目录和 `responses/` 按份数自动清理
- 2.21.0：`onFail: retry` 重做通过的算通过，被取代的失败带 `superseded`、报告带 `retried`（以前重做通过了整次仍是 `failed`，还会触发 `rerunOnFail`）
