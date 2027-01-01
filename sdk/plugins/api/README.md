# Audastra 插件接口一览

这份文档由 `tools/dev/plugin_api.py generate` 从本目录的描述文件生成，不要手改。

- `services/`：服务表里的每一项（编辑器的骨架部件）。
- `slots/`：每个插槽（界面上可以往里加东西的位置）。
- `events/`：每种事件。
- `reserved.json`：留在内核里、永远不进服务表的名字。

契约版本是三段数字。id、分组名、字段名定下来以后不改；要改含义就升契约版本。
下面的服务表是编辑器内部的接口设计：“能不能整块替换”“能不能 hook”说的是接口本身允不允许，不是第三方插件这一版能不能用。
这一版第三方插件能挂的只有 `mapTest.prepare` 的调用前（见开发指南 §14 和 hook-points），整块替换这一版都没有接上（清单里写了也不生效，见开发指南 §14 的 `provides`）；
插槽、事件和工具向第三方开放到哪一步，看各表里的“开放”一列。
服务的方法清单（`methods`）这一版都留空：现在只有编辑器内部在调用，没有哪种脚本或进程外的调用能拿来核对；
等第一种对外的绑定用到某个服务时，再把那个服务的方法写进来并升契约版本。

## 服务

| id | 契约 | 接口能不能整块替换 | 接口能不能 hook | 说明 |
|---|---|---|---|---|
| `agent.tools` | 1.0.0 | 不能 | 否 | 助手工具清单：编辑器内的实时工具和独立 MCP 的工具列表。这一版只登记说明。 |
| `mapTest.prepare` | 1.0.0 | 只有危险层可以 | 是 | 地图测试的准备：作者按测试、助手开测试局或只准备联动测试时，先走这里的 hook 链，再准备测试副本。这一版只开“调用前”一种 hook，能写的只有自己前缀下的测试环境变量（要 game.env 权限）和状态行备注。整块替换的契约留给危险层，这一版还没有接上：provides 写它只在确认框和插件页列出，不生效。 |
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
| `world.lighting` | 1.0.0 | 只能由原生函数表提供 | 否 | 世界页的视口光照：一张原生函数表（AudastraLightingV1），按镜头和地图状态给出光照、太阳阴影、地表光、点光和最小近裁剪面；只能由随程序发布的插件包的原生模块实现。契约期望值见 contracts/world.lighting。 |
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
| `contextMenus.objects.field` | 1.1.0 | 右键菜单 | 是 | 物体页字段表的右键菜单。 |
| `contextMenus.objects.item` | 1.0.0 | 右键菜单 | 是 | 物体页地图对象列表的右键菜单。 |
| `contextMenus.objects.tree` | 1.0.0 | 右键菜单 | 是 | 物体页对象目录的右键菜单。 |
| `contextMenus.triggers.blueprint` | 1.1.0 | 右键菜单 | 是 | 触发器蓝图画布的右键菜单。 |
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
| `toolbars.assets` | 1.1.0 | 按钮条 | 是 | 资源页头的按钮条。 |
| `toolbars.campaign` | 1.1.0 | 按钮条 | 是 | 战役页头的按钮条。 |
| `toolbars.entities` | 1.1.0 | 按钮条 | 是 | 地图实例页头的按钮条。 |
| `toolbars.gameUi` | 1.1.0 | 按钮条 | 是 | 界面页头的按钮条。 |
| `toolbars.objects` | 1.1.0 | 按钮条 | 是 | 物体页头的按钮条。 |
| `toolbars.triggers` | 1.1.0 | 按钮条 | 是 | 触发器页头的按钮条。 |
| `toolbars.triggers.explorer` | 1.0.0 | 按钮条 | 否 | 触发器目录栏标题行上的按钮。 |
| `world.dock` | 1.0.0 | 停靠面板 | 是 | 世界页的停靠面板。分组是默认停靠的一侧；同一侧第二个起和第一个叠成标签页。插件面板写 host = "world" 放进来（只有左右两侧）。沿用旧名。 |
| `world.toolbar` | 1.1.0 | 按钮条 | 是 | 世界页工具条。沿用旧名，以后统一改名时升契约版本。 |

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
- `plugins`：插件的按钮，摆在内置按钮后面。插件只能放进这一组。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `folder` | string | 正在显示的文件夹；地图根目录为空。 |
| `document_revision` | string | 点下去时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `toolbars.campaign`

分组（按显示顺序）：

- `file`：打开、保存战役。
- `shared`：共享数据的应用、放弃（靠右）。
- `plugins`：插件的按钮，摆在内置按钮后面。插件只能放进这一组。

### `toolbars.entities`

分组（按显示顺序）：

- `actions`：添加、删除选中。
- `plugins`：插件的按钮，摆在内置按钮后面。插件只能放进这一组。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `document_revision` | string | 点下去时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `toolbars.gameUi`

分组（按显示顺序）：

- `preview`：种族、版本、画面比例。
- `view`：渲染、边框、名称、网格、参考图等显示开关。
- `authoring`：新建界面、添加控件、删除、生成触发器、运行库（靠右）。
- `library`：添加界面、重新读取。
- `plugins`：插件的按钮，摆在内置按钮后面。插件只能放进这一组。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `document_revision` | string | 点下去时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `toolbars.objects`

分组（按显示顺序）：

- `actions`：显示原始字段、游戏目录、批量修改、新建对象。
- `plugins`：插件的按钮，摆在内置按钮后面。插件只能放进这一组。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `object_type` | string | 对象类型：unit、item、destructable、doodad、ability、buff、upgrade。 |
| `object_id` | string | 目录里的当前对象的 rawcode；没有时没有。 |
| `custom` | boolean | 它是不是自定义对象。 |
| `selection_count` | integer | 目录里选中的对象数。 |
| `document_revision` | string | 点下去时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

### `toolbars.triggers`

分组（按显示顺序）：

- `statement`：新事件、新条件、新动作、编辑参数。
- `edit`：撤销重做、变量、查找替换、地图脚本、全局代码。
- `library`：函数库、YDWE / KKWE 目录（靠右）。
- `plugins`：插件的按钮，摆在内置按钮后面。插件只能放进这一组。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `trigger_id` | integer | 正在显示的触发器的稳定 id；没有打开触发器时没有。 |
| `document_revision` | string | 点下去时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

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
- `extensions`：插件加的控件。插件只能放进这一组。
- `animation`：动画播放、暂停、单步。
- `panels`：重置视角、大纲、属性（靠右）。

上下文：

