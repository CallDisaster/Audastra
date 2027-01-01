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
- `editor`（可选）：要求的编辑器版本，不满足时插件列为不兼容、不加载。
- 版本范围的写法（`api`、`editor` 通用）：用空格分开的几个条件，要全部满足。每个条件是 `>=`、`>`、`<=`、`<`、`=`、`^` 加一个版本号，不写符号等于 `=`。`^1.2` 指主版本号相同且不低于 1.2.0：0.x 也一样，`^0.6` 包括 0.7、0.8。版本号是一到三段数字，缺的段按 0 算，例如 `>=0.6 <0.7`。
- `permissions`：第三方插件能申请的权限按层分：
  - 标准层（清单没有 `unsafe`）只有三项：`map.read`（调用查询类编辑器工具、读自己的地图设置）、`map.edit`（调用修改地图的工具、写自己的地图设置；也能做 `map.read` 能做的事）、`map.save`（本版没有用到它的接口）；
  - 危险层（清单写了 `unsafe`，见 §14；写成空对象 `"unsafe": {}` 也算）另可申请 `game.env`：`mapTest.prepare` 的 hook 往测试局里写环境变量；
  - `process`、`network`、`native` 第三方插件不能申请。

  写了本层不允许的权限（比如没有 `unsafe` 却申请 `game.env`），插件判为无效、整个不加载，插件页写明是哪一项；不认识或重复的权限名同样无效。申请的权限和确认时不同，要重新确认。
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

**加载时机**：第三方插件只在编辑器启动时加载一次，在主窗口建好以后、打开任何地图之前（带 `--open-map` 启动也一样），运行中不重新加载。
所以第一张地图的 `map.opened` 一定送得到。编辑器不会补发事件，也没有“插件就绪”事件。
main.lua 加载时可以调读地图的工具，但这时还没有打开地图（`editor_state` 的 `opened` 为假），读地图的活放进 `map.opened` 的处理函数里。
面板登记以后马上画一次，这时还没有数据，draw 要能画出空状态。

main.lua 可以返回一个表，放清单里引用的处理函数。不返回等于返回空表；返回表以外的值，插件不加载。表里不是函数的值忽略。

```lua
return {
  countUnits = function(ctx) return { units = 3 } end,
}
```

| 清单里引用处理函数的地方 | 处理函数收到什么 | 返回表里缺了这个函数 |
|---|---|---|
| `contributes.commands[].handler` | ctx，和操作相同（§5） | 插件不加载 |
| `contributes.mcpTools[].handler` | 工具参数表（§9） | 插件不加载 |
| `contributes.saveValidators[].handler` | 保存时的地图概况（§9“保存检查”） | 插件不加载 |
| `contributes.scriptSections[].handler` | 段的输入（§9“脚本段”） | 插件不加载 |
| `unsafe.hooks[].handler` | 调用请求（§14） | 插件照常加载，这个 hook 不挂，插件日志里写明 |

## 5. 操作（operators）

```lua
audastra.operators.register{
  id = "refresh",                 -- 小写字母、数字、- 和 _，以字母开头
  title = "刷新物编统计",
  description = "命令面板里的搜索关键词",
  shortcut = "",                  -- 可选
  menus = { "menus.plugins", { slot = "contextMenus.objects.item", group = "references", order = 900 } },
  poll = function(ctx) return true end,     -- 可选：返回假时菜单里不出现，命令面板里灰掉，工具条按钮点了提示“现在不能用”
  execute = function(ctx) return { ok = true } end,
}
```

- 每个操作都进命令面板，命令 id 是 `<插件 id>.<操作 id>`。
- `menus` 是放的位置（插槽 id），可以写成字符串，或者写成 `{slot, group, order}`。本版开放的插槽：

| 插槽 | 位置 | `ctx` 里的字段 |
|---|---|---|
| `menus.plugins` | 顶栏“插件”菜单 | 无 |
| `contextMenus.objects.item` | 物体页对象列表右键 | `object_type`、`object_id`、`custom`、`document_revision` |
| `contextMenus.objects.tree` | 物体页对象目录右键 | 同上，另有 `selection_count` |
| `contextMenus.objects.field` | 物体页字段表右键 | `object_type`、`object_id`、`field_id`、`document_revision` |
| `contextMenus.assets.item` | 资源页右键 | `kind`、`path`、`folder`、`document_revision` |
| `contextMenus.triggers.tree` | 触发器目录右键 | `kind`、`trigger_id`、`category_id`、`selection_count`、`document_revision` |
| `contextMenus.triggers.node` | 触发器语句树右键 | `trigger_id`、`eca_id`、`document_revision` |
| `contextMenus.triggers.blueprint` | 触发器蓝图画布右键 | 同上 |
| `toolbars.objects` | 物体页头的按钮 | `object_type`、`object_id`、`custom`、`selection_count`、`document_revision` |
| `toolbars.triggers` | 触发器页头的按钮 | `trigger_id`、`document_revision` |
| `toolbars.assets` | 资源页头的按钮 | `folder`、`document_revision` |
| `toolbars.gameUi`、`toolbars.entities` | 界面页、物体管理页头的按钮 | `document_revision` |
| `toolbars.campaign` | 战役页头的按钮 | 无 |
| `world.toolbar` | 世界页工具条的按钮 | `document_revision` |

  分组名见 [api/README.md](api/README.md) 的插槽一节。这里（Lua 的 `menus`）不写分组时编辑器放在该插槽的最后一组；
  清单 `contributes` 里静态声明的贡献项，插槽有分组时必须写。
