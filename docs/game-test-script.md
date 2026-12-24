# GameTest 脚本

GameTest 脚本的**协议**：场景结构（三段、收尾）、块（如果 / 循环 / 调用 / 变量）、表达式、统一条件、守护、调函数、Lua 节点、接口库、运行配置、脚本相关的 `/rpc` 操作和错误码。
GameTest（C++）、面板 UE 插件（`agent-plugins` 的 `ue/`：编辑页、流程图、Agent 工具和技能）都按这份实现；改字段先改这里。
对象引用、部件、属性路径和判断项见 [game-test-ref.md](game-test-ref.md)；动作清单、UI 动作的执行、录制见 [game-test.md](game-test.md)。只写当前写法（schemaVersion 5），历史写法和迁移见 [game-test-history.md](game-test-history.md)。

## 1. 场景文件

```json
{
  "kind": "gametest-scenario",
  "schemaVersion": 5,
  "name": "每日福利",
  "tags": ["daily"],
  "params": { "account": { "default": "qa_01", "type": "string", "note": "登录用的账号" } },
  "vars": { "skipped": 0 },
  "objects": { "shopNpc": { "class": "BP_ShopNpc_C", "ident": [ { "prop": "@.NpcId", "op": "eq", "value": 1001 } ] } },
  "guards": [ { "id": "g1", "name": "新手引导出现", "when": { "obj": { "class": "WBP_Guide" }, "prop": "@:onScreen", "op": "is", "value": true },
                "do": [ { "action": "call", "script": "common/翻完引导" } ] } ],
  "setup": [ … ],
  "steps": [ … ],
  "teardown": [ … ]
}
```

| 字段 | 说明 |
| --- | --- |
| `schemaVersion` | `5`。别的版本报 `schema_old`；比支持的高就拒绝并提示升级 |
| `params` | 参数：`{名字: {default, type?, note?}}`。`type`：`string` / `int` / `float` / `bool` / `vector` / `object` / `any`（默认按 `default` 推断）。`gt.run params` 和 `call with` 传入 |
| `vars` | 脚本变量初值：`{名字: 值}` |
| `objects` | 对象引用：`{名字: 引用}`（game-test-ref.md 第 1、6 节） |
| `guards` | 本脚本的守护（第 5 节） |
| `setup`、`steps` | 步骤数组；`steps` 是主流程 |
| `teardown` | 收尾段，步骤数组。主流程跑完、中途失败（含守护处理不掉、`return`）、第一次按「停止」都会接着跑它，用来退出玩法、关界面、恢复状态，免得这一份失败把批量里后面几份带崩。规则见 1.3 节 |

**步骤 id**：每个步骤（含块里的）可以有 `id`（字母数字下划线，场景内唯一）。面板存盘时自动补（`s3`、`if1`、`loop2`、`g1`）。
报告、历史、断点、`from` / `to` 都按 id；没有 id 的按路径（`steps.3.do.0.then.1`）。

### 1.1 引用

| 写法 | 意思 |
| --- | --- |
| `$名字` | 参数或变量（先找变量，再找参数）。整个值就是 `$名字` 时保持原类型；嵌在字符串里时按文字替换（`"第 $i 页"`） |
| `$名字.字段`、`$名字[0]` | 结构体、Map、数组、返回值的成员 |
| `$item` | `loop each` 当前条目（条目控件这个对象）：部件写法里 `{"obj": "$item", "part": "BtnClaim"}`；值里 `$item.字段` |
| `{"$obj": "名字"}` | `objects` 里的对象（运行时按引用找）；写引用的地方也可以直接写名字 |
| `"=表达式"` | 以 `=` 开头的字符串是表达式（第 3 节）。要写真正以 `=` 开头的文字，写 `"\\=..."` |

### 1.2 三段：预备 / 开始 / 结束

| 段 | 字段 | 放什么 | 失败算什么 |
| --- | --- | --- | --- |
| 预备 | `setup`（运行配置 `_settings.json` 的 setup 插在最前面） | 等环境就绪（PIE、登录、进地图）、加载测试接口；只读的前置检测（配置、模板、剧情在不在）。面板约定用两个 `group`：「准备环境」「前置检测」 | **前置不满足**：报告 `outcome: "blocked"`、`blockedStep`、`blockedReason`；执行段不跑（记跳过「前置不满足」），执行后照常跑。`succeeded` 仍为 false |
| 开始 | `steps` | 按正常流程操作、等状态、检查结果 | 失败（`outcome: "failed"`） |
| 结束 | `teardown` | 退出玩法、关界面、恢复状态 | 只记警告（1.3 节） |

- 哪一段没有步骤就直接跳过。
- 记录和推送事件的 `calls`：这一步是在哪个 `call` 里跑的（外层到内层每个 call 步骤的 id，没写 id 用路径）；主脚本自己的步骤没有。子脚本步骤的 `path` 相对子脚本，要和 `calls` 一起认。
- `gt.job` 的 `phase` / `phases` 见 game-test.md。

### 1.3 收尾段（`teardown`）

- **什么时候跑**：主流程（`setup` + `steps`）结束后一定跑一遍，不管通过、失败还是 `return`；正在跑时按「停止」（`gt.stop`）也先跑收尾段再停，收尾段里再按一次停止就立刻结束。`from` / `to`、断点不影响：转去收尾段时清掉暂停状态，收尾段从头跑、不停在断点上。
- **怎么转过去**：主流程里还没跑的步骤记 `skipped`（消息「未执行（…，转去跑收尾段）」），开着的块记失败、收掉作用域（`call` 进去的子脚本作用域一起退出），然后在主脚本的作用域里跑收尾段：`params`、`vars`、`objects` 都能用，变量是主流程跑到的值。
- **结论不变**：收尾段里的失败只记警告（记录 `failed` + `warn: true`，报告 `warned` 计数，面板标黄），不改整次 run 通过与否；叶子步骤失败了接着跑下一步，尽量把状态恢复干净；块失败（超时、里面的步骤失败往外传到收尾段顶层）就结束收尾段。收尾段里没跑到的步骤不记。
- **守护照常生效**；`onFail`、`retry` 照常（`continue` 是默认行为）。
- **只在直接运行的脚本上生效**：被 `call` 的子脚本里写了 `teardown` 不跑（子脚本的清理写在调用方的收尾段里）。
- 记录：顶层收尾步骤的记录带 `teardown: true`，`index` 是它在收尾段里的序号，标签「收尾第 N 步」，失败证据目录 `failures/teardown-NN`；路径 `teardown.N`。

## 2. 块和新动作

所有步骤共用的字段：`id`、`title`（节点名称：很短的一句中文说这一步做什么，画布节点、运行记录、报告、对话卡片先显示它）、`note`（详细说明：为什么这样做、要注意什么）、`onFail`（`stop` 默认 / `continue` / `retry`）+ `retries`、`timeoutMs`、`skipIf`（统一条件 + 原有 `also` / `verify`）、`guards`（只在这一块里生效）、`expectNoErrors`（这一步 / 这一块执行期间日志里出现 Error、Ensure、Lua 报错就算失败，默认 false）、`disabled`（true 时跳过，报告记 `disabled`）、`hooks`（附带 GM，见 2.1）。

块（`group`、`if`、`loop`、`call`……）还能写 `timeScale`（0.1–20，2.15.0）：进块把游戏时间缩放设成它、出块（做完、失败、被 `break` 穿过、停止）恢复成进块前的值，这一块的报告记录带 `payload.timeScale`。等短窗口想放慢、等冷却想加快时用，比 `console slomo` 可靠（作弊命令要玩家控制器认领，常常没执行，run 结束也不还原）。叶子上写报 `unknown_field`，要只管一步就用 `group` 包起来；脚本顶层写的管整次 run。

