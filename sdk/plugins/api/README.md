# Audastra 插件接口一览

这份文档由 `tools/dev/plugin_api.py generate` 从本目录的描述文件生成，不要手改。

- `services/`：服务表里的每一项（编辑器的骨架部件）。
- `slots/`：每个插槽（界面上可以往里加东西的位置）。
- `events/`：每种事件。
- `reserved.json`：留在内核里、永远不进服务表的名字。

契约版本是三段数字。id、分组名、字段名定下来以后不改；要改含义就升契约版本。
这一版只有编辑器自己在用这些接口；哪些向第三方开放，看各表里的“开放”一列和以后各版的说明。
服务的方法清单（`methods`）这一版都留空：现在只有编辑器内部在调用，没有哪种脚本或进程外的调用能拿来核对；
等第一种对外的绑定用到某个服务时，再把那个服务的方法写进来并升契约版本。

## 服务

| id | 契约 | 能不能整块替换 | 能不能 hook | 说明 |
|---|---|---|---|---|
| `agent.tools` | 1.0.0 | 不能 | 否 | 助手工具清单：编辑器内的实时工具和独立 MCP 的工具列表。这一版只登记说明。 |
| `project.document` | 1.0.0 | 不能 | 是 | 当前工程：打开的地图和它的各类文档（触发器、物编、地图数据、导入资源……），以及编辑修订。 |
| `project.undo` | 1.0.0 | 不能 | 是 | 撤销栈：每类文档一个，归当前工程所有；顶栏的撤销、重做按前台模块路由。这一版只登记说明，没有单独的对象。 |
| `save.participants` | 1.0.0 | 不能 | 否 | 保存参与者：保存地图时谁往里写哪些成员、按什么先后。这一版只登记说明。 |
| `script.sections` | 1.0.0 | 不能 | 否 | 脚本段：生成地图脚本时可以挂内容的固定位置。这一版只登记说明。 |
| `shell.commands` | 1.0.0 | 不能 | 是 | 命令登记表：每条命令的 id、标题、快捷键和能不能用。菜单、命令面板、工具条和助手用的是同一份。 |
| `shell.contextMenus` | 1.0.0 | 不能 | 否 | 右键菜单。和顶栏菜单是同一个插槽宿主（shell.menus）；这一版只登记说明。 |
| `shell.events` | 1.0.0 | 不能 | 是 | 事件总线：编辑器里发生了什么（开图、保存前后、切模块、选中变化……）都从这里发出，字段见“事件”一节。 |
| `shell.menus` | 1.0.0 | 不能 | 否 | 插槽宿主：全部插槽和里面的贡献；菜单、按钮条、停靠面板都按它的清单摆。 |
| `shell.modules` | 1.0.0 | 受限 Lua 可以 | 否 | 模块登记表：编辑器有哪些页面（触发器、物体、世界……）、各自的 id、标题和图标。以后新的页面经它登记。 |
| `shell.notifications` | 1.0.0 | 不能 | 否 | 通知：窗口右下角的通知浮窗。同一个键合并计数，按级别停留后淡出，悬停不消失；卡片上的按钮是命令 id。 |
| `shell.selection` | 1.0.0 | 不能 | 否 | 选中广播：各模块当前选中的对象（稳定标识）；变了就发 selection.changed。 |
| `shell.status` | 1.0.0 | 不能 | 否 | 状态栏。这一版里面的项仍是手写的，还没有插槽；只登记说明。 |
| `shell.toolbars` | 1.0.0 | 不能 | 否 | 按钮条和停靠面板的摆放：各页按插槽表里的清单摆自己的控件，每页一个摆放器。这一版只登记说明。 |
| `world.renderBackend` | 2.0.0 | 只能由原生函数表提供 | 否 | 世界页的渲染后端：一张原生函数表（War3RenderV2），只能由随程序或插件包提供的原生模块实现。 |

### 留在内核里的名字

下面这些名字留在内核里：插件的发现、确认与安全模式，保存前备份，崩溃归属与账本，更新与签名，让作者看得见插件的界面，保存结果的核对与落盘，受保护的设置键。它们不进服务表，所以永远没有替换和 hook 的入口。