- 工具条按钮的文字就是 `title`，悬停时显示 `description`。插件的按钮摆在内置按钮后面，彼此按 `order` 排；分组不用写，写了别的分组不放。
- `ctx` 里另有 `source`（`commands`、`menu`、`toolbar`、`panel`），从菜单和工具条来的还有 `slot`；从面板来的（按钮、列表行双击、画布点击）还有 `args`。
  `trigger_id`、`eca_id`、`category_id`、`selection_count` 是整数，其余是字符串或布尔。
- `execute` 的返回值本版不使用，可以不写 `return`。`poll` 收到的 ctx 和 `execute` 相同（没有 `args`）。
- 每个操作都进命令面板，本版不能隐藏；只给面板按钮用的操作，`title` 写清楚它做什么即可。
- 插槽 ctx 里的 `document_revision` 只用来判断地图变没变，不是工具要的 `expected_revision`；改地图时按 §9 用 `binding_token`。
- **先点选再执行**（`pick`）：执行时编辑器切到世界页等作者点，点到以后才调 `execute`，点到的东西在 `ctx.pick` 里；按 Esc、换工具或离开世界页就不执行。

  ```lua
  pick = "point",                                                  -- 只点一个地面位置
  pick = { kinds = { "units", "doodads" }, hint = "要替换的对象", keep = true },
  ```

  `kinds` 可以写 `point`（地面位置）、`units`（单位和物品）、`doodads`（装饰物和可破坏物）、`regions`、`cameras`，写几种就接受几种，
  点中能接受的对象时对象优先。`hint` 是提示“在地图中选择……”里的文字。`keep = true` 时执行成功后接着等下一次点选。
  `ctx.pick.kind` 是点到的种类：`point` 另有 `x`、`y`、`z`（世界坐标；点在地形外时没有 `z`）；`units`、`doodads` 另有 `source_index`、`rawcode`、`creation_number`；
  `regions`、`cameras` 另有 `source_index`、`name`。`source_index` 是它在地图文件里的序号（从 0 起，整数），和 `entities_query` 里这一行的 `source_index` 是同一个（那边写成字符串）。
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

- 面板是编辑器的停靠窗，按 `side` 停在左、右或底部，用户可以拖到别处。（`panels.shell` 插槽的分组只有 `right`、`bottom`，左侧的面板在面板列表里归在 `right`；世界页 `world.dock` 的分组是 `left`、`right`。）
- 面板 `id` 和操作 id 同一个写法：小写字母开头，只用小写字母、数字、`-` 和 `_`，最长 48 个字符，同一个插件里不能重复。一个插件最多登记 16 个面板、64 个操作。
- `redrawOn` 里写事件 id（§7 的写法，`history.changed` 也行）。只有本插件用 `audastra.events.on` 订阅了的事件才会触发重画：写进 `redrawOn` 却没订阅的事件不报错，也不会重画。
- `button`、`list` 的行、`canvas` 里的 `operator` 都写本插件的操作 id（如 `"pick"`），不带插件 id 前缀；清单 `commands` 里的命令 id 也可以写。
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
| `layout:canvas{width, height, shapes, operator, background}` | 画布（逻辑像素，宽高 16–4096，固定大小不缩放，最多 5000 个形状）。坐标原点在画布左上角，x 向右、y 向下。shapes 每项是 `{kind="line", x1, y1, x2, y2, color, width}`、`{kind="rect", x, y, w, h, fill, stroke, width, id}` 或 `{kind="text", x, y, text, color}`，颜色写 `"#rrggbb"` 或 `"#aarrggbb"`（没有主题色，自己选在深色背景上看得清的颜色）。文字用面板的默认字体、不能改字号，`y` 是文字基线。点击画布执行 operator，`ctx.args` 里有 `x`、`y`（点击处在画布里的逻辑像素坐标，可能带小数）和点中的矩形的 `id`（只在写了 `id` 的矩形里从后画的往前找，`id` 原样回传；没点中时没有 `id`） |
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
- 事件 id 写法不对（至少两段、用点分开，每段小写字母开头、只用字母和数字）时 main.lua 加载出错、插件不加载；写法对但编辑器没有这个事件时插件照常加载，这个订阅不生效，插件日志里写一条。
- `history.changed` 的 `stack` 和修改的对应：