| `action` | 字段 | 说明 |
| --- | --- | --- |
| `group` | `name`, `do`, `recorded?`（录制产生的段，面板默认折叠） | 步骤段 |
| `if` | `cond`, `then`, `elif: [{cond, then}]`, `else` | 从上往下第一条成立的走；都不成立走 `else`（可省）。`branch: "state"` 只是面板画成「按状态分支」的提示，执行一样 |
| `loop` | 四选一：`until`（每轮做完看，成立就出）/ `while`（每轮开始前看）/ `times`（整数或 `$var`）/ `each`（容器，部件写法 `{obj, part}`）+ `as`（默认 `item`）或 `in`（数组或 `$var`，配 `as`）；`max`（最多几轮，0 或不写 = 不限，写正数时上限 1000000；不限时靠整块的 `timeoutMs` 或「停止」收住）、`gapMs`、`onMax`（`fail` 默认 / `continue`）、`do` | 循环变量 `$index`（从 0）。`each` 遍历容器条目（没显示的条目会滚出来） |
| `call` | `script`（相对场景根，`.json` 可省）、`with`（参数） | 子脚本自己的 `guards` 在调用期间生效、和外层叠加；自己的 `vars` 独立；最多嵌套 8 层；加载时查环。返回值：子脚本 `return` 带的 `value` 存进 `saveAs` |
| `set` | `var`、`value`（值、`$ref`、表达式）；或 `from: {target, read: "text"/"number"/"visible"/"enabled"/"exists"/"checked"/"count"/"onScreen"}`（`target` 是部件写法，按 `prop(引用, "@/部件:状态")` 读） | 没在 `vars` 里声明的变量第一次 `set` 时创建 |
| `obj.call` | `obj`, `part`, `function`, `args`, `saveAs`, `expect` | 调函数（第 6 节） |
| `api` | `api`, `args`, `saveAs`, `expect`, `client` | 调接口库里的接口（第 8 节） |
| `break` / `continue` | `cond?` | 出最内层循环 / 进下一轮 |
| `return` | `cond?`, `value?` | 结束当前脚本（被 `call` 时回到调用处） |
| `fail` | `message`（可用表达式） | 主动失败 |
| `gm.run` | `gm: {kind, name}`、`args`、`run` | 执行一条 Agent 面板的 GM（C++ / Lua / 控制台 / 自定义 GM / 宏）：`run` 里一般是 `api Gm.Run`、`api Gm.Lua`、`console`、`obj.call`。GameTest 不读面板的 gm.json：面板存盘、运行前按 GM 库把它展开成步骤写进 `run`，这里只跑 `run`；`gm` 记是哪条（报告带 `payload.gm`）。`args` 在外层求值（可写 `$变量`、`= 表达式`），`run` 里按 `$参数名` 用，出了这一步看不到。缺 `run` 加载时报 `bad_type`。（`gm` 这个名字是控制台 GM 命令的叶子动作，所以叫 `gm.run`） |
| `obj.do` | `obj`、`part?`、`each?`、`ops`、`run` | 对象调用：对同一个对象依次调几个函数、读写几个字段（`ops`：`[{kind: "call", function, args, saveAs?, expect?} / {kind: "get", prop, saveAs} / {kind: "set", prop, value}]`）。和 `gm.run` 一样，面板存盘、运行前把 `ops` 展开成 `obj.call` / `obj.set` / `set` 步骤写进 `run`，这里只跑 `run`；缺 `run` 加载时报 `bad_type`。只调项目实际的业务接口，不为测试另写接口 |
| `lua` | `code`、`args?`、`lib?`、`saveAs?`、`expect?` | 跑一段写在节点里的 Lua（第 6.1 节）。代码存在脚本 JSON 里，**不存成 .lua 文件**；`code` 可写字符串或字符串数组（一行一个元素） |
| `luafn` | `fn`、`args?`、`lib`、`saveAs?`、`expect?` | 调面板函数库里的一个函数（第 6.1 节） |
| `obj.close` | `obj`, `how`, `verify`, `verifyMs` | 关界面 / 对象，见 game-test-ref.md 5.2 |
| `obj.find` / `obj.wait` / `obj.set` | 见 game-test-ref.md 5.3 | |
| `assert` | `expr` / `cond` | `cond` 是统一条件；`expr` 是表达式 |
| `wait` | 原有字段 + `until: "cond"` + `cond` | 等到统一条件成立 |

- 块里的超时：`timeoutMs` 写在块上是整块的总时限；块里的每步各自的等待时限不变。
- `timeoutMs` 写 0 = 不限时：叶子步骤一直等到成立或被「停止」，块不设总时限；不写才用默认（`DefaultStepTimeoutMs` / 动作自己的默认）。
- `onFail: retry` 写在块上是整块重做（从块的第一步开始）。
- **重做后结论怎么算**（2.21.0）：按最后一次。重做通过了就是通过（`outcome: passed`，后面的步骤照跑，不触发 `rerunOnFail`）；`retries` 用完还失败才算失败，只计最后那次。被取代的失败记录（整块重做时是那一轮里失败的步骤、嵌套的块和块自己）留在报告里，带 `superseded: true`，不进失败数。看稳不稳看 `retried`：步骤和块的记录上是「第几次重做得来的」，报告和 `gt.job` 顶层是这次一共重做了几次；不为 0 就说明有步骤偶尔失败，该去补等待条件，别靠多重做盖过去。和整场景重跑不一样：`rerunOnFail` 重跑通过记 `flaky`、算不通过。
- 校验：未知字段、未知动作、`call` 找不到 / 成环、`$变量` 未定义、`id` 重复都在加载和 `gt.validate` 时报出来。

### 2.1 附带 GM（`hooks`）

任何步骤（叶子或块）都可以带 `hooks: {before?, after?, fail?}`，每组是步骤列表（面板写的是 `gm.run`，别的步骤也认）：

- `before`：这一步开始前跑；`after`：这一步判定通过后跑（`onFail: retry` 重做时只在最后通过那次之后跑一次，`before` 不随重做再跑）；`fail`：这一步最终失败后跑，跑完这一步照样算失败、按它的 `onFail` 往外传（`continue` 时跑完失败时那组再接着往下）。
- 每项可带 `onError`：`note`（默认，出错只记一笔：记录照样 `failed` 但带 `warn: true`，不算整次 run 失败，报告顶上另计 `warned`）/ `fail`（`before` / `after` 里的出错让这一步算失败，接着跑 `fail` 那组）；`once: true`：循环里只第一次跑（同一次 run 内按脚本 + 路径记）。
- `after`、`fail` 里能用 `$ret`：这一步 `saveAs` 存的值（调函数的返回值、找到的对象、`call` 的返回）；没写 `saveAs` 时没有 `$ret`。
- `disabled` 的步骤整步不跑，附带的也不跑。断点、单步、「从这一步开始」都只停在主步骤上，附带项不停、不算一层。
- 执行和报告：解析时在步骤外面包一层（路径 `<步骤路径>#hooks`，记录 `action: "hooks"`、`block: true`），主步骤的路径和 `id` 不变；附带项的路径是 `<步骤路径>.hooks.<before|after|fail>.<序号>`，面板按这个前缀把它们挂在主步骤下面。

## 3. 表达式

只算值、不改游戏。写在任何填值的地方（`"=…"`）、条件的 `{"expr": "…"}`、`assert` 的 `expr`。

**字面量**：数字 `3` `1.5` `-2`、字符串 `"abc"` / `'abc'`、`true` / `false` / `null`、数组 `[1, 2]`、对象 `{"X": 1, "Y": 0, "Z": 50}`。
**引用**：`$var`、`$var.a.b`、`$var[0]`、`$var[-1]`、`$map["k"]`、`@来源.路径`（第 4.3 节）、`@来源.Fn(参数)`（只读函数）。
**运算**（优先级从低到高）：`a ? b : c`、`or`、`and`、`not`、`== != > >= < <=`、`in`（`x in [1,2]`、子串）、`+ -`（`+` 两边有字符串就拼接）、`* / %`、一元 `-`、成员 / 下标 / 调用。
**内置函数**：

| 函数 | 说明 |
| --- | --- |
| `prop(引用, "属性路径")` | 对象的属性或算出状态（`prop("shop", "@/TxtGold:text")`、`prop($item, "@:selected")`） |
| `len(x)` `str(x)` `num(x)` `int(x)` `bool(x)` | 长度、类型转换 |
| `round(x, n?)` `floor(x)` `ceil(x)` `abs(x)` `min(…)` `max(…)` `clamp(x, a, b)` | 数值 |
| `contains(a, b)` `startsWith(a, b)` `endsWith(a, b)` `lower(s)` `upper(s)` `trim(s)` `replace(s, a, b)` `split(s, sep)` `join(arr, sep)` `format(fmt, …)`（`{0}` `{1}`） | 文字 |
| `vec(x, y, z)` `dist(a, b)` | 向量：拼 FVector、两点距离（a、b 可以是向量或 Actor） |
| `now()` | 游戏时间（秒，`UWorld::GetTimeSeconds`） |
| `接口名(参数…)` | 只读接口（第 8 节），如 `Object.Count("BP_Monster_C")`、`Widget.IsShown("WBP_Shop")` |

- 只读：函数调用只放行内置函数、只读接口、`BlueprintPure` + `const` 的 UFUNCTION、`_settings.json` 里 `allowLuaInCond: true` 时的 Lua 函数。其余在解析时就报 `expr_not_readonly`。
- 没有赋值、循环、自定义函数、lambda。长度上限 1000 字。
- 类型：数字（double）、字符串、布尔、null、数组、对象、向量、对象引用（UObject 弱引用）。比较字符串忽略大小写；`==` 数字和数字字符串按数字比。
- 取不到（对象不在、字段不存在、下标越界）：结果是 **unresolved**，条件里按不成立算，`set` / 参数里让这一步失败；报告写出哪一段取不到。
- 解析和类型检查在加载、`gt.validate` 时做（`expr_syntax`、`expr_type`、`var_undefined`、`path_missing`）。

## 4. 统一条件

```json
{ "all": [ 判断, { "any": [ 判断, 判断 ] }, { "not": 判断 }, { "expr": "@ps.Gold >= $gold0 + 500" } ],
  "settleMs": 300, "elseSettleMs": 1000 }
```

