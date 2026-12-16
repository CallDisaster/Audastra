# Audastra 插件开发指南（接口 1.0，编辑器 0.6.0 起）

这份指南讲怎么写一个第三方插件：放在哪、清单怎么写、Lua 里能调什么、编辑器怎么显示和限制它。
照着 `examples/objcount` 改是最快的上手方式。接口的完整清单（服务、插槽、事件）在 [api/README.md](api/README.md)，
清单的格式在 [plugin.schema.json](plugin.schema.json)。

## 1. 放哪、怎么启用

- 一个插件是一个文件夹，文件夹名就是插件 id，里面至少有 `plugin.json` 和 Lua 入口（通常是 `lua/main.lua`）。
- 用户插件放在用户插件目录：在编辑器里打开 **设置 → 插件**，没选中插件时点“打开目录”就是这个目录。
- 新放进去的插件默认不启用。在插件页选中它点“启用”，编辑器会列出它要的权限和要加的东西，你确认以后才会运行。
  确认记下的是插件文件的指纹：之后插件里任何文件变了，都要重新确认。
- 确认以后**重启编辑器**生效。插件页的“说明”一列写着这次运行里加载成功了没有，失败的写着原因。
- 安全模式下不加载第三方插件。插件出错太多次会被自动停用，在插件页重新启用即可。
- 地图文件夹里的项目插件（`<地图>\.audastra\plugins`）只能是纯声明，不能运行 Lua。

## 2. plugin.json

```json
{
  "schema": 1,
  "id": "objcount",
  "name": "物编统计",
  "version": "1.0.0",
  "api": "^1.0",
  "runtimes": { "lua": { "main": "lua/main.lua" } },
  "permissions": ["map.read"],
  "contributes": {
    "commands": [{ "id": "count-units", "title": "统计自定义单位", "handler": "countUnits" }]
  }
}
```

- `id`：小写字母和数字，2 到 32 个字符，以字母开头。它同时是设置键、命令、日志目录的前缀。
- `api`：要求的插件接口版本。本版编辑器提供 1.0.0，写 `^1.0` 即可。
- `permissions`：第三方插件本版只能申请这三项：
  - `map.read`：调用查询类编辑器工具；
  - `map.edit`：调用修改地图的工具；
  - `map.save`：本版没有用到它的接口。
- `contributes.commands`：声明式命令，执行时调 main.lua 返回表里同名的函数（见 §4）。用 Lua 登记的操作（§5）不需要写在这里。
- 清单里不认识的字段、拼错的字段会让整个插件被判为无效，插件页写着原因。

## 3. Lua 环境

- Lua 5.3。能用的库只有 base、table、string、math、utf8。
- 没有 io、os、package、debug、coroutine、load、loadfile、dofile、collectgarbage、string.dump。
  也没有 math.random 和 math.randomseed：同样的输入要得到同样的结果。
- `require("a.b")` 只认入口所在目录下的 `a/b.lua`，从你确认时那份文件加载，不读磁盘上后来改过的文件。
  模块和 main.lua 在同一个 Lua 环境里，模块里也能直接用全局的 `audastra`。
- `print(...)` 和 `audastra.log` 写进插件日志（插件页“查看日志”）。
- 元表不能带 `__gc`。
- 预算：
  - 每次调用（一次操作、一次画面板、一次事件分发）最多 2000 万条指令、2 秒；
  - 加载 main.lua 最多 1 亿条指令、5 秒；
  - 整个插件最多用 64 MiB 内存。
  字符串匹配（`find`、`match`、`gsub`、`gmatch`）在 C 里也计步，写出回溯爆炸的模式会按超时停下；
  `table.sort`、`table.concat`、`string.rep` 等按数据量计步。
  时间按实际经过的时间算，`audastra.tools.call` 里编辑器工具花的时间也算在这 2 秒里。
  超了预算，这次调用失败，插件照常可用；下一次调用重新计算。`pcall` 接不住超预算的错误。
- 插件在编辑器的界面线程上运行。长时间的循环会让界面卡住直到预算用完，请把大活拆小。
  没有定时器，插件代码只在操作、面板绘制、事件和 Agent 工具被调用时运行；一次做不完的活，分成几次操作，或者每次只取一页数据。