| `stack` | 哪些修改 |
|---|---|
| `triggers` | 触发器和变量 |
| `objects` | 七类物编 |
| `mapData` | 世界页的地图数据和地形 |
| `mapSettings` | 地图设置页，包括插件自己的地图设置（作者在页面上改，或 `audastra.map_settings.set`） |
| `sounds` | 声音 |
| `assets` | 资源页的导入文件；小地图图标的增删移也记在这里 |

  `action` 是 `edit`、`undo` 或 `redo`。换图时撤销栈清空，不发这个事件。
  没有单独的“地图设置变了”事件：要跟踪自己的地图设置，订阅 `history.changed`，`stack == "mapSettings"` 时重新 `audastra.map_settings.get()`。

## 8. 编辑器提供的函数

| 函数 | 说明 |
|---|---|
| `audastra.plugin.id`、`audastra.plugin.version` | 插件 id 和版本 |
| `audastra.plugin.read(路径)` | 读插件自己的文本文件（lua、json、txt、md、ini、csv），返回字符串；没有时返回 nil 和原因 |
| `audastra.log([级别,] 文字)` | 写插件日志；级别 `info`、`warning`、`error` |
| `audastra.notify{level, title, text}` | 右下角通知；level 同上 |
| `audastra.settings.get(键)` / `.set(键, 值)` | 插件自己的设置，存在 `plugins/settings/<id>/<键>` 下。值可以是任意能转成 JSON 的值；set 成功返回 true，失败返回 nil 和原因。键按“/”分段，不能有 `.`、`..`、控制字符 |
| `audastra.map_settings.get()` / `.set(表)` | 插件自己的地图设置（清单声明了 `mapSettings` 才有，没声明时调用直接报错；见下“地图设置”）。get 返回当前值表，要 `map.read` 或 `map.edit`；set 整份写入、成功返回 true，要 `map.edit`，并且和改地图的工具一样只能在操作和插件的 Agent 工具里调用。失败都返回 nil 和原因 |
| `audastra.save.read(名字)` | 只在保存检查里能用：读待保存的地图成员，返回原字节的字符串；没有这个成员返回 nil 和原因（见 §9“保存检查”） |
| `audastra.world.set_markers(列表)` | 换掉这个插件画在世界页里的全部标记，成功返回 true，写错时返回 nil 和原因、原来的不动。见下“世界页标记” |
| `audastra.selection.get()` | 各页当前选中：`{ objects = {kind, container, ids, count}, triggers = {…}, … }`。`ids` 一律是字符串列表（触发器的 id 也是数字写成的字符串，要和插槽 ctx 里的整数比较时先 `tonumber`） |
| `audastra.tools.call(名字, 参数表)` | 调用编辑器工具，成功返回结果表，失败返回 nil 和原因（一段文字，见 §9） |
| `audastra.null` | JSON 的 null |

### 世界页标记

标记是画在世界页视口里的贴地线条，只在编辑器里看得见，不写进地图，也不进撤销。每次调用传完整的列表；空表清掉。换地图时自动清掉。

```lua
audastra.world.set_markers{
  { kind = "circle", x = 0, y = 0, radius = 600, color = "#ff8000" },
  { kind = "cross", x = 0, y = 0, radius = 48 },
  { kind = "rect", left = -256, bottom = -256, right = 256, top = 256 },
  { kind = "line", points = { { x = 0, y = 0 }, { x = 512, y = 0 }, { x = 512, y = 512 } } },
}
```

坐标是世界坐标，`color` 写成 `#rrggbb`，不写用默认颜色。一个插件最多 1000 个标记，折线的点合计最多 20000 个；没有文字标记。标记贴着地面画，线每 64、圆每 32 单位拆成一小段（一条线最多 256 段，一个圆最多 512 段），一个插件合计最多 60000 段，超过时整份不画并返回原因。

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

- 描述文件和设置页的描述一样严格：顶层只能有 `storage`、`page`、`fields`、`checks`，任何一层写了不认识的属性、类型或范围不对，插件都不加载，插件页写明哪个字段哪里不对。
- `storage` 可以不写。第三方插件只能用 `"format": "json"`（默认）；`maxBytes` 是成员大小上限（16–1048576，默认 65536）；`order` 是写进成员时键的先后，写了就要把每个字段恰好列一次，不写时按 `fields` 的顺序。
- `page` 可以不写，能写 `title`、`section`、`groups`（`[{ "title": …, "fields": [键, …] }]`，最多 32 组，一个字段只能进一组）。写了会校验，但本版的地图设置页不用它们：只按 `fields` 的顺序逐项画，标题取清单里 `mapSettings` 的 `title`。
- 字段最多 128 个，`key`（小写字母开头，只用字母、数字和点，最长 64 字节）和 `type` 必写；`text`（最长 128 字节）、`description`（界面上的说明，最长 1024 字节）每种类型都能写。各类型另外能写的属性：