`all` / `any` / `not` 任意嵌套；只有一条判断时不用包。`if`、`loop until/while`、`wait until:"cond"`、守护 `when`、`skipIf`、`assert cond`、`obj.call expect` 都用它。

### 4.1 判断

| 看什么 | 写法 |
| --- | --- |
| 对象的属性或状态（界面在不在屏上、控件文字、勾选、字段……） | `{obj: 引用, prop: "@/部件:状态" / "@:onScreen" / "@.X", op, value}`，见 game-test-ref.md 第 3、4 节 |
| 代码变量 | `value: "@来源.路径"` + 比较 |
| 脚本变量 | `value: "$var"` + 比较 |
| 接口 | `api` + `args` + 比较（只读接口） |
| 表达式 | `expr` |
| 附近的 Actor | `actorNear`（同 wait 谓词） |
| 对象在某个位置 | `at: {obj: 引用, point: [x,y,z], tol: 10, base: "feet" / "center", axes: "xyz" / "xy"}`：`feet`（默认）按胶囊底部比，摆位、传送后直接断言实际坐标，不靠日志猜；引用命中多个对象（同一个 NPC 可能有带模型的和纯逻辑的两个 Actor，看业务）时报告里列出每个的位置和距离 |
| 常用名 | `alias: "名字"` + 比较（展开成 `_vars.json` 里的定义） |

比较：`equals` / `ne` / `gt` / `gte` / `lt` / `lte` / `in: [..]` / `contains` / `matches`（正则）；没写比较时，`value` / `api` / `field` 按真值算（非 0、非空、true）。

### 4.2 稳住和反面

- `settleMs`：连续成立这么久才算成立。写在条件根上，对整棵树算。
- `elseSettleMs`：`if` 走 `else`、`loop while` 出循环、`until` 判「还不成立」时，要连续不成立这么久。
- `everyMs`（2.16.0）：多久检查一次条件，写在条件根上；不写用运行配置的 `condEveryMs`，都没有就是每帧。只为省开销（条件里有很重的 Lua 调用、大范围找对象，或者一个循环一等几分钟），间隔越大越容易漏掉一闪而过的状态——等「某件事发生过」用事件录像带。没到检查的时候不读也不下结论，所以稳住变成「到点检查时还成立」，`settleMs` 小于间隔时等于连着两次检查都成立。范围 0–60000。
- 不写时的默认值（2.15.0）：条件里有**界面判断**（对象属性、`:onScreen`、`:shown`……，或 `at`、`actorNear`、`alias`）时用运行配置的默认值（300 / 1000），界面数据可能晚一两帧才刷上来；**全是读代码值的判断**（`value`、`expr`、`api`）时是 0，马上下结论——值就是值，稳住只会让每个 `if`、`loop`、`wait` 白等。要稳住就自己写 `settleMs`。等离散的事件不要用 `wait until=cond` 轮询状态（瞬态会漏）。
- 反面判断（`:exists` / `:shown` / `:onScreen` 为 false）只在它所在的对象已经找到时才算数（同 skipIf 规则）；对象层的 `@:exists` 为 false 在对象找不到时就是成立。
- 读不到（对象不在、字段不存在）：这条判断不成立，报告里 `unresolved: 原因`。

### 4.3 取值来源

| 来源 | 读哪里 |
| --- | --- |
| `@gi` / `@gs` / `@gm` / `@ps` / `@pc` / `@pawn` / `@hud` | GameInstance、GameState、GameMode（只有服务器 / 单机）、本地 PlayerState、PlayerController、Pawn、HUD |
| `@sub.<类名>` | 子系统（GameInstance / World / LocalPlayer / Engine，按类名找，`U` 前缀可省） |
| `@actor[tag=X]` / `@actor[class=BP_X]` / `@actor[name=大纲名]` | 世界里唯一命中的 Actor（多个时报错并列出） |
| `@obj.<名字>` | `objects` 里的对象（按引用找） |
| `@luaMod.<require 路径>` | Lua 模块表（`require` 过的；没加载不主动 require，读不到）。2.15.0 起 `package.loaded` 的键是 `/a/b/c` 时写 `@luaMod.a.b.c` 也认；没加载时消息列出最像的已加载模块 |
| `@luaG.<名字>` | Lua 全局变量 |
| `@cvar.<名字>` | 控制台变量 |
| `$var` | 变量里的对象 |
| `@events.<名字>` | `events.watch` 的录像带：`{count, seq, counts, last, lastData, cursor, dropped, items}`，`@events.X.count >= 1` 判断「事件触发过」（见 4.5） |
| `@e` | 正在比对的那条事件（只在事件的 `match` 里有）：`{n, name, atMs, frame, step, data}`，如 `@e.data.to == 'Opening'` |
| `@perf.<名字>` | `perf.watch` 到现在的性能摘要：`{frames, excluded, seconds, frame{p50,p95,p99,max,avg}, hitches, game{…}, render{…}, mem{startMB,nowMB,peakMB,deltaMB}}`，`@perf.X.frame.p95 <= 33` 判断「这段够流畅」（见 game-test.md「性能」） |

路径：`.成员`、`[下标]`、`["Map 键"]`；UObject 走反射（`FProperty`，结构体、数组、Set、Map、对象引用、软引用不加载），Lua 表走 UnLua（按项目里的 UnLua 头选接口，二次开发版）。
`.Fn()` / `.Fn(参数)`：只读函数（见第 3 节）。Lua 表上的方法写 `:Fn(参数)`（`@luaMod.Mgr.Inst:GetCount()`，把前面的表当 self 传；只认 Lua 来源，UObject 上写冒号报错）。多客户端时判断和步骤可带 `client`。

这套路径语法在条件、表达式、步骤的 `obj` 字段、`objects` 的来源字符串、引用的 `{"lua": 路径}`（game-test-ref 1.2）里都一样（2.15.0 起 `obj` 字段也认带参数的调用和 `:Fn()`，以前报「':' 认不出」）。Lua 函数返回**对象式的表**（有元表或带函数，比如 `GetSubModule('X')` 拿到的子模块）时，UELink ≥ 2.26.0 给它一个引用，GameTest 把它当对象，链可以接着往下调：`@luaG._SP.ModuleManager.CurrentModule:GetSubModule('ClinkGlasses'):GetTestInterface()`；纯数据表照旧按值比较。

### 4.4 等不到时尽早失败（`failFast`）

`wait until=cond` 等的东西根本不存在（Lua 模块没加载、函数 / 字段 / 变量名写错、值一直是 nil）时，游戏能玩了 10 秒还是这样就直接失败，消息说「等不到：…多半是名字写错或没注册」，不干等到超时。对象还没生成不算（那是正常的「还要等」）。确实要等更久写 `failFast: 秒数`，不要这个行为写 `failFast: false`。

### 4.5 事件录像带（`events.watch` / `events.wait` / `events.expect`）

状态类测试最容易漏的是「等待开始前状态已经变过了」：`wait` 只看此刻，2 秒的瞬态夹在步间隔、稳住的几百毫秒里就过去了。
录像带反过来：**在触发之前**挂上监听，从那一刻起每条事件都按顺序记下（序号 `n`、时刻 `atMs`、帧号、在哪一步 `step`、数据 `data`），
之后从录像带里找——等待开始前发生的也算数。

```json
{ "action": "events.watch", "as": "clink",
  "log": [ { "has": "ClinkState", "name": "State", "fields": "kv" } ],
  "track": [ { "name": "phase", "value": "@luaMod.Game.Clink.ClinkMgr.Phase" } ],
  "luaFn": [ "Game.Clink.ClinkMgr:OnRaise" ],
  "obj": "@sub.QuestSubsystem", "events": ["OnQuestFinished"],
  "keep": 500, "contract": "Clink" },
{ "action": "click", "target": "BtnClink" },
{ "action": "events.wait", "watch": "clink", "name": "phase", "match": "@e.data.to == 'Opening'", "saveAs": "opening" },
{ "action": "events.wait", "watch": "clink", "seq": [ "OnRaise", { "name": "State", "match": "@e.data.State == 'PlayGame'" } ] },
{ "action": "events.expect", "watch": "clink", "none": [ { "name": "State", "match": "@e.data.State == 'Error'" } ],
  "count": { "name": "OnRaise", "equals": 1 } }
```

来源（可以混写，记到同一个 `as` 下）：