- 整个名字空间：`crash.*`、`errorReport.*`、`kernel.*`、`plugins.*`、`reliability.*`、`safeMode.*`、`signature.*`、`update.*`
- 单个名字：`save.backup`、`save.commit`、`save.verify`、`settings.protected`、`shell.plugins`

## 插槽

贡献项的公共字段：`group`（落在哪个分组，插槽有分组时必写）、`order`（组内顺序，-99999 到 99999）、
`title`、`command`（绑定的命令 id）、`when`（显示条件）。排序是 分组 → order → 插件 id → 贡献 id，和登记先后无关。
菜单类插槽的组间分隔线由编辑器加，贡献的一方不加。

| id | 契约 | 类型 | 开放 | 说明 |
|---|---|---|---|---|
| `contextMenus.assets.item` | 1.0.0 | 右键菜单 | 是 | 资源页文件夹树和文件列表的右键菜单。 |
| `contextMenus.objects.field` | 1.0.0 | 右键菜单 | 否 | 物体页字段表的右键菜单。 |
| `contextMenus.objects.item` | 1.0.0 | 右键菜单 | 是 | 物体页地图对象列表的右键菜单。 |
| `contextMenus.objects.tree` | 1.0.0 | 右键菜单 | 是 | 物体页对象目录的右键菜单。 |
| `contextMenus.triggers.blueprint` | 1.0.0 | 右键菜单 | 否 | 触发器蓝图画布的右键菜单。 |
| `contextMenus.triggers.node` | 1.0.0 | 右键菜单 | 是 | 触发器传统视图语句树的右键菜单。 |
| `contextMenus.triggers.tree` | 1.0.0 | 右键菜单 | 是 | 触发器目录的右键菜单。 |
| `map_settings.section` | 1.0.0 | 单个入口 | 否 | 地图设置页里的一个小节。沿用旧名。 |
| `menus.file` | 1.0.0 | 顶栏菜单 | 否 | 顶栏“文件”菜单。 |
| `menus.help` | 1.0.0 | 顶栏菜单 | 否 | 顶栏“帮助”菜单。 |
| `menus.map` | 1.0.0 | 顶栏菜单 | 否 | 顶栏“地图”菜单。 |
| `menus.plugins` | 1.0.0 | 顶栏菜单 | 是 | 顶栏“插件”菜单：只放插件登记的操作；没有插件往里放东西时不显示。 |
| `menus.settings` | 1.0.0 | 顶栏菜单 | 否 | 顶栏“设置”菜单。 |
| `objects.field_action` | 1.0.0 | 单个入口 | 否 | 物体页字段区上方的单个操作入口。沿用旧名。 |
| `panels.shell` | 1.0.0 | 停靠面板 | 是 | 外壳的停靠面板（诊断、修改、助手）。分组是面板默认停靠的一侧；同一侧第二个起和第一个叠成标签页。 |
| `settings.map_test` | 1.0.0 | 单个入口 | 否 | 设置里“地图测试”一页上的单个入口。沿用旧名。 |
| `settings.world_effects` | 1.0.0 | 单个入口 | 否 | 设置里“世界效果”一页上的单个入口。沿用旧名。 |
| `toolbars.assets` | 1.0.0 | 按钮条 | 否 | 资源页头的按钮条。 |
| `toolbars.campaign` | 1.0.0 | 按钮条 | 否 | 战役页头的按钮条。 |
| `toolbars.entities` | 1.0.0 | 按钮条 | 否 | 地图实例页头的按钮条。 |
| `toolbars.gameUi` | 1.0.0 | 按钮条 | 否 | 界面页头的按钮条。 |
| `toolbars.objects` | 1.0.0 | 按钮条 | 否 | 物体页头的按钮条。 |
| `toolbars.triggers` | 1.0.0 | 按钮条 | 否 | 触发器页头的按钮条。 |
| `toolbars.triggers.explorer` | 1.0.0 | 按钮条 | 否 | 触发器目录栏标题行上的按钮。 |
| `world.dock` | 1.0.0 | 停靠面板 | 否 | 世界页的停靠面板。分组是默认停靠的一侧；同一侧第二个起和第一个叠成标签页。沿用旧名。 |
| `world.toolbar` | 1.0.0 | 按钮条 | 否 | 世界页工具条。沿用旧名，以后统一改名时升契约版本。 |