| `type` | 另外能写 |
|---|---|
| `enum` | `values`（1–64 个字符串，不含逗号和控制字符）、`labels`（显示名，和 `values` 一样多）、`default`、`always` |
| `number` | `min`、`max`、`maxExclusive`、`decimals`、`quantize`、`step`、`prefix`、`suffix`、`wrap`（要有 `min` 和 `max`）、`default`、`always` |
| `integer` | `min`、`max`、`step`、`prefix`、`suffix`、`default`、`always` |
| `string` | `maxBytes`（1–65536，默认 4096）、`format: "modelPath"`（列出地图里的模型）、`default`、`always` |
| `switch` | `implied`（开、关、不设置三态，见下） |
| `rawcodes` | `maxItems`（1–1024，默认 64）、`objectType`（`unit`、`item`、`ability`、`buff`、`upgrade`、`doodad`、`destructable`）、`removeText`、`inspector` |
| `tuple` | `items`：1–16 项，项的 `type` 是 `number`、`integer`、`color`、`flag`（flag 只能放最后）；界面上带“启用”勾选，不勾就是不设置 |
| `table` | `columns`（1–16 列，同 tuple 的项，另可有派生列）、`maxRows`（1–4096，默认 256）；每行带 id 字符串 |

- `default` 要合这个字段的类型和范围；写了 `always` 就必须写 `default`。`switch`、`rawcodes`、`tuple`、`table` 不能写 `default` 和 `always`。
- 不写 `always` 的字段可以不设置（值里没有这个键），这时它的 `default` 只是界面上的初始值。`switch` 可以写 `"implied": {"value": false, "when": [条件]}`：不设置而条件成立时界面显示实际生效的值。
- 表格：新行的 id 是已有最大加 1；列默认值可以是宿主给的地图中心、该点地面高度加偏移；`derived: "heightAboveGround"` 的列显示离地高度（要有 `x`、`y`、`z` 三列），平时代替 `z` 显示，“显示原始字段”时显示 `z`。
- `checks` 是不阻止修改和保存的提醒，最多 64 条：`code` 以大写的插件 id 加下划线开头，只用大写字母、数字和下划线；`severity` 是 `info` 或 `warning`（默认）；`when` 是 1–8 个条件，全部成立才提醒，条件只有 `{ "key": …, "present": true }` 和 `{ "key": …, "equals": 值 }` 两种。
- 地图里的值按描述校验；不认识的键原样保留，写出时排在认识的键后面。值不合法时整次修改被拒绝。
- 作者在 **地图设置** 页里改：插件加载成功后那一页多出一节，标题是清单里 `mapSettings` 的 `title`（没写时是插件 id）。这一节由编辑器按描述画，不经过 `map_settings.section` 插槽（本版不对插件开放）。
- `audastra.map_settings.get()` 读到的是当前编辑状态，含没保存的修改：
  - 没打开地图：返回 nil 和原因；
  - 地图里还没有这个成员：返回只含 `always` 字段的表，值取各自的 `default`；
  - 有成员：返回校验、整理后的值，`always` 字段缺了补 `default`；其余没设置的字段不在表里，代码里要自己兜底；不认识的键原样带回；
  - 成员内容不合描述：返回 nil 和原因。
- `audastra.map_settings.set(表)` 整份替换（`set({})` 清掉所有不是 `always` 的字段）。值和当前相同时直接返回 true，不记撤销；值不合法时返回 nil 和原因，地图不变。成功时在地图设置的撤销栈上记一步，随后发 `history.changed`（`stack = "mapSettings"`）。
- 插件在、但作者在插件页关掉了它时，地图设置照常保存；插件不在（没装或没加载）时，它的地图设置原样保留，只能读、不能改：地图设置页里它那一节只读，内置助手和外部 MCP 的 `map_plugin_settings_get` 只给存放成员的原字节信息（大小、SHA-256，是 UTF-8 且不大时附正文），`map_plugin_settings_set` 拒绝。这两个工具不对插件开放，插件读写自己的设置用上面的 `audastra.map_settings`。

## 9. 编辑器工具

- `audastra.tools.call` 和内置助手、MCP 用的是同一套工具，参数和结果相同。
- 每个工具的说明和参数（JSON Schema）见 [api/tools.reference.json](api/tools.reference.json)，api/README.md 的工具一节有同样内容的表格。这份参考由测试从编辑器实际登记的工具表导出，和编辑器保持一致。
- 结果是一个表，成功时 `ok = true`，其余字段因工具而异。常用工具（`editor_state`、`variables_list`、`editor_query_trigger_graph` 的几张表等）的结果字段也在参考里（`resultShapes`，api/README.md 的“结果字段”表），是在测试夹具上实际调用得到的字段和类型。
  修改类工具要的身份和修订：`editor_state` 结果里的 `binding_token` 可以代替 `project_identity`、`expected_revision`（取 `revision`）和 `expected` 三项，写工具时带上它最省事。
  参数表里这几项都标“否”，是因为可以互相代替。只查询的工具一项都不给时，读的是当前打开的地图；会改地图的工具一项都不给，返回 `LIVE_EDITOR_IDENTITY_REQUIRED`。
  地图改过或重新打开以后，旧的 `binding_token` 失效（`LIVE_EDITOR_REVISION_CONFLICT`），重新调 `editor_state` 拿。
  失败时 `tools.call` 返回 `nil` 和一段文字原因（工具的诊断信息），写法是“错误码：说明”，可以按开头的错误码区分 `PLUGIN_TOOL_DENIED`、`LIVE_EDITOR_NOT_READY` 等情况；插件自己决定是否写日志或提示。