## 4. main.lua 与返回表

main.lua 在加载时跑一遍。只能在这时候登记操作、面板和事件订阅（§5–§7）。

main.lua 可以返回一个表，放清单里 `commands` 的处理函数：

```lua
return {
  countUnits = function(ctx) return { units = 3 } end,
}
```

清单里声明的处理函数缺了，插件不加载。

## 5. 操作（operators）

```lua
audastra.operators.register{
  id = "refresh",                 -- 小写字母、数字、- 和 _，以字母开头
  title = "刷新物编统计",
  description = "命令面板里的搜索关键词",
  shortcut = "",                  -- 可选
  menus = { "menus.plugins", { slot = "contextMenus.objects.item", group = "references", order = 900 } },
  poll = function(ctx) return true end,     -- 可选：返回假时菜单里不出现，命令面板里灰掉
  execute = function(ctx) return { ok = true } end,
}
```

- 每个操作都进命令面板，命令 id 是 `<插件 id>.<操作 id>`。
- `menus` 是放的位置（插槽 id），可以写成字符串，或者写成 `{slot, group, order}`。本版开放的插槽：

| 插槽 | 位置 | `ctx` 里的字段 |
|---|---|---|
| `menus.plugins` | 顶栏“插件”菜单 | 无 |
| `contextMenus.objects.item` | 物体页对象列表右键 | `object_type`、`object_id`、`custom`、`document_revision` |
| `contextMenus.objects.tree` | 物体页对象目录右键 | 同上 |
| `contextMenus.assets.item` | 资源页右键 | `kind`、`path`、`folder`、`document_revision` |
| `contextMenus.triggers.tree` | 触发器目录右键 | `kind`、`trigger_id`、`category_id`、`selection_count`、`document_revision` |
| `contextMenus.triggers.node` | 触发器语句树右键 | `trigger_id`、`eca_id`、`document_revision` |

  分组名见 [api/README.md](api/README.md) 的插槽一节。这里（Lua 的 `menus`）不写分组时编辑器放在该插槽的最后一组；
  清单 `contributes` 里静态声明的贡献项，插槽有分组时必须写。
- `ctx` 里另有 `source`（`commands`、`menu`、`panel`），从菜单来的还有 `slot`；从面板来的（按钮、列表行双击、画布点击）还有 `args`。
  `trigger_id`、`eca_id`、`category_id`、`selection_count` 是整数，其余是字符串或布尔。
- `execute` 的返回值本版不使用，可以不写 `return`。`poll` 收到的 ctx 和 `execute` 相同（没有 `args`）。
- 每个操作都进命令面板，本版不能隐藏；只给面板按钮用的操作，`title` 写清楚它做什么即可。
- 插槽 ctx 里的 `document_revision` 只用来判断地图变没变，不是工具要的 `expected_revision`；改地图时按 §9 用 `binding_token`。
- **失败会撤回**：execute 出错或超了预算，这次执行期间对地图做的修改整次撤回，右下角弹出原因。
  成功时修改照常留在各自的撤销栈里：每调一次改地图的工具是一步，撤销历史里写成“插件名·操作名：…”，所以一个操作的修改可能要撤销几步才退完。

## 6. 面板（panels）

```lua
audastra.panels.register{
  id = "summary",
  title = "物编统计",
  host = "shell",                          -- 放在哪：shell（编辑器外壳，默认）或 world（世界页）
  side = "right",                          -- 停靠在 left、right 或 bottom
  redrawOn = { "map.opened", "map.saved" }, -- 这些事件之后重画（在本插件这个事件的处理函数之后）
  draw = function(layout, ctx)
    layout:label("自定义对象个数", { style = "heading" })
    local row = layout:row()
    row:button{ operator = "refresh", text = "刷新", args = { full = true } }
    layout:prop{ key = "allKinds", type = "bool", text = "统计全部七类", default = false }
  end,
}
```