### `contextMenus.assets.item`

分组（按显示顺序）：

- `file`：针对点中的资源。
- `folder`：针对点中的文件夹。
- `create`：新建文件夹、导入。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `kind` | string | 点中了什么：file（资源）、folder（文件夹）、blank（空白处）。 |
| `path` | string | 点中的资源在地图里的路径；没点中资源时为空。 |
| `folder` | string | 点中的文件夹，或点中的资源、空白处所在的文件夹。 |
| `document_revision` | string | 弹出菜单时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `contextMenus.objects.field`

分组（按显示顺序）：

- `clipboard`：复制、粘贴字段值。
- `edit`：修改、还原默认。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `object_type` | string | 对象类型：unit、item、destructable、doodad、ability、buff、upgrade。 |
| `object_id` | string | 正在显示的对象的 rawcode。 |
| `field_id` | string | 点中的字段的四字节 id。 |
| `document_revision` | string | 弹出菜单时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `contextMenus.objects.item`

分组（按显示顺序）：

- `references`：查找引用。
- `create`：新建、复制、修改。
- `delete`：删除、还原。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `object_type` | string | 对象类型：unit、item、destructable、doodad、ability、buff、upgrade。 |
| `object_id` | string | 点中的对象的 rawcode；点在空白处时没有。 |
| `custom` | boolean | 点中的是不是自定义对象。 |
| `document_revision` | string | 弹出菜单时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `contextMenus.objects.tree`

分组（按显示顺序）：

- `references`：查找引用。
- `create`：新建、复制、修改。
- `delete`：删除、还原。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `object_type` | string | 对象类型：unit、item、destructable、doodad、ability、buff、upgrade。 |
| `object_id` | string | 当前对象的 rawcode；没有当前对象时没有。 |
| `custom` | boolean | 当前对象是不是自定义对象。 |
| `selection_count` | integer | 目录里一共选中了几个对象。 |
| `document_revision` | string | 弹出菜单时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `contextMenus.triggers.blueprint`

分组（按显示顺序）：

- `insert`：在这个位置可以添加的语句。
- `statement`：编辑参数、启用与禁用。
- `clipboard`：剪切、复制、粘贴。
- `manage`：定位、删除。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `trigger_id` | integer | 正在显示的触发器的稳定 id。 |
| `eca_id` | integer | 点中的语句的稳定 id；点在分组头或空白处时没有。 |
| `document_revision` | string | 弹出菜单时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `contextMenus.triggers.node`

分组（按显示顺序）：

- `structure`：添加语句、上移、下移。
- `statement`：编辑参数、启用与禁用。
- `clipboard`：剪切、复制、粘贴。
- `manage`：定位、删除。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `trigger_id` | integer | 正在显示的触发器的稳定 id。 |
| `eca_id` | integer | 点中的语句的稳定 id；点在分组头或空白处时没有。 |
| `document_revision` | string | 弹出菜单时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `contextMenus.triggers.tree`

分组（按显示顺序）：

- `new`：新建触发器、类别、注释。
- `edit`：转换、建副本、复制粘贴、重命名。
- `state`：允许、初始打开、移到类别。
- `manage`：查找引用、删除。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `kind` | string | 点中了什么：blank（空白处）、category、trigger、selection（多选中的某一项）。 |
| `trigger_id` | integer | 点中的触发器的稳定 id；没点中触发器时没有。 |
| `category_id` | integer | 点中的类别的 id；没点中类别时没有。 |
| `selection_count` | integer | 目录里一共选中了几行。 |
| `document_revision` | string | 弹出菜单时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `menus.file`

分组（按显示顺序）：

- `open`：新建、打开、最近打开、恢复。
- `map`：保存地图、测试、热重载。
- `project`：工程文件。
- `build`：构建与导出。

### `menus.help`

分组（按显示顺序）：

- `help`：使用帮助、反馈。

### `menus.map`

分组（按显示顺序）：

- `map`：地图数据、体积分析、地图设置、实例、Lua 保存档案、检查。

### `menus.plugins`

分组（按显示顺序）：

