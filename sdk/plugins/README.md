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
- `print(...)` 和 `audastra.log` 写进插件日志（插件页“查看日志”）。
- 元表不能带 `__gc`。
- 预算：
  - 每次调用（一次操作、一次画面板、一次事件分发）最多 2000 万条指令、2 秒；
  - 加载 main.lua 最多 1 亿条指令、5 秒；
  - 整个插件最多用 64 MiB 内存。
  字符串匹配（`find`、`match`、`gsub`、`gmatch`）在 C 里也计步，写出回溯爆炸的模式会按超时停下。
  超了预算，这次调用失败，插件照常可用；下一次调用重新计算。
- 插件在编辑器的界面线程上运行。长时间的循环会让界面卡住直到预算用完，请把大活拆小。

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

  分组名见 [api/README.md](api/README.md) 的插槽一节；不写分组时放在最后一组。
- `ctx` 里另有 `source`（`commands`、`menu`、`panel`），从菜单来的还有 `slot`，从面板按钮来的还有 `args`。
- **失败会撤回**：execute 出错或超了预算，这次执行期间对地图做的修改（经撤销栈的）整步撤回，右下角弹出原因。
  成功时修改照常留在各自的撤销栈里，可以用撤销一步步退回。

## 6. 面板（panels）

```lua
audastra.panels.register{
  id = "summary",
  title = "物编统计",
  side = "right",                          -- left、right、bottom
  redrawOn = { "map.opened", "map.saved" }, -- 这些事件之后重画
  draw = function(layout, ctx)
    layout:label("自定义对象个数", { style = "heading" })
    local row = layout:row()
    row:button{ operator = "refresh", text = "刷新", args = { full = true } }
    layout:prop{ key = "allKinds", type = "bool", text = "统计全部七类", default = false }
  end,
}
```

- 面板是编辑器右侧（或底部）的停靠窗。关掉以后，在命令面板里找“显示面板：标题”重新打开。本版还不能把面板放进世界页、触发器页或物体页里面。
- `draw` 每次重画整个面板，不要在里面做耗时的事。
  - 编辑器在三种时候重画：执行完本插件的操作以后；改了面板上的设置以后；`redrawOn` 里的事件发生以后。
  - 要显示的数据，先在操作或事件里算好存进局部变量，draw 里只读。
- 控件：

| 方法 | 说明 |
|---|---|
| `layout:label(文字, {style})` | 一行文字；style 可选 `heading`（加粗）、`muted`（灰） |
| `layout:separator()` | 分隔线 |
| `layout:button{operator, text, args, enabled}` | 按钮，点了执行本插件的操作，`args` 放进 `ctx.args` |
| `layout:prop{key, type, text, default, min, max, step, items}` | 绑定本插件的一项设置（见 §8）。type：`bool`、`integer`、`number`、`string`、`enum`；enum 的 items 写 `{ {value=…, text=…}, … }` |
| `layout:list{rows, height}` | 列表；rows 每项 `{text, operator, args}`，双击执行 operator |
| `layout:progress{value, max, text}` | 进度条 |
| `layout:canvas{width, height, shapes, operator, background}` | 画布（逻辑像素，最大 4096×4096，最多 5000 个形状）。shapes 每项是 `{kind="line", x1, y1, x2, y2, color, width}`、`{kind="rect", x, y, w, h, fill, stroke, width, id}` 或 `{kind="text", x, y, text, color}`，颜色写 `"#rrggbb"` 或 `"#aarrggbb"`。点击画布执行 operator，`ctx.args` 里有 `x`、`y` 和点中的矩形的 `id`（从后画的往前找，没点中时没有 `id`） |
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
| `audastra.selection.get()` | 各页当前选中：`{ objects = {kind, container, ids, count}, triggers = {…}, … }` |
| `audastra.tools.call(名字, 参数表)` | 调用编辑器工具，成功返回结果表，失败返回 nil 和原因（见 §9） |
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
  - `key`、`text`、`default` 必写，`default` 的类型和范围要对得上；
  - `min`、`max`、`step` 只给数值；`items` 只给 `enum`，`default` 要是其中一个值；
  - 最多 128 个字段，键不能重复。
- 描述文件写错（缺项、类型不对、多了不认识的项）时插件不加载，插件页写明是哪个字段哪里不对。

## 9. 编辑器工具

- `audastra.tools.call` 和内置助手、MCP 用的是同一套工具，参数和结果相同。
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
- `handler` 是 main.lua 返回表里的函数，参数是工具参数表，返回的表就是工具结果（编辑器补上 `ok: true`）；`error(...)` 则工具失败，失败时这次的修改整步撤回。
- 工具执行时花的预算记在插件名下，和操作一样受 §3 的上限。
- 撤销历史里，插件工具做的修改前面标着插件名。

## 10. 值的转换

- 编辑器和插件之间交换的值一律按 JSON 转换：
  - Lua 表转出去时，键按字母排序；
  - 1..n 连续的整数键是数组，空表是 `{}`；
  - 数组里有空洞、数组项和命名键混在一个表里、非 UTF-8 的字符串、函数，都会报错。
- JSON 的 `null` 在 Lua 里是 `audastra.null`；表里写 `nil` 的键等于没有这个键。
- 一次交换最多 4 MiB。

## 11. 调试

- 插件日志：插件页选中插件点“查看日志”。加载失败、操作出错（含 Lua 调用栈）、print 的内容都在里面。
- 插件页的“说明”一列：这次运行里加载成功了没有、几个操作和面板，或者失败的原因。
- 改了插件文件以后要在插件页重新确认，再重启编辑器。

## 12. 本版还不支持

- 清单里的 `saveValidators`、`scriptSections` 可以声明、会在插件页列出，但第三方插件在 0.6.0 里还不运行这两类，插件页的说明会写出来。
- 用户插件不能提供渲染后端、原生代码、外部程序。
- 第三方插件不能把按钮放进页头工具条。只有本版开放的插槽可以放（§5）。

## 13. 示例

`examples/objcount`：统计七类物编里的自定义对象，示范了以下写法，并由编辑器的测试（`plugins-lua`）按这份文档的写法逐项跑过：
- 操作（菜单、右键菜单、poll）；
- 面板（label、box、row、button、prop）；
- 设置页（settings.json）、设置、事件、编辑器工具；
- 插件自己的 Agent 工具（`objcount_custom`）；
- 清单命令和 require。