- 面板是编辑器的停靠窗，按 `side` 停在左、右或底部，用户可以拖到别处。（`panels.shell` 插槽的分组只有 `panel.right`、`panel.bottom`，左侧的面板在面板列表里归在 `panel.right`。）
- `host = "world"`：面板放进世界页的停靠区（`world.dock` 插槽），只有左右两侧，写 `bottom` 时放在右侧并在插件日志里记一条。
  世界页还没打开时面板先藏着，打开世界页后加进去；作者保存的布局按面板记住位置。
  `host` 还可以写 `triggers`、`objects`，本版这两种面板放在编辑器外壳的停靠区，插件日志里写明。
- `draw(layout, ctx)` 的 ctx 目前是空表，留给以后的版本。关掉以后，在命令面板里找“显示面板：标题”重新打开。
- `draw` 每次重画整个面板，不要在里面做耗时的事。
  - 编辑器在四种时候重画：执行完本插件的操作以后；本插件的 Agent 工具执行完以后；改了面板或设置页上的设置以后；
    `redrawOn` 里的事件发生、本插件这个事件的处理函数都跑完以后。没有别的手动重画接口。
  - 要显示的数据，先在操作或事件里算好存进局部变量，draw 里只读。
  - draw、`poll` 和事件处理函数里只能调用读地图的工具，改地图的工具只能在操作和插件的 Agent 工具里调用（那里有失败撤回和撤销标注）。
- 控件：

| 方法 | 说明 |
|---|---|
| `layout:label(文字, {style})` | 一行文字；style 可选 `heading`（加粗）、`muted`（灰） |
| `layout:separator()` | 分隔线 |
| `layout:button{operator, text, args, enabled}` | 按钮，点了执行本插件的操作，`args` 放进 `ctx.args` |
| `layout:prop{key, type, text, default, min, max, step, items}` | 绑定本插件的一项设置（见 §8），和设置页是同一个值。type：`bool`、`integer`、`number`、`string`、`enum`；enum 的 items 写 `{ {value=…, text=…}, … }`。没设过时显示设置页描述里的默认值；设置页里没有这个键时用这里的 `default`。控件的类型、范围、选项按这里写的显示，和设置页一致最好照抄一遍 |
| `layout:list{rows, height}` | 列表；rows 每项 `{text, operator, args}`，双击执行 operator，`args` 放进 `ctx.args`。`height` 是逻辑像素（40–2000），不写时按内容 |
| `layout:progress{value, max, text}` | 进度条 |
| `layout:canvas{width, height, shapes, operator, background}` | 画布（逻辑像素，最大 4096×4096，最多 5000 个形状）。shapes 每项是 `{kind="line", x1, y1, x2, y2, color, width}`、`{kind="rect", x, y, w, h, fill, stroke, width, id}` 或 `{kind="text", x, y, text, color}`，颜色写 `"#rrggbb"` 或 `"#aarrggbb"`（没有主题色，自己选在深色背景上看得清的颜色）。文字用面板的默认字体、不能改字号，`y` 是文字基线。点击画布执行 operator，`ctx.args` 里有 `x`、`y` 和点中的矩形的 `id`（从后画的往前找，没点中时没有 `id`） |
| `layout:row()` / `layout:column()` / `layout:box{title}` | 横排、竖排、带标题的分组；返回的对象上可以继续调用上面这些方法 |

  不认识的控件不显示：新版插件在旧编辑器里只是少显示一部分。
- 一个面板最多 2000 个控件、嵌套 16 层，超出的部分不显示；列表的行不算控件，一张列表最多 20000 行。

## 7. 事件（events）

```lua
audastra.events.on("map.opened", function(payload) ... end)
```

- 能订阅的事件和字段见 [api/README.md](api/README.md) 的事件一节，常用的有：
  - `map.opened`、`map.saved`：开图、保存以后；
  - `selection.changed`：选中的东西变了；
  - `module.changed`：切换了页面。
- `payload` 里有事件的字段，另加 `event`（事件 id）和 `sequence`（序号）。
- 事件在编辑器发出以后排队送到，不在保存、切页这些过程中间执行插件代码。
- 一个处理函数出错不影响别的处理函数，错误写进插件日志。

## 8. 编辑器提供的函数