| 字段 | 记什么 | `data` |
| --- | --- | --- |
| `obj` + `events` | 对象上的动态多播委托（蓝图事件分发器、`DECLARE_DYNAMIC_MULTICAST_DELEGATE`） | 委托参数（按签名读，`{参数名: 值}`） |
| `log` | 日志行包含这段文字（不分大小写，不是正则）。写成 `{has, name, fields}`：`fields: "kv"` 把行里的 `键=值` 拆成字段（数字、true/false 自动转）；`fields: "regex"` + `regex` + `names` 按捕获组拆。GameTest、UELink、AgentPanel 自己的日志不算（挂监听时打的那行不会把计数加 1） | 拆出的字段 + `$line`（原文，前 300 字） |
| `track` | 每帧读一个值（表达式，`"@luaMod.X.State"` 或 `{name, value, everyMs}`），变了记一条；挂上时先记一条 `initial` | `{from, to, initial?}`；读不到时 `{to: null, err}`（原因变了才记） |
| `luaFn` | Lua 函数每被调一次记一条：`"模块.函数"`（按点调）或 `"模块:方法"`（冒号调，不记 self）；模块按 `package.loaded` 找最长的名字，找不到从全局表找。包装函数原样调原函数、原样返回，run 结束换回原函数；不写 .lua 文件、不往 `_G` 加东西 | `{args: [参数…]}`（表只记第一层的标量字段，最多 30 个；前 8 个参数） |

- `keep`：最多留几条（默认 500，上限 5000），挤掉的计 `dropped`；序号不连续说明中间丢了。
- `contract`：`_events.json`（场景根）里的契约名，写了以后 `gt.validate` 查事件名和 `@e.data.<字段>`，运行时等契约里没有的事件直接失败。格式：`{"Clink": {"note": "…", "events": {"State": {"fields": {"State": "string"}}, "OnRaise": {}}}}`。
- `@events.<as>` = `{count, seq, counts: {事件名: 次数}, last, lastData, cursor, dropped, items（最近 20 条）}`。
- run 结束（含中止）全部解绑，整卷写进 `events/<as>.jsonl`，报告 `events: {<as>: {count, dropped?, contract?, file}}`。

**`events.wait`**：等录像带里出现对得上的事件。

| 字段 | 说明 |
| --- | --- |
| `watch` | 录像带名（`events.watch` 的 `as`） |
| `name` | 事件名或数组（任一） |
| `match` | 对这条事件的统一条件，`@e` 是正在比的那条：`@e.name`、`@e.data.<字段>`、`@e.step`、`@e.atMs`；可写成表达式字符串 |
| `seq` | 按顺序发生的几件事（中间可以夹别的），每项是事件名或 `{name, match}`；和 `name` / `match` 二选一 |
| `from` | `cursor`（默认：上次 `events.wait` 处理到的之后）/ `start`（整卷）/ `now`（只看从现在起的）/ `step:<步骤 id>`（那一步开始以后的） |
| `consume` | 等到后把游标移到这条（默认 true），下一次 `events.wait` 不再认它；只想看一眼写 false |
| `saveAs` | 存这条事件 `{n, name, atMs, frame, step, data}`（`seq` 存数组） |

- 已经在录像带里的马上成功；不稳住、事件步骤之后不加步间隔。超时照步骤的 `timeoutMs`，超时信息写出从哪条之后看了几条、最近几条是什么、最近一条为什么没对上。
- 回包：`matched`（等到的那条，`seq` 是数组）、`earlyMs`（比这一步开始早了多少毫秒，有才写）、`fromN`、`lost`（要看的那段被挤掉了几条）、`missedBefore`（这次不看的那段里其实有对得上的：被前面的 `events.wait` 吃掉了或 `from` 定晚了，分诊归 `missed_transient`）。

**`events.expect`**：断言录像带里发生过什么，不等待。`seq`（按顺序发生过）、`none`（一条都没发生过）、`count`（`{name, match?, equals / gte / lte / between …}`）至少写一个；`from` 默认 `start`（整卷）。失败时写出实际发生的最近几条。

**在事件来的时候马上做**：守护写 `on`（见第 5 节），`when` 换成事件判断 `{event, name, match}`。条件里也能直接写这个判断（`if` / `wait`），看默认游标之后有没有，不移游标。

## 5. 守护

```json
{ "id": "g1", "name": "新手引导出现",
  "when": { "obj": { "class": "WBP_Guide" }, "prop": "@:onScreen", "op": "is", "value": true, "settleMs": 300 },
  "do": [ { "action": "call", "script": "common/翻完引导" } ],
  "check": "both", "after": "retry", "max": 10, "cooldownMs": 1000,
  "unlessStepTargets": true, "onFail": "stop", "disabled": false }
```

| 字段 | 说明 |
| --- | --- |
| `when` | 统一条件 |
| `on` | 代替 `when`（2.15.0）：事件来了就做 `do`，写一条事件判断 `{"event": 录像带名, "name": 事件名, "match": 条件}`。每条事件每个守护只触发一次（开始处理时按守护自己的游标移过去，录像带里还没处理过的都算，包括守护生效前记下的）；默认 `cooldownMs: 0`、`max: 0`（不限）、`unlessStepTargets: false`，事件判断不稳住。下一帧执行，不同步插进事件发生的那一刻 |
| `do` | 步骤数组（任意步骤和块，常见 `call`、`obj.close`、`console`、`obj.call`） |
| `check` | `beforeStep`（每步开始前）/ `whileWaiting`（等待中每 0.2 秒）/ `both`（默认） |
| `after` | 处理完：`retry`（回到被打断的那一步重新开始等，默认）/ `skip`（那一步算跳过）/ `fail` |
| `max` | 一次 run 里最多触发几次（默认 20），超过算失败；写 0 = 不限 |
| `cooldownMs` | 两次触发的最短间隔（默认 1000） |
| `unlessStepTargets` | 正在执行的那一步的 `target` / `toTarget` / `obj` 落在这个界面里时不触发（默认 true）。按引用比：`when` 里对象判断的引用和步骤的引用一样时（内联的按类、命名的按名字）不触发；一边内联一边写名字时对不上 |
| `onFail` | `do` 失败时：`stop`（整个 run 失败，默认）/ `ignore`（记一条警告继续） |

- 生效范围：`_settings.json` 的 `guards`（全局）+ 场景顶层 + 每层块的 `guards` + 正在被 `call` 的子脚本的，全部叠加。顺序：块内层 → 脚本 → 全局，同层按数组顺序。
- 同时看、按序处理：所有守护每次都一起判断；同时成立的按上面的顺序一次只处理一条，处理完重新看。
- 不重入：执行守护的 `do` 时不再检查守护；被打断那一步的等待计时暂停，`after: retry` 时重新计时。
- 不在动作中途插入：拖拽、长按、`move` 进行中不检查，做完再看。
- 处理完核对：`do` 做完后再判断一次 `when`，还成立记 `stillThere`（`after` 照常），连续 3 次还成立算失败。
- 报告：步骤 `payload.guards: [{id, name, at: "beforeStep"/"waiting", ms, steps, ok, message?}]`；run 的 `guards: {id: 次数}`；推送 `gt.flow phase=guard`。

### 5.1 从 `blockers` 改过来

旧的运行配置 `blockers`（阻挡界面）读到时一次性改写成 `guards`，对照表见 [game-test-history.md](game-test-history.md)。`blockers` 和 `guards` 同时出现时报错。`gt.config` 写回时保留文件里它不认识的字段。

## 6. 调函数（`obj.call`）

```json
{ "action": "obj.call", "obj": "@sub.UQuestSubsystem", "function": "AcceptQuest",
  "args": { "QuestId": "$questId", "bForce": false }, "saveAs": "ok", "expect": { "equals": true } }
```

- `obj`：引用（`objects` 里的名字、内联引用、`$var`），或第 4.3 节的来源字符串（`@sub.X`、`@luaMod.路径`：模块表，`function` 是模块上的函数）；`part` 调部件上的函数。省略 `obj` 且 `function` 写成 `类名.函数` 时调静态函数（蓝图函数库、`static UFUNCTION`）。`each: true` 时引用命中几个就每个都调（见 game-test-ref.md 5.3）。
- 能调的：`BlueprintCallable`、`BlueprintPure`、`Exec`（含 CheatManager）UFUNCTION；Lua 表上的函数（`_settings.json` `allowLuaInvoke`，默认 true）。私有、`DevelopmentOnly` 在 Shipping、编辑器专用函数在游戏进程里报 `fn_not_callable`。
- `WorldContextObject` / `meta=(WorldContext=…)` 参数自动填当前世界。
- `args` 按参数名给（Lua 函数按顺序，也可以给数组）。没给的参数用函数声明的默认值，没有默认值的是 0 / 空（要 UELink 2.29.0；以前没给的一律是 0 / 空）；值的类型不对、超范围、结构体字段名写错时这一步报 `arg_type`。参数类型：