| 字段 | 类型 | 说明 |
|---|---|---|
| `document_revision` | string | 点下去时的文档修订（代次.修订号）。晚一步才做事的可以先核对文档有没有变。 |

## 插件能调用的工具

第三方 Lua 插件能用 audastra.tools.call 调用的编辑器工具。只有这里列出的工具对插件开放，参数和结果与内置助手、MCP 调用同一个工具时相同。工具分六档：读地图（map.read）、改地图（map.edit）、地图以外的文件、进程与测试局、助手、插件管理；本版只开放前两档，后四档的工具一律不开放。

| 工具 | 档位 | 说明 |
|---|---|---|
| `editor_check_trigger_graph` | map.read | 检查一段触发器语句图能不能写进地图，不改地图 |
| `editor_edit_trigger_graph` | map.edit | 按语句图修改触发器 |
| `editor_query_minimap_markers` | map.read | 分页读小地图图标（类型、像素坐标、BGRA、来源）；要带身份参数，结果字段见插件指南 §9 |
| `editor_query_trigger_graph` | map.read | 读触发器的语句图 |
| `editor_state` | map.read | 编辑器当前状态：有没有打开地图、地图文件名、工程身份、修订号和 binding_token |
| `entities_query` | map.read | 按种类（units 单位、doodads 地物、regions 区域、cameras 镜头）分页查预放置的对象，可按类型、玩家、世界坐标范围筛选 |
| `imports_get` | map.read | 读一个导入文件的信息 |
| `imports_list` | map.read | 分页列出导入文件 |
| `map_settings_get` | map.read | 读地图设置 |
| `map_settings_set` | map.edit | 改地图设置 |
| `objects_apply_text` | map.edit | 按 objects_text 的写法改物编字段 |
| `objects_create` | map.edit | 复制已有对象，新建自定义对象 |
| `objects_delete` | map.edit | 检查自定义对象的引用；要删由作者在物体编辑器里确认 |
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

### 各工具的参数

从编辑器实际登记的工具表导出（[tools.reference.json](tools.reference.json)）。“必填”以外的参数可以不写。

#### `editor_check_trigger_graph`（map.read）

按保存链生成整图脚本并做同一 JASS 检查（模板与函数库同保存）；可附 operations 批次，只在私有副本上应用、不发布。submit 返回 request_id，status 读取结果，wait_ms 可直接等待；报错落在 T 语句上时带 t 字段（trigger_text 导出的行列与函数名）

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `action` | string：`"submit"`、`"status"`、`"cancel"` | 否 |  |
| `allow_new_code` | boolean | 否 | 作者明确要求写代码（JASS）时才设 true：这一批可以新写自定义代码语句，也可以用 replace_trigger_code 把触发器写成代码。作者没有明说就不要带，照旧写 T。 |
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `dry_run` | boolean | 否 | 代码身份操作必须显式提供；true仅准备，不改变事务或撤销栈。 |
| `expected` | object | 否 |  |
| `expected.current_wct_sha256` | string | 是 |  |
| `expected.current_wtg_sha256` | string | 是 |  |
| `expected.map_object_references_sha256` | string | 否 |  |
| `expected.source_wct_sha256` | string | 是 |  |
| `expected.source_wtg_sha256` | string | 是 |  |
| `expected.ui_catalog_sha256` | string | 是 |  |
| `expected_revision` | string | 否 |  |
| `limit` | string | 否 |  |
| `offset` | string | 否 |  |
| `operations` | array | 否 |  |
| `project_identity` | string | 否 |  |
| `request_id` | string | 否 |  |
| `schema_version` | integer：`1` | 否 |  |
| `wait_ms` | integer | 否 |  |

结果字段（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `candidate` | string |
| `context_binding` | string |
| `executes_code` | boolean |
| `generation` | string |
| `ok` | boolean |
| `published` | boolean |
| `request_id` | string |
| `schema_version` | number |
| `state` | string |
| `writes_map` | boolean |

#### `editor_edit_trigger_graph`（map.edit）

在共用撤销栈中整批编辑触发器（T）；insert_text / replace_trigger_text 可用紧凑 T 写法一次写入整段逻辑，apply_feature_text 一次写入一个功能的变量与多个触发器；patch_code 按行局部改作者已有的代码（行号取自 code 表），只在作者要求改这段代码时用，新逻辑仍写 T；作者明确要求写代码时，整批带 allow_new_code=true：自定义代码语句可以写新代码（一条一行），replace_trigger_code 把整个触发器写成代码（不给 text 就照保存时生成的代码原样转，作者能再转回 T）

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `allow_new_code` | boolean | 否 | 作者明确要求写代码（JASS）时才设 true：这一批可以新写自定义代码语句，也可以用 replace_trigger_code 把触发器写成代码。作者没有明说就不要带，照旧写 T。 |
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `dry_run` | boolean | 否 |  |
| `expected` | object | 否 |  |
| `expected.current_wct_sha256` | string | 是 |  |
| `expected.current_wtg_sha256` | string | 是 |  |
| `expected.map_object_references_sha256` | string | 否 |  |
| `expected.source_wct_sha256` | string | 是 |  |
| `expected.source_wtg_sha256` | string | 是 |  |
| `expected.ui_catalog_sha256` | string | 是 |  |
| `expected_revision` | string | 否 |  |
| `operations` | array | 是 |  |
| `project_identity` | string | 否 |  |
| `schema_version` | integer：`1` | 否 |  |

#### `editor_query_minimap_markers`（map.read）

列出当前小地图图标的原始类型、坐标、BGRA 和来源，每页最多 256 条。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `offset` | integer | 否 |  |
| `project_identity` | string | 否 |  |

#### `editor_query_trigger_graph`（map.read）