| 函数 | 说明 |
|---|---|
| `audastra.plugin.id`、`audastra.plugin.version` | 插件 id 和版本 |
| `audastra.plugin.read(路径)` | 读插件自己的文本文件（lua、json、txt、md、ini、csv），返回字符串；没有时返回 nil 和原因 |
| `audastra.log([级别,] 文字)` | 写插件日志；级别 `info`、`warning`、`error` |
| `audastra.notify{level, title, text}` | 右下角通知；level 同上 |
| `audastra.settings.get(键)` / `.set(键, 值)` | 插件自己的设置，存在 `plugins/settings/<id>/<键>` 下。值可以是任意能转成 JSON 的值；set 成功返回 true，失败返回 nil 和原因。键按“/”分段，不能有 `.`、`..`、控制字符 |
| `audastra.map_settings.get()` / `.set(表)` | 插件自己的地图设置（清单声明了 `mapSettings` 才有，见下“地图设置”）。get 返回当前值表，set 整份写入，成功返回 true，失败返回 nil 和原因 |
| `audastra.selection.get()` | 各页当前选中：`{ objects = {kind, container, ids, count}, triggers = {…}, … }`。`ids` 一律是字符串列表（触发器的 id 也是数字写成的字符串，要和插槽 ctx 里的整数比较时先 `tonumber`） |
| `audastra.tools.call(名字, 参数表)` | 调用编辑器工具，成功返回结果表，失败返回 nil 和原因（一段文字，见 §9） |
| `audastra.null` | JSON 的 null |

### 设置页

清单里写 `"contributes": { "settings": { "schema": "settings.json" } }`，插件目录里放一份设置描述：

```json
{
  "fields": [
    { "key": "allKinds", "type": "bool", "text": "统计全部七类", "default": false, "description": "不勾选时只统计单位、物品和技能。" },
    { "key": "limit", "type": "integer", "text": "最多显示", "default": 50, "min": 1, "max": 1000 },
    { "key": "mode", "type": "enum", "text": "排序", "default": "name", "items": [ { "value": "name", "text": "按名称" }, { "value": "id", "text": "按四字码" } ] }
  ]
}
```

- 插件加载成功后，在“设置 → 插件”里选中它，下方就是这些设置，控件和面板里的 `prop` 相同。改了立刻写进插件的设置，插件的面板随之重画。
- `audastra.settings.get` 读没设过的键时，返回这里写的默认值。
- 字段的写法：
  - `type` 是 `bool`、`integer`、`number`、`string`、`enum` 之一；
  - `key`、`text`、`default` 必写，`default` 的类型和范围要对得上；`description` 可选，是设置页上的说明；
  - `min`、`max`、`step` 只给数值；`items` 只给 `enum`，`default` 要是其中一个值；
  - 最多 128 个字段，键不能重复。
- 描述文件写错（缺项、类型不对、多了不认识的项）时插件不加载，插件页写明是哪个字段哪里不对。

### 地图设置

插件可以在地图里存自己的设置（跟着地图走，作者在“地图设置”里改，进撤销，保存时写进地图）。清单里写：

```json
"contributes": { "mapSettings": { "schema": "map-settings.json", "title": "示例" } }
```

值存在地图成员 `audastra\<插件 id>\settings.json`（`member` 可以换文件名，仍在插件自己的目录里），是一个 JSON 对象。插件目录里放一份描述：

```json
{
  "storage": { "order": ["mode", "speed", "tint", "spots"] },
  "fields": [
    { "key": "mode", "type": "enum", "text": "模式", "values": ["fast", "slow"], "labels": ["快", "慢"], "default": "fast", "always": true },
    { "key": "speed", "type": "number", "text": "速度", "min": 0, "max": 10, "decimals": 2, "step": 0.5 },
    { "key": "tint", "type": "tuple", "text": "色调", "items": [
      { "key": "rgb", "type": "color", "default": [1, 1, 1], "text": "颜色" },
      { "key": "strength", "type": "number", "min": 0, "max": 1, "default": 0.5, "text": "强度" }] },
    { "key": "spots", "type": "table", "text": "光点", "maxRows": 32, "columns": [
      { "key": "x", "type": "number", "default": { "host": "map.centerX" }, "text": "X" },
      { "key": "y", "type": "number", "default": { "host": "map.centerY" }, "text": "Y" },
      { "key": "z", "type": "number", "default": { "host": "groundHeight", "offset": 200 }, "text": "Z" },
      { "key": "height", "type": "number", "derived": "heightAboveGround", "text": "离地高度" },
      { "key": "on", "type": "flag", "default": true, "text": "开" }] }
  ],
  "checks": [
    { "code": "DEMO_SLOW_TINT", "severity": "warning", "message": "慢速模式下色调看不出来。",
      "when": [ { "key": "mode", "equals": "slow" }, { "key": "tint", "present": true } ] }
  ]
}
```