| 类型 | 写法 |
| --- | --- |
| bool / 整数 / 浮点 / FString / FName / FText | JSON 值或表达式 |
| 枚举 | `"EQuestType::Main"` 或 `"Main"` 或整数 |
| 结构体（字段都可构造：FVector、FRotator、FVector2D、FLinearColor、FColor、FTransform、FGameplayTag、FGameplayTagContainer、项目 USTRUCT） | JSON 对象（`FJsonObjectConverter`）或引擎文本 `"(X=1,Y=2,Z=3)"`（`ImportText`）；FGameplayTag 写 `"Tag.A.B"` |
| 数组 / Set / Map（元素是上面这些） | JSON 数组 / 对象 |
| 资产、类、软引用 | 路径字符串（`/Game/…`），类写类名或路径 |
| UObject（Actor、组件、界面、数据对象） | 只能是能重新找到的：`objects` 里的名字 / `{"$obj": "名字"}`、内联引用、部件写法 `{obj, part}`、`$var`（这次运行里拿到的对象）、`@来源` |
| 委托、接口（`TScriptInterface`）、原始指针、`out` 的复杂引用 | 不支持：`gt.vars` 里标 `callable: false` + `why` |

- 返回：`saveAs` 存返回值；有输出参数时存成 `{ReturnValue, 参数名…}`。`expect` 是统一条件，对返回值判断（判断里不写 `obj` / `value` 时就是看返回值本身）。
- 报告：`payload.invoke: {object, function, args, returned, value, ms}`（`returned` 是显示文字，超长截到 500 字；`value` 是带类型的返回值）。
- 实现：参数打包和 `ProcessEvent` 复用 UELink 调函数（`ue.call`）同一份代码。

### 6.1 Lua 代码节点和函数库（`lua` / `luafn`）

测试用的 Lua **只写在节点里或面板的函数库里**，不往游戏项目里加 .lua 文件，也不存成 .lua 文件（用户 2026-11-28 定）。能用「执行 GM」「对象调用」做到的先用它们，最后才写 Lua。

```json
{ "action": "lua", "code": "local Bag = require('Game.Bag.BagModule')\nreturn Bag.GetCount(itemId)",
  "args": { "itemId": "$itemId" }, "saveAs": "count", "expect": { "gte": 1 } }
{ "action": "luafn", "fn": "背包.加物品", "args": { "itemId": 1001, "count": 3 },
  "lib": { "背包.加物品": { "params": ["itemId", "count"], "body": "return require('Game.Bag.BagModule').Add(itemId, count)" } } }
```

- `code`：一段 Lua。可以写成表达式（`a + 1`）或语句（最后 `return` 结果）；可以 `require` 项目已有模块。超过一两行的写成**字符串数组**（2.15.0，一行一个元素，按换行拼起来跑，报错行号就是数组下标 + 1）：`"code": ["local Bag = require('Game.Bag.BagModule')", "return Bag.GetCount(itemId)"]`。按行改代码时只换那一个元素，不用整份重写；面板编辑器照旧显示成多行，两种写法都认。`args` 的每一项在外层求值（可写 `$变量`、`= 表达式`）后成为代码里的同名局部变量。
- 运行环境：每次一个新表当环境（读不到的名字回落到 `_G`），给代码的全局赋值不会留在游戏里；`gt.log(...)` 写输出、`gt.fail(消息)` 让这一步失败；`fn["库.名字"](...)` 调函数库里的函数。
- **改游戏全局表**（2.15.0）：`_SP.__CGT = {}`、`function _SP.Helper() end` 这种给已有全局表的字段赋值，先从 `_G` 读到那张表再改，改的是游戏本身（会留在游戏里、影响后面的测试）。不禁止（调试开关确实要改），但写法检查对每处给 warning `lua_global_write`（第几行、哪个路径）；运行时比对这几张表前后的键，改了的记进 `payload.globalsTouched: [{k, op: add/set/del}]`，消息末尾也写一句。取门面别往全局表里注入辅助函数，用 `{"lua": 路径}` 引用 + `obj.call`，要复用的代码放函数库。只认直接写的路径，经局部变量间接改的（`local t = _SP; t.x = 1`）认不出。
- 函数库：面板把函数存在文档根的 `AgentPanel/UE/gametest-lua.json`（一组 `库.名字` → 参数名 + 函数体，不许有类结构）。GameTest 不读这个文件：面板存盘、运行前把这一步用到的函数写进 `lib`（`{名字: {params: [参数名], body: "函数体"}}`；`lua` 节点用到 `fn[...]` 时也带）。`luafn` 的 `args` 按参数名给（对象），没给的参数是 nil。
- 报错位置：节点里的代码叫 `GameTest:#<步骤 id>`，函数库叫 `GameTest:库.<名字>`，Lua 报错和日志里按这个找。
- 返回：返回值在 Lua 里转成 JSON 再带回来（表转成数组 / 对象，函数、userdata 转成文字），`saveAs` 存它，`expect` 对它判断；输出在 `payload.output`。返回值太大（超过 UELink `lua.exec` 的上限）报 `lua_result_too_big`。
- 时限：默认 2 秒，`timeoutMs` 最多 10 秒；超时、语法错、运行错都报 `lua_error`（`payload.luaError` 是 Lua 的原话）。
- 开关：`_settings.json` `allowLuaInvoke` 为 false 时报 `lua_disabled`。只在游戏或编辑器世界里跑，没有世界报 `engine_unavailable`。
- 实现：经 UELink 的 `lua.exec`（不改 UELink），GameTest 把代码包一层：建环境、`load` 时设好代码块名字、把返回值编成 JSON。

## 7. 对象引用

`objects` 的值、`gt.vars scope=object` 的参数、接口库里的 `loc` 都是对象引用（类 + 在哪找 + 唯一标识组），见 [game-test-ref.md](game-test-ref.md) 第 1 节。

## 8. 接口库

接口 = 名字 + 分类 + 参数 + 返回 + 说明 + 是否只读。`api` 步骤、条件的 `api`、表达式里调用都按名字找。

### 8.1 自带接口

参数写法：`obj` 指对象（第 6 节 UObject 写法任一种），`sel` 指部件写法或引用（`shop`、`{obj: shop, part: BtnBuy}`、`WBP_Shop`），`cls` 指类名，`loc` 指对象引用或类名。✓ = 只读（能当条件、能进表达式）。