查询作者当前可见的触发器（T）结构；ecas 表可用 functions（精确函数名）或 ui_layer（函数库层，如 WarVK）筛选；trigger_text 表配 trigger_id 把整个触发器导出为紧凑 T 写法；feature_text 表配 category_id 把整个类别导出为功能写法；code 表列出作者自己写的代码（地图头与自定义代码触发器，match 找含某段文字的行），配 trigger_id 或 block_kind=header 按行给正文，T 触发器加 generated=true 给出它保存时会生成的代码；presets 表（可配 type）列预设；function_examples 表配 functions 给出本图里的真实用法原句；outline 表列出全部类别和触发器的名字与编号，可用 match 按名字筛选，也可用 start/limit 分页；batch_remove_audit 表配 trigger_ids/category_ids/variable_ids 一次对整批待删目标做删除审计（只预处理整图一次，同批互相引用不误报）；legacy_trigger_references 表（可配 trigger_id）列出旧版本编辑器写法的触发器引用，附带可直接交给 editor_edit_trigger_graph 的改正 operations

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `argument_ids` | array（string） | 否 |  |
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `block_kind` | string：`"header"`、`"trigger"` | 否 |  |
| `category_id` | string | 否 |  |
| `category_ids` | array（string） | 否 |  |
| `expected_revision` | string | 否 |  |
| `from_line` | integer | 否 |  |
| `functions` | array（string） | 否 |  |
| `generated` | boolean | 否 | 只用于 code 表，配 T 触发器的 trigger_id：给出它保存时会生成的代码。 |
| `include_category_triggers` | boolean | 否 |  |
| `include_replacement_guard` | boolean | 否 |  |
| `limit` | integer | 否 |  |
| `match` | string | 否 |  |
| `operation_index` | integer | 否 |  |
| `plan` | object | 否 |  |
| `plan.allow_new_code` | boolean | 否 | 作者明确要求写代码（JASS）时才设 true：这一批可以新写自定义代码语句，也可以用 replace_trigger_code 把触发器写成代码。作者没有明说就不要带，照旧写 T。 |
| `plan.dry_run` | boolean | 否 | 代码身份操作必须显式提供；true仅准备，不改变事务或撤销栈。 |
| `plan.expected` | object | 是 |  |
| `plan.operations` | array | 是 |  |
| `plan.schema_version` | integer：`1` | 否 |  |
| `project_identity` | string | 否 |  |
| `schema_version` | integer：`1` | 否 |  |
| `start` | integer | 否 |  |
| `table` | string：`"categories"`、`"variables"`、`"triggers"`、`"ecas"`、`"arguments"`、`"map_objects"`、`"trigger_text"`、`"feature_text"`、`"code"`、`"presets"`、`"function_examples"`、`"outline"`、`"legacy_trigger_references"`、`"remove_audit"`、`"batch_remove_audit"` | 是 |  |
| `to_line` | integer | 否 |  |
| `trigger_id` | string | 否 |  |
| `trigger_ids` | array（string） | 否 |  |
| `type` | string | 否 |  |
| `ui_layer` | string | 否 |  |
| `variable_ids` | array（string） | 否 |  |

结果字段（table=categories）（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `binding` | object |
| `binding.current_wct_sha256` | string |
| `binding.current_wtg_sha256` | string |
| `binding.source_wct_sha256` | string |
| `binding.source_wtg_sha256` | string |
| `binding.ui_catalog_sha256` | string |
| `binding_token` | string |
| `content_scope` | string |
| `counts` | object |
| `counts.arguments` | string |
| `counts.categories` | string |
| `counts.ecas` | string |
| `counts.triggers` | string |
| `counts.variables` | string |
| `document_generation` | string |
| `eof` | boolean |
| `map_object_reference_diagnostics` | array |
| `map_object_reference_diagnostics[]` | object |
| `map_object_reference_diagnostics[].code` | string |
| `map_object_reference_diagnostics[].message` | string |
| `map_object_reference_diagnostics[].severity` | string |
| `map_object_reference_diagnostics[].subsystem` | string |
| `map_object_reference_diagnostics_total` | number |
| `next` | string |
| `ok` | boolean |
| `project_identity` | string |
| `query_mode` | string |
| `revision` | string |
| `rows` | array |
| `rows[]` | object |
| `rows[].category_id` | number |
| `rows[].flags` | object |
| `rows[].flags.comment` | number |
| `rows[].name` | object |
| `rows[].name.encoding` | string |
| `rows[].name.raw_bytes_hex` | string |
| `rows[].name.text` | string |
| `rows[].ref` | object |
| `rows[].ref.id` | string |
| `rows[].ref.kind` | string |
| `rows[].source_span` | object |
| `rows[].source_span.fingerprint` | string |
| `rows[].source_span.length` | string |
| `rows[].source_span.member` | string |
| `rows[].source_span.offset` | string |
| `rows[].source_span.source` | string |
| `rows[].source_span.state` | string |
| `rows[].triggers` | array |
| `rows[].triggers[]` | object |
| `schema_version` | number |
| `start` | number |
| `table` | string |
| `total` | string |

结果字段（table=ecas）（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `binding` | object |
| `binding.current_wct_sha256` | string |
| `binding.current_wtg_sha256` | string |
| `binding.source_wct_sha256` | string |
| `binding.source_wtg_sha256` | string |
| `binding.ui_catalog_sha256` | string |
| `binding_token` | string |
| `content_scope` | string |
| `counts` | object |
| `counts.arguments` | string |
| `counts.categories` | string |
| `counts.ecas` | string |
| `counts.triggers` | string |
| `counts.variables` | string |
| `document_generation` | string |
| `eof` | boolean |
| `map_object_reference_diagnostics` | array |
| `map_object_reference_diagnostics[]` | object |
| `map_object_reference_diagnostics[].code` | string |
| `map_object_reference_diagnostics[].message` | string |
| `map_object_reference_diagnostics[].severity` | string |
| `map_object_reference_diagnostics[].subsystem` | string |
| `map_object_reference_diagnostics_total` | number |
| `next` | string |
| `ok` | boolean |
| `project_identity` | string |
| `query_mode` | string |
| `revision` | string |
| `rows` | array |
| `schema_version` | number |
| `start` | number |
| `table` | string |
| `total` | string |

结果字段（table=outline）（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `binding_token` | string |
| `categories` | array |
| `categories[]` | object |
| `categories[].id` | string |
| `categories[].name` | string |
| `categories[].triggers` | array |
| `categories[].triggers[]` | object |
| `content_scope` | string |
| `document_generation` | string |
| `map_object_reference_diagnostics` | array |
| `map_object_reference_diagnostics[]` | object |
| `map_object_reference_diagnostics[].code` | string |
| `map_object_reference_diagnostics[].message` | string |
| `map_object_reference_diagnostics[].severity` | string |
| `map_object_reference_diagnostics[].subsystem` | string |
| `map_object_reference_diagnostics_total` | number |
| `ok` | boolean |
| `project_identity` | string |
| `revision` | string |
| `schema_version` | number |
| `table` | string |
| `trigger_count` | string |