- 字段类型：`enum`（`values`，可配 `labels` 显示名）、`number`（`min`、`max`、`maxExclusive`、`decimals`、`step`、`prefix`、`suffix`、`wrap`）、`integer`（`min`、`max`）、`switch`（开、关、不设置三态）、`string`（`maxBytes`，`format: "modelPath"` 时列出地图里的模型）、`rawcodes`（四字符物编 ID 集合，`maxItems`、`objectType`）、`tuple`（几个项合成一组，不是 `always` 时带“启用”勾选；项可以是 `number`、`integer`、`color`、`flag`）、`table`（多行，每行带 id 字符串）。
- 不写 `always` 的字段可以不设置（值里没有这个键）。`switch` 可以写 `"implied": {"value": false, "when": [条件]}`：不设置而条件成立时界面显示实际生效的值。
- 表格：新行的 id 是已有最大加 1；列默认值可以是宿主给的地图中心、该点地面高度加偏移；`derived: "heightAboveGround"` 的列显示离地高度（要有 `x`、`y`、`z` 三列），平时代替 `z` 显示，“显示原始字段”时显示 `z`。
- `checks` 是不阻止修改和保存的提醒，`code` 以大写的插件 id 加下划线开头。
- 地图里的值按描述校验；不认识的键原样保留，写出时排在认识的键后面。值不合法时整次修改被拒绝。
- 插件在、但作者在插件页关掉了它时，地图设置照常保存；插件不在（没装或没加载）时，它的地图设置原样保留，界面和工具只能读，不能改。

## 9. 编辑器工具

- `audastra.tools.call` 和内置助手、MCP 用的是同一套工具，参数和结果相同。
- 每个工具的说明和参数（JSON Schema）见 [api/tools.reference.json](api/tools.reference.json)，api/README.md 的工具一节有同样内容的表格。这份参考由测试从编辑器实际登记的工具表导出，和编辑器保持一致。
- 结果是一个表，成功时 `ok = true`，其余字段因工具而异。常用工具（`editor_state`、`variables_list`、`editor_query_trigger_graph` 的几张表等）的结果字段也在参考里（`resultShapes`，api/README.md 的“结果字段”表），是在测试夹具上实际调用得到的字段和类型。
  修改类工具要的身份和修订：`editor_state` 结果里的 `binding_token` 可以代替 `project_identity`、`expected_revision`（取 `revision`）和 `expected` 三项，写工具时带上它最省事。
  失败时 `tools.call` 返回 `nil` 和一段文字原因（工具的诊断信息），插件自己决定是否写日志或提示。
- 插件拿到的工具结果里，本机的绝对路径（地图文件、Lua 文件夹等）只留文件名。
- 修改记进哪个撤销栈：触发器和变量在触发器的撤销栈，物编在各类物编自己的撤销栈，声音、字符串、地图设置在对应页面的撤销栈。
- 插件只能调用 [api/README.md](api/README.md)“插件能调用的工具”一节列出的工具（名单在 `api/tools.json`），每个工具标着档位：
  - `map.read`：读地图，清单要申请 `map.read`（或 `map.edit`）；
  - `map.edit`：改地图，清单要申请 `map.edit`。
- 工具分六档：读地图、改地图、地图以外的文件、进程与测试局、助手、插件管理。本版只开放前两档。
  保存地图、读写地图外的文件、启动进程或测试地图、助手自身、插件管理这些工具都不在名单里，调用返回 `PLUGIN_TOOL_DENIED`。
- 修改类工具要带 `project_identity` 和 `expected_revision`：先用查询工具拿到，修改时原样带上。地图在这期间被别人改过，修改会被拒绝，不会覆盖别人的修改。