| 分类 | 接口 | 只读 | 说明 |
| --- | --- | --- | --- |
| 对象 | `Object.Find(loc)` → obj | ✓ | 按引用规则；找不到等到超时 |
| | `Object.FindAll(loc)` → [obj] | ✓ | 不等待 |
| | `Object.Count(loc)` → int、`Object.Exists(loc)` → bool | ✓ | 不等待 |
| | `Object.IsValid(obj)` → bool、`Object.Class(obj)` → string、`Object.Name(obj)` → string、`Object.IsA(obj, cls)` → bool | ✓ | |
| | `Object.Get(obj, path)` → 值 | ✓ | 反射或 Lua 字段（属性路径 game-test-ref.md 3.1） |
| | `Object.Set(obj, path, value)` | | 只许可构造的值类型；网络同步属性在服务器改（`client` 指定） |
| | `Object.Call(obj, fn, args)` → 值 | 看函数 | 等于 `obj.call` |
| 界面 | `Widget.IsShown(cls 或 sel)` → bool | ✓ | 按继承 UUserWidget 认，子类也算 |
| | `Widget.Find(cls, key?)` → obj、`Widget.List()` → [{class, name, z, visible, obj}]、`Widget.Top()` → obj | ✓ | `Top` = 最上层可见、可交互的界面（按视口 ZOrder，再按创建先后）；`Find` 同类开了几个取最上面的 |
| | `Widget.Focused()` → obj | ✓ | 当前键盘焦点所在控件 |
| | `Widget.State(sel)` → {exists, visible, enabled, text, checked, selected} | ✓ | |
| | `Widget.Text(sel)` → string、`Widget.Number(sel)` → number、`Widget.Items(sel)` → [obj]、`Widget.ItemCount(sel)` → int | ✓ | 条目含没滚到的（ListView 按数据对象） |
| | `Widget.Close(sel)`、`Widget.CallFn(sel, fn)` | | 关界面、调界面上的无参函数（步骤里用 `obj.close` / `obj.call`） |
| | `Widget.InputMode()` → `game` / `ui` / `gameAndUi`、`Widget.CursorVisible()` → bool | ✓ | 判断现在键盘、鼠标在给谁（5.4 读不到输入模式本身：视口忽略输入算 `ui`，否则光标显示算 `gameAndUi`） |
| 玩家 | `Player.Pawn(client?)` / `Player.Controller(client?)` / `Player.State(client?)` → obj | ✓ | |
| | `Player.Location()` → vec、`Player.Rotation()` → rot | ✓ | |
| | `Player.Teleport(vec, rot?)` | | 准备状态用；走路用 `move` |
| | `Player.Possessed()` → cls | ✓ | |
| 角色移动 | `Character.Velocity(obj?)` → vec、`Character.Speed(obj?)` → float、`Character.IsFalling(obj?)` → bool、`Character.MovementMode(obj?)` → string | ✓ | 默认本地 Pawn |
| Actor | `Actor.Location(obj)` → vec、`Actor.Distance(a, b)` → float、`Actor.Near(cls, point, radius)` → [obj]、`Actor.HasTag(obj, tag)` → bool、`Actor.IsHidden(obj)` → bool | ✓ | |
| | `Actor.Destroy(obj)` | | |
| 动画 | `Anim.IsMontagePlaying(obj, montage?)` → bool、`Anim.CurrentMontage(obj)` → string | ✓ | 技能、交互动作有没有播 |
| 能力系统（可选模块 GameTestGAS，开了 GameplayAbilities 才有；`obj` 必填，本地玩家写 `@pawn`） | `Ability.Attribute(obj, "Set.Attr")` → float、`Ability.HasTag(obj, tag)` → bool、`Ability.IsActive(obj, abilityCls 或 tag)` → bool、`Ability.Cooldown(obj, tag)` → float | ✓ | |
| | `Ability.Activate(obj, abilityCls 或 tag)` → bool、`Ability.ApplyEffect(obj, effectCls, level?)`、`Ability.SetAttribute(obj, "Set.Attr", value)` | | 准备状态用 |
| 世界 | `World.Map()` → string、`World.IsLoaded()` → bool、`World.Streaming(level?)` → {loaded, visible, count} | ✓ | 切图、流送关卡加载完没有 |
| | `World.TimeSeconds()`、`World.RealSeconds()` → float、`World.IsPaused()` → bool、`World.TimeDilation()` → float | ✓ | |
| | `World.Open(map, options?)`、`World.SetPaused(bool)`、`World.SetTimeDilation(x)` | | `Open` 会等到新地图加载完 |
| 网络 | `Net.Mode()` → `standalone` / `listen` / `dedicated` / `client`、`Net.IsServer()` → bool、`Net.PlayerCount()` → int、`Net.Ping(client?)` → float | ✓ | |
| 子系统与全局 | `Subsystem.Get(cls)` → obj | ✓ | |
| | `CVar.Get(name)` → 值 | ✓ | |
| | `CVar.Set(name, value)`、`Console.Run(cmd, client?)` → 输出、`Cheat.Run(cmd)` | | `Cheat.Run` 走 CheatManager（Exec 函数） |
| 配置与数据 | `DataTable.Row(table, row)` → obj、`DataTable.Field(table, row, field)` → 值、`DataTable.Rows(table)` → [string] | ✓ | 测试数据和期望值从配置表取 |
| | `Config.Get(section, key, file?)` → string | ✓ | ini |
| 资产 | `Asset.Exists(path)` → bool、`Asset.Load(path)` → obj | ✓ | |
| 存档 | `SaveGame.Exists(slot, user?)` → bool | ✓ | |
| | `SaveGame.Delete(slot, user?)` | | 重置状态 |
| Lua | `Lua.Get(module, path)` → 值、`Lua.Global(name)` → 值、`Lua.Loaded(module)` → bool | ✓ | 模块按 require 路径；没加载的不主动加载 |
| | `Lua.Call(module, fn, args)` → 值 | | 受 `allowLuaInvoke`；多个返回值给数组 |
| | `Lua.Errors(since?)` → [{message, traceback, at}] | ✓ | 只 Lua 报错（含被 pcall 接住但打了日志的） |
| GM | `Gm.Run(name, args?, owner?)` → {output, …} | | 执行 C++ GM（Exec 函数、UAgentPanelGMLibrary 的函数），走 UELink 的 `gm.run`，和面板 GM 页一样；失败 `gm_failed` |
| | `Gm.Lua(code, name?)` → {results, output} | | 执行 Lua GM（面板按扫描结果拼好的调用代码），走 UELink 的 `lua.exec`，受 `allowLuaInvoke`；失败 `gm_failed` |
| 日志 | `Log.Mark()` → {log, lua} | | 记下日志和 Lua 报错的当前位置，给 `since` 用 |
| | `Log.Contains(text, category?, since?)` → bool、`Log.Count(text, category?, since?)` → int、`Log.Errors(since?)` → [{category, verbosity, message}] | ✓ | `since` 省略 = 本次 run 开始；Errors 含 Error、Ensure、Lua 报错 |
| 等待 | `Wait.Seconds(n)`、`Wait.Frames(n)`、`Wait.Until(cond, timeoutMs)`、`Wait.Loading(timeoutMs?)` | | `Loading`：等地图、流送关卡加载完，且没有异步加载中的包（`IsAsyncLoading`） |
| 性能 | `Perf.Fps()` → float、`Perf.FrameMs()` → float、`Perf.MemoryMB()` → float | ✓ | 冒烟检查用 |
| 随机 | `Random.Seed(n)` | | `FMath::RandInit` + Lua `math.randomseed`（有 Lua 时），让结果可复现 |
| 运行 | `Run.Seed()` → int、`Run.TimeScale()` → float | ✓ | 这次运行的随机种子（报告的 `seed`，传给 `gt.run seed` 能重跑同一次）和时间缩放（运行配置 `timeScale`） |
| 截图 | `Screen.Shot(name?)` → path | | 同 `screenshot` 动作：只截游戏视口（含 UMG），PIE 开在选中的视口里也不会截进编辑器界面 |

动作（`click`、`key`、`type`、`move`、`drag`、`wait`、`assert`、`screenshot`、`console`…）见 game-test.md「动作」；面板把它们和接口一起列在节点面板里。

### 8.2 项目接口（不用）

不为测试专门写 C++ / Lua 接口，测试调项目实际的业务接口：能用 GM 的用「执行 GM」（`gm.run`）；业务对象上的函数用「对象调用」（`obj.do`）；都不行再写节点内 Lua（`lua`）或面板函数库（`luafn`）。脚本里调 `项目.*` 接口报 `api_missing`。

## 9. 运行配置（`_settings.json`，脚本相关的字段）

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `guards` | `[]` | 全局守护 |
| `identRules` / `closeRules` / `refDefaults` / `allowDestroy` | — | 见 game-test-ref.md 第 6 节 |
| `allowLuaInvoke` | `true` | 步骤能调 Lua 函数、跑 `lua` / `luafn` 节点 |
| `allowLuaInCond` | `false` | 条件、表达式能调 Lua 函数 |
| `maxCallDepth` | `8` | `call` 最多嵌套 |
| `condEveryMs` | `0` | 条件多久检查一次（毫秒，0 = 每帧，2.16.0）；条件根上写的 `everyMs` 盖过它，见第 4.2 节 |

场景根的 `_vars.json`：`{"常用名": 判断对象}`，条件里 `alias` 引用。其余运行配置（等待、点击方式、PIE、前置步骤、画面标注……）见 game-test.md「运行配置」。

## 10. 操作（`/rpc`，脚本相关）