- 插件拿到的工具结果里，本机的绝对路径（地图文件、Lua 文件夹等）只留文件名。
- 修改记进哪个撤销栈：触发器和变量在触发器的撤销栈，物编在各类物编自己的撤销栈，声音、字符串、地图设置在对应页面的撤销栈。
- 插件只能调用 [api/README.md](api/README.md)“插件能调用的工具”一节列出的工具（名单在 `api/tools.json`），每个工具标着档位：
  - `map.read`：读地图，清单要申请 `map.read`（或 `map.edit`）；
  - `map.edit`：改地图，清单要申请 `map.edit`。
- 工具分六档：读地图、改地图、地图以外的文件、进程与测试局、助手、插件管理。本版只开放前两档。
  保存地图、读写地图外的文件、启动进程或测试地图、助手自身、插件管理这些工具都不在名单里，调用返回 `PLUGIN_TOOL_DENIED`。
- 修改类工具要带 `project_identity` 和 `expected_revision`：先用查询工具拿到，修改时原样带上。地图在这期间被别人改过，修改会被拒绝，不会覆盖别人的修改。

### 小地图图标（`editor_query_minimap_markers`）

工具参考里这个工具还没有结果字段表，以这里为准。

- 参数：`offset`（从第几条开始，0–65536，默认 0）。身份必须带：`binding_token`，或 `project_identity` 加 `expected_revision`。
- 结果：

| 字段 | 类型 | 说明 |
|---|---|---|
| `count` | 整数 | 图标总数 |
| `rows` | 数组 | 这一页，最多 256 行 |
| `rows[].row` | 整数 | 行号，从 0 起，按这一次读到的顺序 |
| `rows[].type` | 整数 | 图标类型：0 金矿，1 中立建筑，2 玩家开始位置；旧地图里可能有别的值，原样给出，没有文字名 |
| `rows[].x`、`rows[].y` | 整数 | 小地图图片（256×256）上的像素坐标，原点在左上角，y 向下 |
| `rows[].bgra` | 数组 | 4 个 0–255 的整数，依次是蓝、绿、红、不透明度 |
| `rows[].origin` | 字符串 | `generated`（编辑器按摆放生成）、`author`（手动加的，或挪过的生成图标）、`legacy`（地图原有、来源没有登记） |
| `next_offset` | 整数 | 下一页的 `offset`，总是给出；`next_offset >= count` 表示已经读完 |
| `legacy_preserved` | 布尔 | 为真：地图原有的图标来源没有登记，保存时原样保留，不按摆放重算 |
| `marker_revision` | 字符串 | 图标内容的修订（64 位十六进制） |

- 坐标：地图的可玩区按纵横比放进 256×256，长边占满，短边两侧留同宽的黑边。可玩区以外的单位不夹回边缘，坐标可能超出 0–255；旧地图的图标原样给出。
- 颜色：金矿和中立建筑是白色 `{255, 255, 255, 255}`；开始位置是该玩家队伍颜色贴图的平均色，不透明度 255。转成画布颜色：`local b = row.bgra; string.format("#%02x%02x%02x%02x", b[4], b[3], b[2], b[1])`。
- 数据来源：地图里已有的 `war3map.mmp`，加上这次编辑里对图标的增删移（撤销栈是 `assets`）。自动生成的图标只在保存时按当时的摆放重算，所以在世界页挪了开始位置、还没保存时，读到的还是旧位置，保存以后（`map.saved`）再读；`legacy_preserved` 为真的地图保存时也不重算。
  要按当前编辑状态拿开始位置和所属玩家，用 `entities_query`（`kind = "units"`，`filter = { type_id = "sloc" }`），每行有 `owner` 和世界坐标 `position_world`。
- 失败：没打开地图时 `LIVE_EDITOR_NOT_READY`；地图正在保存时 `LIVE_EDITOR_BUSY`；目录形式的地图、地图文件在编辑器外被改过时 `MINIMAP_MARKER_STALE`；身份过期时 `LIVE_EDITOR_REVISION_CONFLICT`；三项身份都没给时 `LIVE_EDITOR_IDENTITY_REQUIRED`。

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
- `inputSchema` 是插件目录里的 JSON Schema 文件，最大 64 KiB。加载时只核对它是合法的 JSON、顶层是 `"type": "object"` 的对象；找不到、不是合法 JSON 或顶层不对时插件不加载。
- 编辑器在调用前按 schema 检查参数，只认这些关键字：`type`（object、string、integer、number、boolean、array）、`properties`、`required`、`additionalProperties: false`、`enum`、字符串的 `pattern`。
  别的关键字（`description`、`default`、`minimum`、`maximum`、数组的 `items` 等）可以写：加载时不报错，调用时不检查，原样随工具清单交给助手和外部 MCP。参数的含义写在各参数的 `description` 里助手就看得到；范围之类的检查在处理函数里自己做。