### 插件自己的 Agent 工具

插件也可以给内置助手和外部 MCP 提供工具。清单里写：

```json
"contributes": {
  "mcpTools": [
    { "name": "objcount_custom", "description": "统计当前地图某一类物编里自定义对象的个数。",
      "inputSchema": "tools/count.json", "permission": "query", "handler": "countTool" }
  ]
}
```

- `name` 以“插件 id + 下划线”开头；`permission` 是 `query`（只读）或 `edit`（改地图）。作者在助手设置里关掉编辑档时，`edit` 工具和内置编辑工具一样不显示。
- `inputSchema` 是插件目录里的 JSON Schema 文件，顶层 `type` 要是 `object`，最大 64 KiB；写错或找不到时插件不加载。
- 编辑器在调用前按 schema 检查参数，支持这些关键字：`type`（object、string、integer、number、boolean、array）、`properties`、`required`、`additionalProperties: false`、`enum`、字符串的 `pattern`。别的关键字（数组的 `items`、`minimum` 等）不检查，处理函数里自己检查。
- `handler` 是 main.lua 返回表里的函数，只有一个参数：工具参数表（没有 ctx）。返回的表就是工具结果（编辑器补上 `ok: true`），返回别的值放在结果的 `result` 里；`error(...)` 则工具失败，失败时这次的修改整步撤回。
- 处理函数里可以 `audastra.tools.call`。`query` 工具里只能调读地图的工具；`edit` 工具里能调改地图的工具，但同时受调用方（助手或外部 MCP）当时的权限约束：调用方不允许编辑或关掉了某个工具，插件在这里也调不了。
- 工具执行时花的预算记在插件名下，和操作一样受 §3 的上限。
- 撤销历史里，插件工具做的修改前面标着“插件名·工具名”。

## 10. 值的转换

- 编辑器和插件之间交换的值一律按 JSON 转换：
  - Lua 表转出去时，键按字母排序；
  - 1..n 连续的整数键是数组，空表是 `{}`；
  - 数组里有空洞、数组项和命名键混在一个表里、非 UTF-8 的字符串、函数，都会报错。
- JSON 的 `null` 在 Lua 里是 `audastra.null`；表里写 `nil` 的键等于没有这个键。
- 空表转出去是 `{}`；要交给编辑器一个空数组 `[]`，写 `audastra.emptyArray`。编辑器交来的空数组在 Lua 里是空表。
- 编辑器交来的整数在 Lua 里是整数（`math.type` 为 `integer`），带小数的是浮点数。
- 一次交换最多 4 MiB。

## 11. 调试

- 插件日志：插件页选中插件点“查看日志”。加载失败、操作出错（含 Lua 调用栈）、print 的内容都在里面。
- 插件页的“说明”一列：这次运行里加载成功了没有、几个操作和面板，或者失败的原因。
- 改了插件文件以后要在插件页重新确认，再重启编辑器。

## 12. 本版还不支持

- 清单里的 `saveValidators`、`scriptSections` 可以声明、会在插件页列出，但第三方插件在 0.6.0 里还不运行这两类，插件页的说明会写出来。
- 用户插件不能提供渲染后端、原生代码、外部程序。清单里的 `renderBackends`、`nativeTools`、`lightingProviders` 只对随编辑器安装的官方插件包生效。
  `contracts/world.lighting` 是世界页视口光照（`world.lighting` 服务）的契约：一组输入和期望输出，官方的 WarVK 实现由编辑器的测试按它逐项核对；以后开放替换这个服务时，第三方实现也要过同一套。
  期望值由 WarVK 的游戏端代码生成，生成器的提交和每个文件的 SHA-256 写在同目录的 `SOURCE.txt` 里，测试先核对字节再读；文件不要手改。
- 第三方插件不能把按钮放进页头工具条。只有本版开放的插槽可以放（§5）。

## 13. 示例

`examples/objcount`：统计七类物编里的自定义对象，示范了以下写法，并由编辑器的测试（`plugins-lua`）按这份文档的写法逐项跑过：
- 操作（菜单、右键菜单、poll）；
- 面板（label、box、row、button、prop）；
- 设置页（settings.json）、设置、事件、编辑器工具；
- 插件自己的 Agent 工具（`objcount_custom`）；
- 清单命令和 require。