| 操作 | 参数 | 返回 |
| --- | --- | --- |
| `gt.run` | game-test.md「操作」里的参数 + `params`（对象）、`from` / `to`（步骤 id：从哪一步开始、跑到哪一步停下暂停；`to` 也可以写段名 `setup`（预备段跑完停）/ `steps`（开始段跑完停，收尾段之前，现场留着），写的步骤找不到直接报错）、`through`（步骤 id：跑完这一步再暂停，含这一步；写开始段最后一步时停在收尾段之前）、`breakpoints`（id 数组）、`pauseOnFail`（失败时暂停等人看，默认 false；停住后可以 `gt.debug action=retry` 改了重试）、`rerunOnFail`（0–3，失败后原样再跑几次） | 同原来 |
| `gt.debug` | `action`：`pause` / `resume` / `step`（单步：执行下一个节点后暂停；块算一个节点时用 `into: true` 进块）/ `breakpoints`（替换为 `ids`）/ `retry`（停在失败上时重做这一步；可带 `step` 换成新写法，见 game-test.md「失败停住后改了重试」） | `state`（`running` / `paused` / `idle`）、`at`（暂停所在步骤 id 和路径）、`vars`（此刻变量，截到 4000 字）、停在失败上时 `failure: {at, message}` |
| `gt.step` | `step` 可以是块（`if` / `loop` / `group` / `call`…）、可带 `vars` / `params`、`objects`（同场景的 `objects`，值是引用或来源字符串） | 单步同 game-test.md「操作」；块：后台跑成临时 run，回 `runId` |
| `gt.resolve` | game-test.md「操作」里的参数 + `conds: [{id?, cond}]`、`exprs: [{id?, expr}]`、`vars` | `conds: [{id, holds, parts: [{path, holds, actual, unresolved?}]}]`、`exprs: [{id, value?, type?, unresolved?, error?}]`。不等待、不稳住，只看这一刻 |
| `gt.validate` | `scenario`（路径）或 `script`（整份 JSON）、`deep`（默认 true：查函数、引用、路径，需要编辑器或游戏进程） | `ok`、`errors` / `warnings`：`[{id?, path, code, message}]`、`checked: {steps, calls, functions, refs, paths, apis, objects}`。不开游戏也能跑（引用的部件查 WBP 资产的控件树，`@.X` / `@.F()` 查类的反射，op 查属性类型：`part_missing` / `prop_missing` / `fn_not_callable` / `op_type`） |
| `gt.vars` | `scope`：`widget`（`target` 或 `class`）/ `class`（`name`）/ `subsystem`（`name`，省略列全部子系统）/ `player`（`which`：`gi gs gm ps pc pawn hud`）/ `object`（`ref`：对象引用）/ `lua`（`module`）；`values`（游戏开着时带此刻的值）、`functions`（默认 true）、`filter`、`offset` / `limit`（默认 60，最多 200） | `owner: {class, asset?, luaModule?}`、`groups: [{src: "cpp" / "bp" / "lua", title, class?, asset?, file?, items: [{name, path, type, kind: "prop" / "fn", readOnly, sig?, args?: [{name, type, constructible, why?}], callable?, why?, note?, line?, value?, dim?}]}]`、`total`、`hasMore`、`nextOffset`、`truncated?`。组顺序固定 C++ → 蓝图 → Lua；C++ 组按声明类分小节（离它最近的在前，引擎基类 `UUserWidget` / `AActor` / `UObject` 标 `collapsed`）；`dim`：像动画、计时（Anim / Time / Tick / Hover）的。Lua 组只有游戏开着时由实例表给出（文件扫描由面板做、按同样结构合并）。`subsystem` 不写 `name` 时返回 `subsystems: [{name, path, type, kind: "obj"}]`（游戏开着时）。最多 12000 字 |
| `gt.widgets` | `asset`（WBP 路径）或 `class`；`filter`、`offset` / `limit`（默认 200） | `asset`、`class`、`parent`（原生父类）、`selector`（整个屏 `WBP_X:.`）、`treeFrom?`（控件树继承自父 WBP 时是父 WBP 的路径）、`luaModule?`、`nodes: [{name, class, selector, depth, isVariable, text?, visibility?, container?: {entryClass?}, userWidget?}]`（`userWidget: true` 是嵌套的 WBP，里面的控件按它的类再调一次）、`total`、`hasMore?`、`nextOffset?`、`truncated?`。只在编辑器进程（GameTestEditor 模块）。读资产的 WidgetTree，不用开游戏。最多 12000 字 |
| `gt.api` | `query`、`category`、`src`（`builtin` / `cpp` / `lua`）、`readOnly`、`offset` / `limit`（默认 60） | `items: [{name, category, src, display?, sig, args, returns, readOnly, waits?, note?, file?, line?}]`、`total`、`hasMore`、`nextOffset?`、`truncated?`、`loadError?`（场景根里还有旧的 `_api.json` 时说明它已停用） |
| `gt.pick` | `action`：`start`（开始抓：`frames` 默认 true、`fps` 0.5–10 默认 2、`maxWidth` 默认 640、`quality` 30–95 默认 70、`ttlMs` 默认 60000、`withFrame` 马上带一帧）/ `stop` / `at`（`x`、`y` 视口归一化坐标，面板画面上点的那一下）/ `frame`（马上截一帧） | `start`：`active`、`recording`（录制中时游戏里的 Ctrl+Alt 点归录制器）、`frame?`、`frameError?`；`at`：同 `gt.inspect`，偏向按钮 / 勾选框（点到按钮里的文字时往上最多 4 层换成按钮），多 `via: "panel"`；没有 UMG 控件时多 `actor: {class, name, label?, nativeClass?}`（玩家视角射线打到的 Actor）；`frame`：`{jpg, width, height}`（jpg 是 base64）。会话是租约：面板隔一会儿再 `start` 续上，到 `ttlMs` 没续就停，不会一直截图 |
| `gt.watch` | `id`（面板起的名字）、`items: {键: {op, args}}`（`op` 只能是只读的 `gt.resolve` / `gt.vars` / `gt.inspect`，最多 16 项）、`intervalMs`（100–5000，默认 200）、`ttlMs`（默认 60000）；`stop: true` 取消 | `id`、`results: {键: 操作的返回或 {error}}`（登记时马上回一份完整的）、`intervalMs`。之后每隔 `intervalMs` 重算，变了的键才推 `gt.watch` 事件。同一个 id 再登记就是换查询兼续租；最多 32 个，满了挤掉最早的 |
| `gt.editrec.start` | `name` | 开始录 UE 编辑器操作（第 15 节），返回同 `gt.editrec.status`。只在开着界面的编辑器进程（GameTestEditor 模块）；正在录游戏操作时拒绝 |
| `gt.editrec.stop` | `save`（默认 true） | 同 `gt.record.stop`：`name`、`target: "editor"`、`steps`、`seconds`、`path?`（场景根下 `recorded/<名字>.json`，标签 `recorded`、`editor`）、`absolutePath?`、`preview`（前 20 步） |
| `gt.editrec.status` | `last`（默认 20） | `recording`、`target: "editor"`、`name`、`steps`、`seconds`、`modal?`（录到的模态框标题）、`last` |
| `gt.editrec.mark` | `text` | 插一条 `mark` |

### 推送

| 主题 | 什么时候 | 字段 |
| --- | --- | --- |
| `gt.flow` | 节点开始 / 结束、循环换轮、守护触发 / 结束、暂停 / 继续 | `runId`、`phase`（`enter` / `leave` / `iter` / `guard` / `guardEnd` / `pause` / `resume`）、`id`、`path`、`status?`（`passed` / `failed` / `skipped` / `already` / `warned`：附带 GM 出错只记一笔）、`iter?`、`guard?`、`ms?`、`waitMs?`（2.15.0，叶子结束时：起步前因为步间隔、UI 间隔等了多久）、`calls?`（子脚本里的步骤：外层到内层每个 call 步骤的 key）、`step?`（2.15.2，`enter` 时：子脚本里的和自动插的 `_pie.*` 步骤带上这一步的字段，不含数组，面板按它显示名字）、`vars?`（只在 `pause` 时） |
| `gt.pick` | 抓取中：画面变了（按 `fps`）；游戏里按住 Ctrl+Alt 点了一下（这一下不传给游戏） | `kind`：`frame`（`jpg`、`width`、`height`）/ `picked`（同 `gt.pick action=at` 的返回，`via: "game"`；没抓到时只有 `error`） |
| `gt.watch` | 登记的查询结果变了 | `id`、`seq`、`results: {变了的键: 结果}` |
| `gt.record` | 录编辑器操作也推这个主题 | 同游戏录制，多 `target: "editor"`；`gt.editrec.status` 的字段 |
| `gt.job` | 同 game-test.md「推送事件」 | 多 `at`（当前步骤 id）、`guards`（{id: 次数}，面板画在守护右上角的圆底角标上，超过 999 显示 999+） |

## 11. 报告

- 每步 `id`、`path`；报告仍是按执行顺序的平铺列表：块结束时记一条 `block: true` 的记录，块里的步骤各记各的，面板按 `path` 前缀挂到块下面；循环里的记录带 `iter`（从 0）。没走的分支不记录，`disabled` 的步骤记 `disabled`，没轮到的记 `skipped`。
- `payload.guards`、`payload.invoke`、`payload.object`、`payload.cond`（判断的每一项：`path`、`holds`、`actual`、`unresolved?`）、`payload.vars`（这一步引用的 `$变量` 和它写的变量——`set` 的 `var`、`saveAs`、循环的 `as`——在这一步结束时的值，`{名字: 值}`；块不列子步骤的；只有通过 / 失败的步骤有；取不到的不写；超过 300 字的值给截过的文字，一步合计约 2000 字，超出标 `_truncated: true`）。
- `timing`（2.15.0，叶子步骤）：`delayMs` 步间隔、`uiGapMs` UI 操作间隔、`settleMs` 稳住、`runMs` 执行，为 0 的不写，见 game-test.md「每步时间拆开」。
- 历史（`history.json`）按 id 记失败步骤。

## 12. 错误码（`gt.validate` 和运行失败的 `code`）

`unknown_field`、`unknown_action`、`bad_type`、`dup_id`、`call_missing`、`call_cycle`、`call_depth`、`var_undefined`、`param_missing`、
`expr_syntax`、`expr_type`、`expr_not_readonly`、`path_missing`、`unresolved`、`fn_missing`、`fn_not_callable`、`arg_missing`、`arg_type`、`arg_object`（对象参数来源不可重找）、
`api_missing`、`api_renamed`、`gm_failed`、`event_watch_missing`、`event_unknown`、`event_field`、`event_contract`、`event_seq`、`event_none`、`event_count`、`lua_error` / `lua_result_too_big` / `luafn_missing`、`lua_global_write`（warning：Lua 节点改游戏全局表）、`lua_disabled`、`guard_max`、`guard_stuck`、`schema_too_new`。
对象引用、属性路径、判断项的错误码（`ref_not_found`、`ref_ambiguous`、`part_missing`、`prop_missing`、`op_type`、`path_syntax`……）见 game-test-ref.md 第 10 节。旧写法报的错误码（`schema_old`、`path_old`、`selector_removed`、`cond_removed`……）说明按哪种新写法改，对照见 game-test-history.md。

## 13. 版本要求