结果字段（table=triggers）（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `binding` | object |
| `binding.current_wct_sha256` | string |
| `binding.current_wtg_sha256` | string |
| `binding.source_wct_sha256` | string |
| `binding.source_wtg_sha256` | string |
| `binding.ui_catalog_sha256` | string |
| `binding_token` | string |
| `content_scope` | string |
| `counts` | object |
| `counts.arguments` | string |
| `counts.categories` | string |
| `counts.ecas` | string |
| `counts.triggers` | string |
| `counts.variables` | string |
| `document_generation` | string |
| `eof` | boolean |
| `map_object_reference_diagnostics` | array |
| `map_object_reference_diagnostics[]` | object |
| `map_object_reference_diagnostics[].code` | string |
| `map_object_reference_diagnostics[].message` | string |
| `map_object_reference_diagnostics[].severity` | string |
| `map_object_reference_diagnostics[].subsystem` | string |
| `map_object_reference_diagnostics_total` | number |
| `next` | string |
| `ok` | boolean |
| `project_identity` | string |
| `query_mode` | string |
| `revision` | string |
| `rows` | array |
| `rows[]` | object |
| `rows[].category_id` | number |
| `rows[].description` | object |
| `rows[].description.encoding` | string |
| `rows[].description.raw_bytes_hex` | string |
| `rows[].description.text` | string |
| `rows[].ecas` | array |
| `rows[].flags` | object |
| `rows[].flags.custom_text` | number |
| `rows[].flags.enabled` | number |
| `rows[].flags.initially_closed` | number |
| `rows[].flags.initially_on` | boolean |
| `rows[].flags.run_on_init` | number |
| `rows[].flags.type` | number |
| `rows[].name` | object |
| `rows[].name.encoding` | string |
| `rows[].name.raw_bytes_hex` | string |
| `rows[].name.text` | string |
| `rows[].name_derived_trigger_symbol` | string |
| `rows[].ref` | object |
| `rows[].ref.id` | string |
| `rows[].ref.kind` | string |
| `rows[].script_symbol_state` | string |
| `rows[].source_span` | object |
| `rows[].source_span.fingerprint` | string |
| `rows[].source_span.length` | string |
| `rows[].source_span.member` | string |
| `rows[].source_span.offset` | string |
| `rows[].source_span.source` | string |
| `rows[].source_span.state` | string |
| `schema_version` | number |
| `start` | number |
| `table` | string |
| `total` | string |

结果字段（table=variables）（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `binding` | object |
| `binding.current_wct_sha256` | string |
| `binding.current_wtg_sha256` | string |
| `binding.source_wct_sha256` | string |
| `binding.source_wtg_sha256` | string |
| `binding.ui_catalog_sha256` | string |
| `binding_token` | string |
| `content_scope` | string |
| `counts` | object |
| `counts.arguments` | string |
| `counts.categories` | string |
| `counts.ecas` | string |
| `counts.triggers` | string |
| `counts.variables` | string |
| `document_generation` | string |
| `eof` | boolean |
| `map_object_reference_diagnostics` | array |
| `map_object_reference_diagnostics[]` | object |
| `map_object_reference_diagnostics[].code` | string |
| `map_object_reference_diagnostics[].message` | string |
| `map_object_reference_diagnostics[].severity` | string |
| `map_object_reference_diagnostics[].subsystem` | string |
| `map_object_reference_diagnostics_total` | number |
| `next` | string |
| `ok` | boolean |
| `project_identity` | string |
| `query_mode` | string |
| `revision` | string |
| `rows` | array |
| `rows[]` | object |
| `rows[].flags` | object |
| `rows[].flags.array_size` | number |
| `rows[].flags.initialized` | number |
| `rows[].flags.is_array` | number |
| `rows[].flags.unknown` | number |
| `rows[].name` | object |
| `rows[].name.encoding` | string |
| `rows[].name.raw_bytes_hex` | string |
| `rows[].name.text` | string |
| `rows[].ref` | object |
| `rows[].ref.id` | string |
| `rows[].ref.kind` | string |
| `rows[].source_span` | object |
| `rows[].source_span.fingerprint` | string |
| `rows[].source_span.length` | string |
| `rows[].source_span.member` | string |
| `rows[].source_span.offset` | string |
| `rows[].source_span.source` | string |
| `rows[].source_span.state` | string |
| `rows[].type_name` | object |
| `rows[].type_name.encoding` | string |
| `rows[].type_name.raw_bytes_hex` | string |
| `rows[].type_name.text` | string |
| `rows[].value` | object |
| `rows[].value.encoding` | string |
| `rows[].value.raw_bytes_hex` | string |
| `rows[].value.text` | string |
| `schema_version` | number |
| `start` | number |
| `table` | string |
| `total` | string |

#### `editor_state`（map.read）

读取当前编辑器地图与修订

没有参数。

结果字段（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `binding_token` | string |
| `busy` | boolean |
| `document_generation` | string |
| `edit_tracking_ready` | boolean |
| `hlua_project` | object |
| `hlua_project.available` | boolean |
| `hlua_project.recognized` | boolean |
| `lua_source` | object |
| `lua_source.connected` | boolean |
| `lua_source.folder_path` | string |
| `lua_source.linked` | boolean |
| `lua_source.missing` | boolean |
| `lua_source.path` | string |
| `lua_source.snapshot_sha256` | string |
| `lua_source.source` | string |
| `map` | string |
| `map_file` | string |
| `ok` | boolean |
| `opened` | boolean |
| `project_identity` | string |
| `revision` | string |
| `scope` | string |
| `source_change_suspected` | boolean |
| `source_checked_in_this_call` | boolean |
| `source_sha256` | string |
| `trigger_tools_ready` | boolean |
| `ui_catalog_sha256` | string |

#### `entities_query`（map.read）

查询当前原会话/活动事务的单位、地物、区域或镜头；默认64、最多128行，完整JSON最多256KiB。filter条件取交集：type_id精确四字节且区分大小写（可用hex:xxxxxxxx），仅units/doodads可用；player精确int32，仅units可用。world_rect={left,bottom,right,top}为有限世界坐标闭矩形，匹配摆放XY、镜头targetXY或相交区域；匹配到只有网格坐标的特殊地物或非有限位置时明确拒绝，不猜坐标。先筛选再分页，每次最多扫描4096条，未知总数为null。续页回传原cursor和同filter，不同时传start_index。source_index和row_key仅在返回修订内有效；查询不编辑或保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_member_sha256` | string | 否 |  |
| `expected_revision` | string | 否 |  |
| `filter` | object | 否 |  |
| `filter.player` | integer | 否 |  |
| `filter.type_id` | string | 否 |  |
| `filter.world_rect` | object | 否 |  |
| `kind` | string：`"units"`、`"doodads"`、`"regions"`、`"cameras"` | 是 |  |
| `page` | object | 否 |  |
| `page.cursor` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `page.start_index` | string | 否 |  |
| `project_identity` | string | 否 |  |

#### `imports_get`（map.read）

以imports_list返回的import_id与expected_inventory_sha256读取同一快照的单项元数据。返回原flags/raw path、唯一路径或双候选歧义、来源层、存在状态、bytes/SHA及未保存路径状态；pending字节为reported_bytes且SHA未知。所有导入载荷保持opaque，绝不返回text/data/Base64或按扩展名解析；不修改、删除或保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_inventory_sha256` | string | 是 |  |
| `expected_revision` | string | 否 |  |
| `import_id` | string | 是 |  |
| `project_identity` | string | 否 |  |