- `handler` 是 main.lua 返回表里的函数，只有一个参数：工具参数表（没有 ctx）。
  - 返回的表就是工具结果，编辑器补上 `ok: true`；表里自己写的 `ok` 会被盖掉。返回别的值放在结果的 `result` 里。
  - 结果没有 outputSchema 这类描述写法：结果里有哪些字段，写在工具的 `description` 里，助手就看得到。
  - 要报告失败就 `error(...)`：这次的修改整步撤回，调用方收到 `ok: false`，`diagnostics` 第一条的码是 `PLUGIN_LUA_ERROR`，说明是“插件 <id> 出错：”加上错误文字的第一行。`error("说明", 0)` 不带文件名和行号。超了预算或内存时，码分别是 `PLUGIN_LUA_BUDGET`、`PLUGIN_LUA_MEMORY`。
- 处理函数里可以 `audastra.tools.call`。`query` 工具里只能调读地图的工具；`edit` 工具里能调改地图的工具，但同时受调用方（助手或外部 MCP）当时的权限约束：调用方不允许编辑或关掉了某个工具，插件在这里也调不了。
- 工具执行时花的预算记在插件名下，和操作一样受 §3 的上限。
- 撤销历史里，插件工具做的修改前面标着“插件名·工具名”。

### 脚本段（`contributes.scriptSections`）

插件按自己存在地图里的数据，往地图脚本里写代码。清单要申请 `map.save`：

```json
"permissions": ["map.read", "map.edit", "map.save"],
"contributes": {
  "mapSettings": { "schema": "map-settings.json", "title": "开场文字" },
  "scriptSections": [{ "id": "show", "inputs": ["settings.json"], "handler": "showSection" }]
}
```

- `inputs` 是这一段读的东西：本插件声明过的地图成员（相对 `audastra\<插件 id>\` 的路径；地图设置默认是 `settings.json`），另可加 `terrain.ground`（地形范围和最低地面）。至少要有一个自己的成员。
- 这些成员改过以后再保存，地图脚本会重新生成。地图里一个都没有时，编辑器不调用处理函数，什么都不写。

处理函数收到一个表：

| 字段 | 内容 |
|---|---|
| `section` | 段的 id |
| `target` | `"jass"` 或 `"lua"` |
| `testCopy` | 联动测试的副本时为真 |
| `inputs` | 键是清单里写的路径；值是文本，没有这个成员时是 `audastra.null`，不是 UTF-8 文本时是 `{ hex = "…" }` |
| `settings` | `inputs` 里有地图设置的成员时才有：和 `audastra.map_settings.get()` 一样的值 |
| `terrain` | 写了 `terrain.ground` 才有：`{ west, east, south, north, lowest }`；读不到地形时是 `audastra.null` |

返回要写的行，按位置分四组，都可以不写；不返回表示这次什么都不写：

```lua
return {
  anchors = {
    globals = { "integer welcometext_Count = 0" },      -- globals 块里
    functions = { "function welcometext_Show takes nothing returns nothing", "endfunction" },  -- main 之前
    main_begin = {},                                      -- main 开头，镜头边界之前
    main_end = { "call welcometext_Show()" },             -- main 结尾，触发器初始化之后
  },
  diagnostics = { { severity = "warning", code = "WELCOMETEXT_NOTE", message = "…" } },
}
```

- 声明的全局变量和函数名以 `<插件 id>_` 开头（不分大小写）；不能写 `globals`、`endglobals`、`native`、`type`，也不能写预处理命令（`#` 开头的行和 `//!`）。
- 每行不带换行，最长 4096 字节；一段合计不超过 256 KiB。文字用 `audastra.format.jassString` 写成 JASS 字符串，数用 `audastra.format.fixed`。
- 只能写 JASS。Lua 地图里这一段有内容时保存会被拒绝。
- 同样的输入必须写出同样的内容：编辑器每次在两个新建的 Lua 状态里各跑一遍，结果不同就拒绝保存。不要按 `pairs` 的顺序写，也不要写时间。
- 处理函数报错、超时（10 秒）、结果不合上面的规则时，这次不保存，原图不变，问题里写明是哪个插件的哪一段。
- 写出的内容同时记在地图的 `audastra\<插件 id>\script-sections.json` 里。没装这个插件的人也能保存这张图：编辑器按记录原样写回。

### 保存检查（`contributes.saveValidators`）