- 需要 UELink ≥ 2.12.0（调函数复用 `ue.call` 的参数打包，读 Lua 模块、调 Lua 函数、看 Lua 报错用 UELink 的操作）。
- 面板 UE 插件按 `gt.health.version` 判断 GameTest 版本，旧版缺的节点只能编辑、提示升级后再跑；各能力从哪个版本开始有见 game-test-history.md 和 `plugins/GameTest/CHANGELOG.md`。

## 14. 代码结构（扩展点）

用户要求（2026-11-18）：模块化、框架化，方便后续扩展。新能力一律**注册**到对应的表里，不在执行器、条件、表达式的主流程里加 `if/else` 分支。

| 扩展点 | 接口 | 注册表 | 一个实现一个文件 |
| --- | --- | --- | --- |
| 块（`if` / `loop` / `call` / `group` / `set` / `break`…） | `IGameTestBlock`：`Validate`、`Enter`、`Tick`（返回 继续 / 进子节点 / 完成 / 失败）、`Leave` | `FGameTestBlockRegistry`（按 `action` 名） | `Core/Flow/Blocks/GameTestBlock<名字>.cpp` |
| 条件判断（`onScreen`、`number`、`field`、`value`、`api`、`expr`…） | `IGameTestCheck`：`Keys`、`Validate`、`Evaluate(ctx) → {holds, actual, unresolved}`、`IsNegative` | `FGameTestCheckRegistry` | `Observe/Checks/GameTestCheck<名字>.cpp` |
| 取值来源（`@gi` `@sub` `@actor` `@luaMod` `@cvar`…） | `IGameTestValueSource`：`Prefix`、`Resolve(path, ctx) → FGameTestValue` | `FGameTestValueSourceRegistry` | `Observe/Sources/GameTestSource<名字>.cpp` |
| 表达式内置函数 | `FGameTestExprFunction`：名字、参数个数、只读、`Call` | `FGameTestExprRegistry` | `Core/Expr/Functions/GameTestExpr<分类>.cpp` |
| 自带接口 | `IGameTestApi`：名字、分类、参数、返回、只读、`Call(args, ctx)`（可返回「还在等」） | `FGameTestApiRegistry` | `Api/Builtin/GameTestApi<分类>.cpp`（一个分类一个文件） |
| run 观察者（失败分诊、失败前回放、性能采样） | `IGameTestRunObserver`：`OnRunBegin`、`OnFrame`（每帧，调试暂停时也调）、`OnStepFailed(记录, {runDir, stepDir, flow})`、`OnRunEnd(报告)`；不改执行器主循环 | `FGameTestRunObservers`（按名字，登记顺序即调用顺序） | `Core/Run/` 或所属功能的目录（如 `Core/Triage/GameTestTriageObserver.cpp`、`Shot/GameTestFrameRing.cpp`） |
| 事件来源（`events.watch` 的 `track`、`luaFn`；委托和日志在录像带本身） | `IGameTestEventSource`：`GetKey`（步骤上的字段名）、`Start(录像带, 字段值, ctx)`、`Tick`（每帧，run 观察者调）、`Stop`、`Validate` | `GameTestEventSources` | `Core/Events/Sources/GameTestEventSource<名字>.cpp` |
| 失败类别 | `IGameTestFailTriage`：`GetKey`（类别名）、`Priority`、`Matches(输入)`、`Fill(输入, 结果)`（下一步怎么办、候选） | `FGameTestTriageRegistry`（按优先级从小到大取第一个认的） | `Core/Triage/GameTestTriage<类别>.cpp` |
| 可选依赖（GAS、CommonUI、EnhancedInput…） | 可选模块启动时往上面的注册表里加 | — | `GameTest<依赖>` 模块 |

- 统一的值类型 `FGameTestValue`（数字、字符串、布尔、null、数组、对象、向量、对象弱引用、unresolved + 原因），条件、表达式、接口、`obj.call` 都用它，不各自转 JSON。
- 运行上下文 `FGameTestFlowContext`：变量作用域栈、参数、`objects`、当前世界 / 客户端、守护栈、报告写入器，显式传进各扩展点，不用全局变量。
- 执行器只认「节点」：栈帧 = {块实现, 块状态, 子节点位置}；等待、守护、超时、`onFail`、报告、推送是执行器的公共逻辑，块不自己处理。
- 每个扩展点的注册表能列出全部实现（名字、说明、参数），`gt.actions`、`gt.api`、`gt.validate` 和面板的节点面板都从注册表生成，不另写清单。
- 面板 UE 插件同理：节点类型、条件编辑行、接口选择器按「一种一个文件 + 注册表」写（`gt-script/blocks/*.ts`、`gt-cond/checks/*.tsx`），数据层 `gt-script.ts` 只做脚本读写和结构操作，不含界面。

## 15. 录 UE 编辑器操作（`editor.*`）

录制和回放都在 GameTestEditor 模块（类型 Editor），主模块不依赖编辑器；游戏进程、后台编辑器里没有 `editor.*`，写了会被告知「只能在开着界面的编辑器里跑」。

**能按语义录就不按界面录**：

| 操作 | 录成 | 听哪个事件 | 回放 |
| --- | --- | --- | --- |
| 打开关卡 / 资源 | `editor.open {map}` / `{asset}` | `FEditorDelegates::OnMapOpened`、`UAssetEditorSubsystem::OnAssetEditorOpened` | 关卡同 `level.load`；资源经 UELink `asset.open` |
| 关卡里选中 Actor | `editor.select {actors: ["actor:<标签>"]}` | `USelection::SelectionChangedEvent`（静下来 0.15 秒再看最终选中了谁；空选中、刚放的 Actor 被自动选中不录） | 经 UELink `editor.select`（还收 `assets`、`focus`） |
| 改属性 | `editor.prop {object, path, value}`，`hint.from` 是改之前的值 | `FCoreUObjectDelegates::OnObjectPropertyChanged`（拖滑条的中间值不录，连着改同一个属性合成一步） | 自己包一个事务（`FScopedTransaction`）写进去，编辑器里 Ctrl+Z 能撤销 |
| 放 Actor | `editor.spawn {class, location, rotation?, label}` | `GEngine->OnLevelActorAdded`（只认编辑器关卡；下一帧写，标签和位置已定） | 经 UELink `editor.spawn`，标签设成 `label`；关卡里已有同标签的直接失败（多半是上次回放留下的） |
| 保存 | `editor.save {assets: [包名]}` | `UPackage::PackageSavedWithContextEvent`（自动保存不录） | 经 UELink `asset.save` |
| 编译蓝图 | `editor.compile {asset}` | `GEditor->OnBlueprintPreCompile`（同一个蓝图两秒内只录一次） | 经 UELink `bp.compile`，编译有错就失败，`payload.compile` 是编译结果 |
| 快捷键 | `editor.command {name, asset?}` | 反查 `FUICommandInfo`（`FInputBindingManager`） | 按名字找命令，在资源编辑器 → 其他开着的资源编辑器 → 关卡编辑器的命令表里执行；`console` 是控制台命令 |
| 其他点击 | `editor.click {tab, widget, text?, nth?, suggest?}` | `IInputProcessor` | 每 0.2 秒找一次，找到就点控件中心 |
| Ctrl+Alt 点 | `editor.assert {tab, widget, text?, nth?}` | 同上（这一下不传给编辑器） | 等到这个控件出现；也能写 `asset` + `check`（`compiled` / `saved` / `open`）查资源状态 |

- **对象怎么写**：关卡里的 Actor 写 `actor:<大纲里的标签>`，组件写 `actor:<标签>/<组件名>`；资源（含蓝图类默认对象 `Default__X_C`）写对象路径。
- **界面控件怎么写**：不写 Slate 路径（布局一换就变），写 `tab`（停靠页标签链，外到里用 `>` 连，例如 `WBP_Shop>Details`；不在停靠页里时改写 `window`，窗口标题里包含的字）、`widget`（Slate 类型，SButton…）、`text`（控件里的字）、`nth`（同样条件的第几个，从 0 数）。
- **点击和快捷键先挂 0.5 秒**：这段时间里有了语义事件（点「编译」按钮引出编译事件、Ctrl+S 引出保存）就只留语义步骤。视口、细节面板、大纲、内容浏览器、图表里的点击不录（它们引出的选中、改属性另有事件）；游戏界面里的操作归游戏录制。
- **换成命令**：按钮上的字和某个命令的显示名对得上时，`editor.click` 带 `suggest: {commands: ["上下文.命令"…], asset?}`，面板提示「这个按钮背后是命令，换成命令更稳」，换成 `editor.command`。
- **模态框**：录到模态框插一条 `mark` 提醒。模态框是嵌套消息循环，回放时 GameTest 的每帧回调能不能在里面跑**还没在本地 5.4 / 5.8 验证**；`editor.click` 点出模态框时会停在这一下，直到模态框关掉。
- **改资产的脚本**：会改关卡和资源，建议在干净的工作区跑，跑完不想要就撤销或还原。
- 步骤的 `hint.via`：`event`（编辑器事件）、`ui`（界面点击）、`key`（快捷键）、`pick`（Ctrl+Alt 点）；`hint.label` 是给人看的名字。