#### `imports_list`（map.read）

只读导入元数据：分别列IMP原记录（保留flags/raw path与歧义）、物理命名成员、queued-unfrozen队列。query按原路径UTF-8字节区分大小写包含匹配，默认64/最多128行，每页谓词最多4096次；unknown总数为null，opaque覆盖为partial。cursor绑定文档/源SHA/IMP/资产修订及query。字节数与SHA只证明原source_path内容，路径覆盖单列。所有载荷不透明，不读正文、不编辑或保存；正文最多252KiB，身份散列最多256名/64MiB。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_inventory_sha256` | string | 否 |  |
| `expected_revision` | string | 否 |  |
| `page` | object | 否 |  |
| `page.cursor` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `project_identity` | string | 否 |  |
| `query` | string | 否 |  |

结果字段（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `archive_internal_metadata_enumerated` | boolean |
| `binding` | object |
| `binding.asset_revision` | string |
| `binding.content_scope` | string |
| `binding.document_generation` | string |
| `binding.project_identity` | string |
| `binding.revision` | string |
| `binding.source_sha256` | string |
| `binding_token` | string |
| `coverage` | string |
| `examined` | number |
| `excluded_reserved_input_rows` | string |
| `has_opaque_archive_members` | boolean |
| `imp_record_count` | string |
| `imp_sha256` | null |
| `imp_source_path` | null |
| `imp_state` | string |
| `includes_unsaved_changes` | boolean |
| `inventory_sha256` | string |
| `known_row_count` | string |
| `lower_layer_coverage` | string |
| `matched_total` | string |
| `metadata_scope` | string |
| `next_cursor` | null |
| `ok` | boolean |
| `payloads_opaque` | boolean |
| `physical_member_count` | string |
| `project_identity` | string |
| `queued_count` | string |
| `read_only` | boolean |
| `revision` | string |
| `rows` | array |
| `rows[]` | object |
| `rows[].archive_path` | string |
| `rows[].bytes` | string |
| `rows[].candidates` | array |
| `rows[].candidates[]` | object |
| `rows[].flags` | null |
| `rows[].import_id` | string |
| `rows[].kind` | string |
| `rows[].overlay_state` | string |
| `rows[].override` | string |
| `rows[].payload_opaque` | boolean |
| `rows[].raw_path` | string |
| `rows[].raw_path_hex` | string |
| `rows[].reported_bytes` | null |
| `rows[].sha256` | string |
| `rows[].source_layer` | string |
| `rows[].source_path` | string |
| `rows[].state` | string |
| `scan_budget_exhausted` | boolean |
| `schema_version` | number |
| `source_kind` | string |
| `text_available` | boolean |
| `truncated` | boolean |

#### `map_settings_get`（map.read）

读取当前原会话/活动事务的真实W3I。文字value为TRIGSTR解析结果，wire_value为原wire文字，raw为写入预条件；解析不明或非UTF-8时value为null并返回原hex/诊断。返回稳定setting_id=w3i、成员SHA、修订、总数及截断；玩家/队伍/科技/天气/加载画面仅只读，单节最多128项、完整JSON最多256KiB。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_member_sha256` | string | 否 |  |
| `expected_revision` | string | 否 |  |
| `project_identity` | string | 否 |  |

#### `map_settings_set`（map.edit）

原子修改经典完整v25 W3I既有地图名/作者/描述/建议玩家/game_data_set，1..32项。文字value是UTF-8字面量，最多4096字节、不接受TRIGSTR_开头。作者/描述/建议玩家原值是TRIGSTR时保留原引用并改写对应唯一WTS正文，所有同编号引用一并受影响；须显式write_mode=shared_string。同时改W3I literal/数值时用mixed；只改W3I用literal。地图名沿用非空literal写入。expected_raw绑定原wire字节而非解析文字。setting_id=w3i、expected_revision和原W3I SHA必填；原WTS来源另行绑定，缺失/重复/漂移拒绝，沿原Undo/密封事务，不保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `changes` | array（object） | 是 |  |
| `expected_member_sha256` | string | 是 |  |
| `expected_revision` | string | 否 |  |
| `project_identity` | string | 否 |  |
| `setting_id` | string：`"w3i"` | 是 |  |
| `write_mode` | string：`"literal"`、`"shared_string"`、`"mixed"` | 是 |  |

#### `objects_apply_text`（map.edit）

按 objects_text 的写法修改字段：只写要改的行，括号里的字段键决定改哪一项，显示名和 // 注释忽略。值写数字、"文本"、'A000'、true/false 或 ['A000','A001']。1..128 行整批校验、整批生效，错误带行号；进入撤销栈，不保存。只写作者要改的字段；改写文字时沿用原文的颜色代码（\|cffRRGGBB…\|r）和换行（\|n）。返回里有 notes 时照着处理。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `allow_out_of_range` | boolean | 否 | 作者明确要范围以外的数值（如 -10 的生命回复）时为 true；数量一类的字段填负数可能让游戏崩溃，看 objects_get 的 negative_value。藏图标的写法（按钮位置 X 填 0、Y 填 -11，两个一起写）不用带 |
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `id` | string | 是 |  |
| `kind` | string：`"unit"`、`"item"`、`"ability"`、`"buff"`、`"destructable"`、`"doodad"`、`"upgrade"` | 是 |  |
| `project_identity` | string | 否 |  |
| `text` | string | 是 |  |

#### `objects_create`（map.edit）

复制已有标准或自定义对象；new_id省略时分配不冲突的四字节id，name写进物体的名字（科技每一级各有一个名字，这里只写第1级，其余用objects_set_fields）。创建也必须绑定修订，进入原事务/撤销栈，不保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `base_id` | string | 是 |  |
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `kind` | string：`"unit"`、`"item"`、`"ability"`、`"buff"`、`"destructable"`、`"doodad"`、`"upgrade"` | 是 |  |
| `name` | string | 否 |  |
| `new_id` | string | 否 |  |
| `project_identity` | string | 否 |  |