保存（覆盖保存、另存、保存前检查）时，在生成脚本之前运行，同样要 `map.save`。测试地图时不运行。

```json
"saveValidators": [{ "id": "text", "handler": "checkText" }]
```

处理函数收到 `{ check, inPlace, members, changed, removed, membersTruncated }`：检查的 id、是不是覆盖保存、地图里全部成员的名字、这次改过的、这次删掉的、名字太多没列全时为真。
用 `audastra.save.read(名字)` 读内容（要 `map.read`；一个成员最大 16 MiB，一个检查合计 48 MiB）。返回问题的数组，没有问题可以不返回：

```lua
return { { severity = "error", code = "WELCOMETEXT_TOO_LONG", message = "开场文字太长。", member = "audastra\\welcometext\\settings.json" } }
```

- `error` 挡住保存，原图不变；`warning`、`info` 列在问题里。`code` 以大写的插件 id 加下划线开头，最多 256 条。
- 检查自己出错（报错、超时、返回的内容读不懂）只记一条警告，不挡保存。

脚本段和保存检查都在后台、用新建的 Lua 状态运行：没有编辑器工具、插件设置、通知和当前选择，全局变量也不会留到下一次；`audastra.state` 每次都从空的开始，写进去的值用完就丢。`main.lua` 顶层的 `register`、`events.on` 会照常执行，但不起作用。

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

## 12. 边界和本版还不支持的

有意不开放的（为了作者的地图和电脑安全）：

- 第三方插件只用 Lua 写，在 §3 的环境里运行，不加载 DLL 或外部程序。
- 插件不能保存地图、不能启动测试地图、不能读写地图以外的文件。改动都进撤销历史，什么时候保存由作者决定。

本版还不支持的：

- 用户插件不能提供渲染后端、原生代码、外部程序。清单里的 `renderBackends`、`nativeTools`、`lightingProviders` 只对随编辑器安装的官方插件包生效。
  `contracts/world.lighting` 是世界页视口光照（`world.lighting` 服务）的契约：一组输入和期望输出，官方的 WarVK 实现由编辑器的测试按它逐项核对；以后开放替换这个服务时，第三方实现也要过同一套。
  期望值由 WarVK 的游戏端代码生成，生成器的提交和每个文件的 SHA-256 写在同目录的 `SOURCE.txt` 里，测试先核对字节再读；文件不要手改。
- 顶栏的文件、地图、设置、帮助菜单和触发器目录上面的小按钮条不对插件开放，开放的位置见 §5。

## 13. 示例

`examples/objcount`：统计七类物编里的自定义对象，示范了以下写法，并由编辑器的测试（`plugins-lua`）按这份文档的写法逐项跑过：
- 操作（菜单、右键菜单、poll）；
- 面板（label、box、row、button、prop）；
- 设置页（settings.json）、设置、事件、编辑器工具；
- 插件自己的 Agent 工具（`objcount_custom`）；
- 清单命令和 require。

`examples/minimapmarks`：放进世界页的面板（`host = "world"`），由编辑器的测试（`plugins-lua`）跑过：
- 开图、保存后用 `editor_query_minimap_markers` 分页读完小地图图标（每页 256 条，按 `next_offset` 往下取；结果字段见 §9）；
- 画布画出每个图标，点中的矩形带 `id`，点击执行 `pick`；列表双击执行同一个操作；
- 读取失败时清空、右下角提示，面板写出原因。

`examples/measure`：测距，由编辑器的测试（`plugins-lua`）跑过：
- 世界页工具条上的两个按钮，其中一个用 `pick` 连续点选地面；
- 用 `audastra.world.set_markers` 画出测量点和折线，总长用通知报出来；
- 开图时清空。

`examples/welcometext`：开场文字，由编辑器的测试（`script-map-overlay`）按完整的脚本生成跑过：
- 地图设置（map-settings.json）；
- 脚本段：按设置写一个函数和一行计时器调用；
- 保存检查：文字太长时挡住保存。

`examples/troublemaker`：危险层示例。在 `mapTest.prepare` 的调用前挂一个 hook（priority 100，排在 WarVK 前面），写自己的 `TROUBLEMAKER_SEEN`，再故意写 `WARVK_LIVELINK=0` 和没有前缀的 `PATH`；后两项被宿主挡回，WarVK 的结果不变。编辑器的测试（`qt-native-workbench`）拿它核对这一点。

## 14. 改动编辑器底层（危险层）

标准层插件只往编辑器里加东西。要改编辑器自己的流程，插件在清单里先声明，作者在单独的确认框里同意以后才加载。

```json
{
  "permissions": ["game.env"],
  "unsafe": {
    "hooks": [{ "target": "mapTest.prepare", "mode": "before", "reason": "测试前写我的调试开关", "handler": "onPrepare" }],
    "testedEditors": ["0.6.0", "0.7.0", "0.7.1", "0.7.2", "0.8.0", "0.8.1", "0.8.2", "0.8.3", "0.8.4", "0.8.5"]
  }
}
```