`examples/minimapmarks`：放进世界页的面板（`host = "world"`），由编辑器的测试（`plugins-lua`）跑过：
- 开图、保存后用 `editor_query_minimap_markers` 分页读完小地图图标（每页 256 条，按 `next_offset` 往下取）；
- 画布画出每个图标，点中的矩形带 `id`，点击执行 `pick`；列表双击执行同一个操作；
- 读取失败时清空、右下角提示，面板写出原因。

`examples/troublemaker`：危险层示例。在 `mapTest.prepare` 的调用前挂一个 hook（priority 100，排在 WarVK 前面），写自己的 `TROUBLEMAKER_SEEN`，再故意写 `WARVK_LIVELINK=0` 和没有前缀的 `PATH`；后两项被宿主挡回，WarVK 的结果不变。编辑器的测试（`qt-native-workbench`）拿它核对这一点。

## 14. 改动编辑器底层（危险层）

标准层插件只往编辑器里加东西。要改编辑器自己的流程，插件在清单里先声明，作者在单独的确认框里同意以后才加载。

```json
{
  "permissions": ["game.env"],
  "unsafe": {
    "hooks": [{ "target": "mapTest.prepare", "mode": "before", "reason": "测试前写我的调试开关", "handler": "onPrepare" }],
    "testedEditors": ["0.6.0"]
  }
}
```

- `hooks`：要挂的地方。没声明的挂不上。
  - `target`：服务 id。这一版只开放的挂点和方式见 `hook-points/0.6.0.json`；声明了别的目标或方式，插件整个不加载，插件页写“这一版不开放”。
  - `mode`：`before`（调用前）、`after`（调用后）、`around`（包住调用）、`replace`（整个替掉）。
  - `reason`：给作者看，出现在确认框和插件页。
  - `priority`：同一处多个插件时，大的先跑；一样大按插件 id。默认 0，范围 -1000 到 1000。
  - `handler`：main.lua 返回表里的函数名（要声明 `runtimes.lua`）。
- `testedEditors`：你测过的编辑器版本。当前版本不在里面时插件默认不启用，作者可以在插件页选“仍然尝试”。
- `compatibleWith`、`conflictsWith`：你知道能一起用、不能一起用的插件 id，插件页照着提示作者。
- `provides`（顶层）：要替换的编辑器部件（服务 id）。这一版没有开放替换的部件，写了会在插件页列出。
- 项目目录（随地图带来的）插件不能写 `unsafe` 和 `provides`。

**`mapTest.prepare` 的调用前 hook**：作者按测试，或助手要求只准备联动测试时调用。

```lua
return {
  onPrepare = function(request)
    -- request.interactive：作者自己按的测试；request.prepare_only：只准备、不启动游戏；request.lua_map：Lua 地图
    if not request.interactive then return nil end
    return { environment = { MYPLUGIN_TRACE = "1" }, note = "调试开关已打开" }
  end,
}
```

- 返回 `nil` 表示什么都不加。
- `environment`：给游戏的环境变量，最多 32 项。键必须以你的插件 id 的大写加下划线开头（`myplugin` → `MYPLUGIN_`），还要在 `permissions` 里申请 `game.env`；不合规定的那一项不生效，问题列表里有一条说明。别的插件写的变量你改不了。
- `note`：写进测试的状态行，前面自动加上插件名。最长 200 个字符。
- 函数出错时这次测试不启动，问题列表写明是哪个插件。

**作者那边会看到什么**
- 确认框的标题是“启用改动编辑器底层的插件”，写明“它能做这台电脑上你能做的任何事”，逐项列出你挂的每一处。
- 插件页“底层改动”一栏列出你挂了什么、和哪些插件在同一处；同一处有 `replace` 时写“冲突”。
- 状态栏常驻“底层改动 N”，点开是插件页。
- 连续两次在主窗口出现前崩溃，而当时开着改动底层的插件：下次启动先停掉这些插件（标准层插件照常），还崩再进安全模式。