#### `objects_delete`（map.edit）

删除自定义对象。先查还有没有地方在用：确定在用的不删，返回都在哪里，先改掉那些地方。没有确定的引用时，编辑器弹出窗口，把可能在用的地方列给作者，作者点了“删除”才删，返回 deleted；作者没同意就到此为止，不要再试。要删几个就一次写进 ids，作者只用点一次。插件和外部程序调用时不弹窗，只返回查到的，要删就请作者在物体编辑器里选中它，看过引用后自己确认。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `id` | string | 否 |  |
| `ids` | array（string） | 否 | 一次删几个同类的对象，和 id 写一个 |
| `kind` | string：`"unit"`、`"item"`、`"ability"`、`"buff"`、`"destructable"`、`"doodad"`、`"upgrade"` | 是 |  |
| `project_identity` | string | 否 |  |

#### `objects_field_options`（map.read）

分页查询字段真实枚举或可选引用对象。受对象/技能限制的字段可提供id；不会要求猜rawcode。布尔返回真/假，列表选项仅为条目。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `field` | string | 是 |  |
| `id` | string | 否 |  |
| `kind` | string：`"unit"`、`"item"`、`"ability"`、`"buff"`、`"destructable"`、`"doodad"`、`"upgrade"` | 是 |  |
| `page` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `page.offset` | integer | 否 |  |
| `project_identity` | string | 否 |  |

#### `objects_get`（map.read）

读取对象当前值、继承默认值、中文字段名、原始键、类型和覆盖状态。fields可筛选原生四字节键或LNI键，字段结果有界分页。值是字符串表引用（TRIGSTR_）时，display_value 是原文，颜色代码和换行都照原样。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `fields` | array（string） | 否 |  |
| `id` | string | 是 |  |
| `include_unset` | boolean | 否 | 原版和地图里都没有写值的字段也列出来，像步兵的投射物图像；objects_get 里它们的 value_source 是 unset。fields 点了名的不用带 |
| `kind` | string：`"unit"`、`"item"`、`"ability"`、`"buff"`、`"destructable"`、`"doodad"`、`"upgrade"` | 是 |  |
| `page` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `page.offset` | integer | 否 |  |
| `project_identity` | string | 否 |  |

#### `objects_list`（map.read）

分页读取七类物编的 id、名称、来源及父对象；page.limit 上限128。name 是物体自己的名字，display_name 是编辑器里显示的：战役英雄用专名，同名的带区分用的后缀，如“水元素 (等级 1)”；跟作者说到某个物体时用 display_name，query 两个都查。返回当前 project_identity/revision供后续修改使用。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `kind` | string：`"unit"`、`"item"`、`"ability"`、`"buff"`、`"destructable"`、`"doodad"`、`"upgrade"` | 是 |  |
| `page` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `page.offset` | integer | 否 |  |
| `project_identity` | string | 否 |  |
| `query` | string | 否 |  |
| `scope` | string：`"standard"`、`"custom"`、`"all"` | 否 |  |

#### `objects_set_fields`（map.edit）

原子修改1..128个字段并进入共用事务/撤销栈。数值按类型/范围校验，布尔用true/false，列表用有序字符串数组，引用必须实际存在。返回前后值和新修订，不保存。只改作者要的字段；改写文字前先读原文，沿用它的颜色代码（\|cffRRGGBB…\|r）和换行（\|n）。返回里有 notes 时照着处理。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `allow_out_of_range` | boolean | 否 | 作者明确要范围以外的数值（如 -10 的生命回复）时为 true；数量一类的字段填负数可能让游戏崩溃，看 objects_get 的 negative_value。藏图标的写法（按钮位置 X 填 0、Y 填 -11，两个一起写）不用带 |
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `changes` | array（object） | 是 |  |
| `expected_revision` | string | 否 |  |
| `id` | string | 是 |  |
| `kind` | string：`"unit"`、`"item"`、`"ability"`、`"buff"`、`"destructable"`、`"doodad"`、`"upgrade"` | 是 |  |
| `project_identity` | string | 否 |  |

#### `objects_text`（map.read）

把对象字段读成紧凑文本，一行一个：显示名 (字段[:等级]) = 值  // 引用对象名；装饰物冒号后面是第几种变化。默认只列已覆盖的字段，all=true 列全部有值的；fields 点了名的都列。改几行后交给 objects_apply_text。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `all` | boolean | 否 |  |
| `fields` | array（string） | 否 |  |
| `id` | string | 是 |  |
| `include_unset` | boolean | 否 | 原版和地图里都没有写值的字段也列出来，像步兵的投射物图像；objects_get 里它们的 value_source 是 unset。fields 点了名的不用带 |
| `kind` | string：`"unit"`、`"item"`、`"ability"`、`"buff"`、`"destructable"`、`"doodad"`、`"upgrade"` | 是 |  |

#### `project_search`（map.read）

只读当前工程全局搜索，与界面共用SearchProjectPage：物体名称/ID、触发器名称/参数文本、变量、声音、资源、摆放、区域/镜头及已生成的代码声明。UTF8模糊匹配；11类coverage分别报告unknown/partial及预算截断。分页只访问最多128条排序窗口，window_has_more提示缩小查询；不冒称无限全图索引。cursor绑定当时那份内容的复合修订、原查询、所有预算、页长与实际窗口SHA，翻页沿用同一份。结果对应提出时或之后的内容；content_current=false表示整理期间又改过，这时不附binding_token。参数返回所属触发器/ECA/Argument稳定ID及有界原值；不导航、不读资源正文、不执行脚本、不编辑或保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `budget` | object | 否 |  |
| `budget.max_examined_per_category` | integer | 否 |  |
| `budget.max_result_bytes` | integer | 否 |  |
| `budget.max_trigger_nodes` | integer | 否 |  |
| `budget.max_trigger_text_bytes` | integer | 否 |  |
| `budget.window_limit` | integer | 否 |  |
| `expected_context_revision` | string | 否 |  |
| `page` | object | 否 |  |
| `page.cursor` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `project_identity` | string | 否 |  |
| `query` | string | 否 |  |

#### `query_terrain_points`（map.read）