- `plugins`：插件的操作，按插件 id、order 排。

### `menus.settings`

分组（按显示顺序）：

- `application`：应用设置、检查更新。
- `paths`：游戏和工具的路径。
- `appearance`：主题。
- `about`：关于。

### `panels.shell`

分组（按显示顺序）：

- `bottom`：默认停在底部。
- `right`：默认停在右侧。

### `toolbars.assets`

分组（按显示顺序）：

- `actions`：导入、新建文件夹、重命名、删除。

### `toolbars.campaign`

分组（按显示顺序）：

- `file`：打开、保存战役。
- `shared`：共享数据的应用、放弃（靠右）。

### `toolbars.entities`

分组（按显示顺序）：

- `actions`：添加、删除选中。

### `toolbars.gameUi`

分组（按显示顺序）：

- `preview`：种族、版本、画面比例。
- `view`：渲染、边框、名称、网格、参考图等显示开关。
- `authoring`：新建界面、添加控件、删除、生成触发器、运行库（靠右）。
- `library`：添加界面、重新读取。

### `toolbars.objects`

分组（按显示顺序）：

- `actions`：显示原始字段、游戏目录、批量修改、新建对象。

### `toolbars.triggers`

分组（按显示顺序）：

- `statement`：新事件、新条件、新动作、编辑参数。
- `edit`：撤销重做、变量、查找替换、地图脚本、全局代码。
- `library`：函数库、UI 数据根（靠右）。

### `toolbars.triggers.explorer`

分组（按显示顺序）：

- `new`：新建触发器、自定义代码、类别。

### `world.dock`

分组（按显示顺序）：

- `left`：默认停在左侧。
- `right`：默认停在右侧。

### `world.toolbar`

分组（按显示顺序）：

- `tools`：选择、摆放、地形、散布。
- `view`：区域、镜头、路径阻断器的显示开关和旋转步长。
- `extensions`：插件加的控件。
- `animation`：动画播放、暂停、单步。
- `panels`：重置视角、大纲、属性（靠右）。

## 插件能调用的工具

第三方 Lua 插件能用 audastra.tools.call 调用的编辑器工具。只有这里列出的工具对插件开放，参数和结果与内置助手、MCP 调用同一个工具时相同。工具分六档：读地图（map.read）、改地图（map.edit）、地图以外的文件、进程与测试局、助手、插件管理；本版只开放前两档，后四档的工具一律不开放。

| 工具 | 档位 | 说明 |
|---|---|---|
| `editor_check_trigger_graph` | map.read | 检查一段触发器语句图能不能写进地图，不改地图 |
| `editor_edit_trigger_graph` | map.edit | 按语句图修改触发器 |
| `editor_query_minimap_markers` | map.read | 读小地图标记 |
| `editor_query_trigger_graph` | map.read | 读触发器的语句图 |
| `editor_state` | map.read | 编辑器当前状态：打开的地图、修订号、当前页 |
| `entities_query` | map.read | 按范围查预放置的单位、物品、可破坏物、装饰物 |
| `imports_get` | map.read | 读一个导入文件的信息 |
| `imports_list` | map.read | 分页列出导入文件 |
| `map_settings_get` | map.read | 读地图设置 |
| `map_settings_set` | map.edit | 改地图设置 |
| `objects_apply_text` | map.edit | 按 objects_text 的写法改物编字段 |
| `objects_create` | map.edit | 复制已有对象，新建自定义对象 |
| `objects_delete` | map.edit | 删除自定义对象（有引用时拒绝） |
| `objects_field_options` | map.read | 查字段能填的值 |
| `objects_get` | map.read | 读一个对象的字段 |
| `objects_list` | map.read | 分页列出七类物编对象 |
| `objects_set_fields` | map.edit | 改物编字段 |
| `objects_text` | map.read | 把对象字段读成紧凑文本 |
| `project_search` | map.read | 在整个地图里搜索名字和文字 |
| `query_terrain_points` | map.read | 读地形点的高度、地表和标记 |
| `sounds_get` | map.read | 读一个声音定义 |
| `sounds_list` | map.read | 分页列出声音定义 |
| `sounds_update` | map.edit | 改声音定义 |
| `strings_query` | map.read | 查地图字符串表 |
| `strings_set` | map.edit | 改地图字符串 |
| `variables_create` | map.edit | 新建触发器变量 |
| `variables_delete` | map.edit | 删除触发器变量（有引用时拒绝） |
| `variables_get` | map.read | 读一个触发器变量 |
| `variables_list` | map.read | 分页列出触发器变量 |
| `variables_rename` | map.edit | 重命名触发器变量 |
| `variables_update` | map.edit | 改触发器变量的类型、数组和初始值 |