- `hooks`：要挂的地方。没声明的挂不上。
  - `target`：服务 id。这一版只开放的挂点和方式见 `hook-points/0.8.5.json`（和 0.6.0 到 0.8.4 相同）；声明了别的目标或方式，插件判为不兼容、整个不加载，插件页写“这一版不开放……”。
    hook-points 里 `thirdParty` 为 `false` 的挂点（这一版是 `world.viewport.frame`）还没有接给第三方插件：插件照常加载，这个 hook 不挂，插件日志里写明。第三方插件实际能用的只有 `mapTest.prepare` 的 `before`。
  - `mode`：`before`（调用前）、`after`（调用后）、`around`（包住调用）、`replace`（整个替掉）。
  - `reason`：给作者看，出现在确认框和插件页。
  - `priority`：同一处多个插件时，大的先跑；一样大按插件 id。默认 0，范围 -1000 到 1000。
  - `handler`：main.lua 返回表里的函数名（要声明 `runtimes.lua`）。
- `testedEditors`：你测过的编辑器版本。当前版本不在里面时插件默认不启用，作者可以在插件页选“仍然尝试”。
  - 按三段版本号逐个比相等，不是范围：`"0.8.5"` 不包括 0.8.6，也不包括 0.8.4。预览版和同号的正式版版本号相同。
  - 和顶层的 `editor` 互不替代：`editor` 不满足时插件不加载，也不能“仍然尝试”；`testedEditors` 只决定危险层插件默认启不启用。
- `compatibleWith`、`conflictsWith`：你知道能一起用、不能一起用的插件 id，插件页照着提示作者。
- `provides`（顶层）：要替换的编辑器部件（服务 id）。服务表里标着各服务能不能替换（`mapTest.prepare` 标的是“只有危险层可以”），但这一版没有接上任何替换：写了只在确认框和插件页列出，不生效。写的是流程类服务（如 `mapTest.prepare`）时，清单必须同时有 `unsafe`。
- 项目目录（随地图带来的）插件不能写 `unsafe` 和 `provides`。

**`mapTest.prepare` 的调用前 hook**：每次准备地图测试时都调用，在写测试副本之前。作者按测试、助手开的后台测试、助手要求只准备联动测试，三种都走这里。

```lua
return {
  onPrepare = function(request)
    -- 只在作者自己按测试时打开调试开关
    if not request.interactive then return nil end
    return { environment = { MYPLUGIN_TRACE = "1" }, note = "调试开关已打开" }
  end,
}
```

`request` 只有这四项，每次都给：

| 字段 | 类型 | 说明 |
|---|---|---|
| `interactive` | 布尔 | 作者自己按的测试为真；助手开的测试、只准备的联动测试为假 |
| `prepare_only` | 布尔 | 只准备联动测试副本、不启动游戏（助手要求时）；目前不会和 `interactive` 同时为真 |
| `lua_map` | 布尔 | 测试的是 h-lua 工程打包的 Lua 地图；其他地图（包括别的 Lua 地图）为假 |
| `match` | 布尔 | 几个游戏窗口一起打一局（多开测试，0.8.1 起）；写的环境变量每个窗口都有 |

返回值：

- 返回 `nil` 或不返回：什么都不加。返回表时只看 `environment` 和 `note`，两项都可以不写，别的键忽略。
- `environment`：给游戏的环境变量，“键 = 值”的表，最多 32 项。值必须是字符串（写数字、布尔算出错）；键最长 128 个字符，值最长 4096 个字符。
  键必须以你的插件 id 的大写加下划线开头（`myplugin` → `MYPLUGIN_`），前缀后面至少还有一个字符，其余字符不限；还要在 `permissions` 里申请 `game.env`。
  前缀或权限不对的那一项不生效，问题列表里记一条，测试照常进行。别的插件写的变量你改不了。
- `note`：字符串，最长 200 个字符，写进测试的状态行，前面自动加上插件名；空字符串不写。
- 出错时这次测试不启动，问题列表写明是哪个插件，作者按的测试另弹提示。算出错的有：处理函数报错或超了预算；插件正在执行别的调用；返回值不是表或 nil；`environment` 不是“键 = 值”的表、超过 32 项、值不是字符串或超长；`note` 不是字符串或超过 200 个字符。
- 处理函数和操作一样受 §3 的预算；里面只能调读地图的工具，不能改地图，也不能 `audastra.map_settings.set`。

**作者那边会看到什么**
- 确认框的标题是“启用改动编辑器底层的插件”，写明“它能做这台电脑上你能做的任何事”，逐项列出你挂的每一处。
- 插件页“底层改动”一栏列出你挂了什么、和哪些插件在同一处；同一处有 `replace` 时写“冲突”。
- 状态栏常驻“底层改动 N”，点开是插件页。
- 连续两次在主窗口出现前崩溃，而当时开着改动底层的插件：下次启动先停掉这些插件（标准层插件照常），还崩再进安全模式。