按原terrain_binding查询1..256个世界坐标的地高、最近原顶点、贴图、悬崖和静态WPM原始通行位。缺WPM、超出WPM半开边界分别报告；不等同游戏动态寻路。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `points` | array（object） | 是 |  |
| `project_identity` | string | 否 |  |
| `terrain_binding` | object | 是 |  |
| `terrain_binding.document_generation` | string | 是 |  |
| `terrain_binding.document_id` | string | 是 |  |
| `terrain_binding.revision` | string | 是 |  |
| `terrain_binding.session_identity` | string | 是 |  |
| `terrain_binding.source_sha256` | string | 是 |  |
| `terrain_binding.terrain_revision` | string | 是 |  |
| `terrain_binding.terrain_source_revision` | string | 是 |  |

#### `sounds_get`（map.read）

按查询返回的原名字hex sound_id读取唯一声音定义，fields可选目录字段键；保留精确raw、默认哨兵、成员SHA和修订。非UTF-8名字保留hex，不用界面行号；重复原名字拒绝选择，生成脚本符号冲突及非classic v1仅只读。完整JSON最多256KiB，不编辑或保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_member_sha256` | string | 否 |  |
| `expected_revision` | string | 否 |  |
| `fields` | array（string） | 否 |  |
| `project_identity` | string | 否 |  |
| `sound_id` | string | 是 |  |

#### `sounds_list`（map.read）

只读当前声音定义清单，不是声音文件。query按原名字/路径UTF-8字节区分大小写包含匹配；默认64、最多128行/256KiB，每次最多检查4096定义。返回sound:原名字hex稳定ID、来源SHA/修订、完整定义总数、未知匹配总数null与续页cursor。缺失明确返回missing，歧义/损坏不伪造空表；不编辑或保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_member_sha256` | string | 否 |  |
| `expected_revision` | string | 否 |  |
| `page` | object | 否 |  |
| `page.cursor` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `page.start_index` | string | 否 |  |
| `project_identity` | string | 否 |  |
| `query` | string | 否 |  |

#### `sounds_update`（map.edit）

原子修改唯一已有classic W3S v1声音volume/fade_in/fade_out。value必须是真整数：volume=-1默认或0..127；淡入/淡出为原速率，-1默认或非负int32，不是毫秒。须原sound_id、expected_revision、成员SHA与expected_raw；重复原名字/gg_snd符号、未知布局、晚失败全部拒绝。1..32项走原Undo/密封事务及32项累计预算，返回前后值和新修订，不保存。create/delete、其它属性及导入写不支持。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `changes` | array（object） | 是 |  |
| `expected_member_sha256` | string | 是 |  |
| `expected_revision` | string | 否 |  |
| `project_identity` | string | 否 |  |
| `sound_id` | string | 是 |  |

#### `strings_query`（map.read）