## 事件

| id | 契约 | 说明 |
|---|---|---|
| `history.changed` | 1.0.0 | 某个撤销栈上做了一步编辑、撤销或重做。 |
| `map.closed` | 1.0.0 | 当前地图关闭（包括打开另一张之前）。 |
| `map.opened` | 1.0.0 | 一张地图打开完成。开图过程中的内部步骤不单独发，只在整个过程结束时发一次。 |
| `map.saved` | 1.0.0 | 一次写出结束。 |
| `map.saving` | 1.0.0 | 即将写出地图。和 map.saved 成对出现。 |
| `module.changed` | 1.0.0 | 前台模块换了。 |
| `selection.changed` | 1.0.0 | 某个模块的选中变了。同一份选中不重复发；比界面上的选中晚一轮事件。 |
| `test.finished` | 1.0.0 | 一局地图测试结束并清理完。 |
| `test.started` | 1.0.0 | 一局地图测试启动。 |
| `theme.changed` | 1.0.0 | 界面主题换了。 |

### `history.changed`

| 字段 | 类型 | 说明 |
|---|---|---|
| `stack` | string | 哪个撤销栈：triggers、objects、mapData、mapSettings、sounds、assets。 |
| `action` | string | edit（新的一步编辑）、undo、redo。 |
| `text` | string | 那一步在撤销菜单里显示的名字。 |

### `map.closed`

| 字段 | 类型 | 说明 |
|---|---|---|
| `path` | string | 关闭的那张地图，同 map.opened 的 path。 |

### `map.opened`

| 字段 | 类型 | 说明 |
|---|---|---|
| `path` | string | 打开的地图文件；目录形式的地图是它的目录。 |
| `kind` | string | archive（地图文件）或 directory（目录形式的地图）。 |
| `generation` | integer | 编辑基线的代次，每打开一次加一。 |

### `map.saved`

| 字段 | 类型 | 说明 |
|---|---|---|
| `target` | string | 同 map.saving。 |
| `kind` | string | 同 map.saving。 |
| `ok` | boolean | 写出是否成功。 |

### `map.saving`

| 字段 | 类型 | 说明 |
|---|---|---|
| `target` | string | 要写到的地图文件。 |
| `kind` | string | save（写回当前地图）、saveAs（另存并改用新文件）、test（测试副本，不改当前地图）。 |

### `module.changed`

| 字段 | 类型 | 说明 |
|---|---|---|
| `module` | string | 新的前台模块的 id：triggers、objects、world…… |

### `selection.changed`

| 字段 | 类型 | 说明 |
|---|---|---|
| `module` | string | 报告的模块 id。 |
| `kind` | string | 选中的是哪一类：statement、trigger、category、directory、object、asset、folder、placement、region、camera、mixed、frame；什么都没选时为空。 |
| `container` | string | 所属的稳定 id：语句所在的触发器、对象的类型、资源所在的文件夹；没有就空。 |
| `ids` | string_list | 选中项的稳定 id，最多 256 个；顺序由模块定，不表示先后。 |
| `count` | integer | 一共选中了多少个（可以多于 ids 的个数）。 |

### `test.finished`

| 字段 | 类型 | 说明 |
|---|---|---|
| `run` | string | 同 test.started 的 run。 |

### `test.started`

| 字段 | 类型 | 说明 |
|---|---|---|
| `run` | string | 这一局的编号。 |
| `map` | string | 测试副本的路径。 |
| `interactive` | boolean | 作者自己点的测试为真，助手的后台测试为假。 |

### `theme.changed`

| 字段 | 类型 | 说明 |
|---|---|---|
| `theme` | string | 新主题的 id。 |