读取当前WTS原字符串表，value为正文文字，不递归解析正文中的TRIGSTR。默认64、最多128行/256KiB，返回稳定string_id、精确raw、成员SHA、修订、总数、截断和续页cursor；cursor绑定原修订/成员SHA，不能同时传start_index。缺失/歧义/重复ID保留状态，不补空表。只读，不保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_member_sha256` | string | 否 |  |
| `expected_revision` | string | 否 |  |
| `page` | object | 否 |  |
| `page.cursor` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `page.start_index` | string | 否 |  |
| `project_identity` | string | 否 |  |

#### `strings_set`（map.edit）

按稳定string_id原子修改1..32项已存在的唯一WTS正文，value为UTF-8字面量、每项最多4096字节。必须显式write_mode=shared_string：会影响所有引用该ID的字段；不改W3I wire引用，不创建/删除/重编号。expected_raw绑定原正文、expected_revision和成员SHA必填；重复ID/缺失/歧义/非法编码拒绝，沿原Undo/密封事务，不保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `changes` | array（object） | 是 |  |
| `expected_member_sha256` | string | 是 |  |
| `expected_revision` | string | 否 |  |
| `project_identity` | string | 否 |  |
| `write_mode` | string：`"shared_string"` | 是 |  |

#### `variables_create`（map.edit）

创建变量并进入原撤销/事务。默认非数组、长度1、未初始化、空初值；initial_value是WTG文本，initialized=true时须为类型可验证的字面值、真实预设或null，不执行表达式。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `array_size` | integer | 否 |  |
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `initial_value` | string | 否 |  |
| `initialized` | boolean | 否 |  |
| `is_array` | boolean | 否 |  |
| `name` | string | 是 |  |
| `project_identity` | string | 否 |  |
| `type_name` | string | 是 |  |

结果字段（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `after` | object |
| `after.flags` | object |
| `after.flags.array_size` | number |
| `after.flags.initialized` | number |
| `after.flags.is_array` | number |
| `after.flags.unknown` | number |
| `after.name` | object |
| `after.name.encoding` | string |
| `after.name.raw_bytes_hex` | string |
| `after.name.text` | string |
| `after.ref` | object |
| `after.ref.id` | string |
| `after.ref.kind` | string |
| `after.source_span` | object |
| `after.source_span.fingerprint` | string |
| `after.source_span.length` | string |
| `after.source_span.member` | string |
| `after.source_span.offset` | string |
| `after.source_span.source` | string |
| `after.source_span.state` | string |
| `after.type_name` | object |
| `after.type_name.encoding` | string |
| `after.type_name.raw_bytes_hex` | string |
| `after.type_name.text` | string |
| `after.value` | object |
| `after.value.encoding` | string |
| `after.value.raw_bytes_hex` | string |
| `after.value.text` | string |
| `applied_operations` | string |
| `before` | null |
| `before_binding` | object |
| `before_binding.current_wct_sha256` | string |
| `before_binding.current_wtg_sha256` | string |
| `before_binding.source_wct_sha256` | string |
| `before_binding.source_wtg_sha256` | string |
| `before_binding.ui_catalog_sha256` | string |
| `binding` | object |
| `binding.current_wct_sha256` | string |
| `binding.current_wtg_sha256` | string |
| `binding.source_wct_sha256` | string |
| `binding.source_wtg_sha256` | string |
| `binding.ui_catalog_sha256` | string |
| `binding_token` | string |
| `changed` | boolean |
| `changes` | object |
| `changes.added_records` | number |
| `changes.changed_records` | number |
| `changes.examples` | array |
| `changes.examples[]` | object |
| `changes.examples[].after` | object |
| `changes.examples[].before` | null |
| `changes.examples_complete` | boolean |
| `changes.items` | array |
| `changes.items[]` | object |
| `changes.items[].after` | object |
| `changes.items[].before` | null |
| `changes.items[].kind` | string |
| `changes.items[].object_id` | string |
| `changes.items[].record_id` | string |
| `changes.items[].record_kind` | string |
| `changes.items[].source_trigger_id` | string |
| `changes.items[].target` | string |
| `changes.items[].title` | string |
| `changes.removed_records` | number |
| `changes.trigger_nodes` | number |
| `document_generation` | string |
| `external_dependencies_verified` | boolean |
| `id` | string |
| `indexed_references` | string |
| `ok` | boolean |
| `project_identity` | string |
| `renames` | array |
| `revision` | string |
| `runtime_verified` | boolean |
| `saved` | boolean |
| `scope` | string |

#### `variables_delete`（map.edit）

按精确StableId删除变量；用query_trigger_graph的remove_audit取证，code_audits确认完整代码清单。确定引用或证据缺口仍拒绝，不自动保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `code_audits` | array | 否 |  |
| `expected_revision` | string | 否 |  |
| `id` | string | 是 |  |
| `project_identity` | string | 否 |  |

#### `variables_get`（map.read）

以非零规范十进制 StableId 精确读取一个变量；缺失或歧义拒绝，不按名称或行号定位。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `id` | string | 是 |  |
| `project_identity` | string | 否 |  |

结果字段（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `binding` | object |
| `binding.current_wct_sha256` | string |
| `binding.current_wtg_sha256` | string |
| `binding.source_wct_sha256` | string |
| `binding.source_wtg_sha256` | string |
| `binding.ui_catalog_sha256` | string |
| `binding_token` | string |
| `counts` | object |
| `counts.arguments` | string |
| `counts.categories` | string |
| `counts.ecas` | string |
| `counts.triggers` | string |
| `counts.variables` | string |
| `document_generation` | string |
| `eof` | boolean |
| `id` | string |
| `next` | string |
| `ok` | boolean |
| `project_identity` | string |
| `query_mode` | string |
| `revision` | string |
| `schema_version` | number |
| `scope` | string |
| `start` | number |
| `table` | string |
| `total` | string |
| `variable` | object |
| `variable.flags` | object |
| `variable.flags.array_size` | number |
| `variable.flags.initialized` | number |
| `variable.flags.is_array` | number |
| `variable.flags.unknown` | number |
| `variable.name` | object |
| `variable.name.encoding` | string |
| `variable.name.raw_bytes_hex` | string |
| `variable.name.text` | string |
| `variable.ref` | object |
| `variable.ref.id` | string |
| `variable.ref.kind` | string |
| `variable.source_span` | object |
| `variable.source_span.fingerprint` | string |
| `variable.source_span.length` | string |
| `variable.source_span.member` | string |
| `variable.source_span.offset` | string |
| `variable.source_span.source` | string |
| `variable.source_span.state` | string |
| `variable.type_name` | object |
| `variable.type_name.encoding` | string |
| `variable.type_name.raw_bytes_hex` | string |
| `variable.type_name.text` | string |
| `variable.value` | object |
| `variable.value.encoding` | string |
| `variable.value.raw_bytes_hex` | string |
| `variable.value.text` | string |

#### `variables_list`（map.read）

按文档顺序分页读取变量完整记录；page.limit=1..128，默认64。返回真实身份、修订和图 binding，不保存。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `expected_revision` | string | 否 |  |
| `page` | object | 否 |  |
| `page.limit` | integer | 否 |  |
| `page.offset` | integer | 否 |  |
| `project_identity` | string | 否 |  |

结果字段（在测试夹具上实际调用得到；只列字段和类型，没有值的数组写 array）：

| 字段 | 类型 |
|---|---|
| `binding` | object |
| `binding.current_wct_sha256` | string |
| `binding.current_wtg_sha256` | string |
| `binding.source_wct_sha256` | string |
| `binding.source_wtg_sha256` | string |
| `binding.ui_catalog_sha256` | string |
| `binding_token` | string |
| `counts` | object |
| `counts.arguments` | string |
| `counts.categories` | string |
| `counts.ecas` | string |
| `counts.triggers` | string |
| `counts.variables` | string |
| `document_generation` | string |
| `eof` | boolean |
| `limit` | number |
| `next` | string |
| `ok` | boolean |
| `project_identity` | string |
| `query_mode` | string |
| `revision` | string |
| `rows` | array |
| `rows[]` | object |
| `rows[].flags` | object |
| `rows[].flags.array_size` | number |
| `rows[].flags.initialized` | number |
| `rows[].flags.is_array` | number |
| `rows[].flags.unknown` | number |
| `rows[].name` | object |
| `rows[].name.encoding` | string |
| `rows[].name.raw_bytes_hex` | string |
| `rows[].name.text` | string |
| `rows[].ref` | object |
| `rows[].ref.id` | string |
| `rows[].ref.kind` | string |
| `rows[].source_span` | object |
| `rows[].source_span.fingerprint` | string |
| `rows[].source_span.length` | string |
| `rows[].source_span.member` | string |
| `rows[].source_span.offset` | string |
| `rows[].source_span.source` | string |
| `rows[].source_span.state` | string |
| `rows[].type_name` | object |
| `rows[].type_name.encoding` | string |
| `rows[].type_name.raw_bytes_hex` | string |
| `rows[].type_name.text` | string |
| `rows[].value` | object |
| `rows[].value.encoding` | string |
| `rows[].value.raw_bytes_hex` | string |
| `rows[].value.text` | string |
| `schema_version` | number |
| `scope` | string |
| `start` | number |
| `table` | string |
| `total` | string |
| `truncated` | boolean |

#### `variables_rename`（map.edit）

使用原RawText原子改名并更新明确typed引用。不透明代码默认拒绝；code_audits仅接受既有逐块SHA/编码/符号绑定审计，不能声称外部依赖或运行已验证。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `code_audits` | array（object） | 否 |  |
| `expected_revision` | string | 否 |  |
| `id` | string | 是 |  |
| `name` | string | 是 |  |
| `project_identity` | string | 否 |  |

#### `variables_update`（map.edit）

原子修改实际提供的类型、数组、长度、初始化flag或初值；changes不能为空，未提供值保留，不自动清空初值或修正长度。普通变量改成数组时，用着它的参数自动带上下标0，个数在indexed_references；带着下标在用的数组不能改回普通变量。改名使用variables_rename。

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `binding_token` | string | 否 | editor_state 等结果里的 binding_token；可代替 project_identity、expected_revision 和 expected |
| `changes` | object | 是 |  |
| `changes.array_size` | integer | 否 |  |
| `changes.initial_value` | string | 否 |  |
| `changes.initialized` | boolean | 否 |  |
| `changes.is_array` | boolean | 否 |  |
| `changes.type_name` | string | 否 |  |
| `expected_revision` | string | 否 |  |
| `id` | string | 是 |  |
| `project_identity` | string | 否 |  |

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
