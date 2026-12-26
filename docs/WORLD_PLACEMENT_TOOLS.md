# 世界放置工具

编辑器内置助手和独立 MCP 服务共用 `entities_create`、`entities_delete`、`entities_copy`、
`entities_rotate` 和 `entities_transform`。这些工具修改地图中的实例，不新建物编类型。先用 `objects_list` 或
`objects_get` 确认物体 ID，再用 `entities_query` 获取当前地图的修订和成员身份。

这些工具都需要编辑权限。内置助手使用当前工程的地图会话和撤销栈；独立 MCP 需要通过
`begin_edit` 开启事务。调用工具后仍须经过正常预览、验证和保存，回执中的 `saved` 为
`false`，不表示已经写入地图。

## 新建实例

`entities_create` 每批接受 1–32 项。`kind` 指定存储成员：`units` 可同时包含单位和物品，
`doodads` 可同时包含装饰物和可破坏物。不同成员分批操作。

| 参数 | 含义 |
|---|---|
| `object_kind` | `unit`、`item`、`doodad` 或 `destructable` |
| `object_id` | 原版或自定义物编 ID，区分大小写 |
| `x`、`y` | 游戏世界坐标，必须在当前地形边界内。有路径贴图的可破坏物（树、桥、门）进游戏后会对齐到 64 的格子，世界页也按对齐后的位置显示 |
| `height_offset` | 相对当前采样地面的放置高度，默认 0 |
| `facing_radians` | `[0, 2π)` 弧度，默认 `3π/2`。物编写了固定朝向的装饰物和可破坏物（多数桥、门）始终用固定朝向 |
| `scale` | 同时提供 `x`、`y`、`z`，每轴大于 0 且不超过 1000，默认均为 1；物编允许的范围不含 1 时取最近的边界 |
| `variation` | 第几种变化，从 0 数起，默认 0。物编里从 1 数起，变化 1 就是这里的 0 |
| `random_look` | 为 `true` 时，没给的 `variation`、`facing_radians`、`scale` 随机，取法和世界页摆放一样：变化在这种物体有的里面挑，朝向取整度数，大小取物编允许的范围，物编定死的不变。同样的参数总是得到同一个样子，先预览再提交不会变。只用于装饰物和可破坏物 |
| `owner` | 单位玩家编号 0–15，默认 0；物品固定为 15；地物不接受此项 |
| `hero_level` | 单位英雄等级，至少 1，默认 1 |
| `life_percent` | 单位或地物的生命百分比 0–100；单位另可用 -1 表示默认值 |
| `mana` | 沿现有字段接口使用整数值，-1 表示默认值；仅限单位 |
| `item_sets` | 单位或可破坏物的内联掉落组，物品 ID 必须存在 |

物体类型和自定义父链、地形边界、玩家以及字段范围采用与世界页摆放相同的校验。
类型来源缺失、父链损坏或地形不可读时会拒绝，不会猜测。独立服务从宿主配置的
`FORGE_MCP_WAR3_ROOT` 读取标准目录；工具参数不能指定另一个游戏目录。

每个掉落组为 `{"items":[{"item_id":"I001","chance_percent":100}]}`。
最多 32 组、每组 1–32 项、每个实例合计最多 128 项；每组概率合计不超过 100。
暂不接受 W3I 随机掉落表编号。

本轮没有实现 `mana_percent`，传入该参数会明确拒绝。放置高度写入原生记录，实际游戏
初始化是否沿用该高度还需要对应地图的初始化脚本与原版游戏确认。

请求还必须带 `project_identity`、`expected_revision` 和当前成员的
`expected_member_sha256`。成功后的 `new_ids` 包含 `kind`、`source_index`、`row_key`、
`creation_id` 和 `member_sha256`；按请求顺序返回。行定位绑定当前快照，后续编辑后应重新
查询，不能只凭旧行号继续操作。

## 删除、移动与旋转

`entities_delete` 的 `sources` 每批接受 1–32 组 `source_index` 与 `row_key`，并核对同一
成员 SHA。重复来源、过期行或不支持的记录会拒绝整批。`changes.items` 中删除项的
`after` 为 `null`，创建项的 `before` 为 `null`；查询格式的 `before.rows` 或 `after.rows`
在对应侧没有记录时为空数组。

普通创建和删除不支持玩家开始位置 `sloc` 或特殊地物尾部。开始位置需要与玩家设置
同步，不能用普通单位命令代替。

移动、旋转、缩放一个已有实例，或者换一种变化，使用 `entities_transform`。`source` 必填，另给下面至少一项，
没给的保持原值：

- `position`：`x`、`y` 为游戏世界坐标，须在地图内；再给 `z`（绝对高度）或
  `height_offset`（相对新位置当前地面）之一。玩家开始位置不能这样移动。
- `facing_radians`：绝对朝向，`[0, 2π)` 弧度。
- `scale`：三轴缩放 `{x, y, z}`，每轴大于 0 且不超过 1000，只用于装饰物和可破坏物；
  单位外观大小来自物编。
- `variation`：第几种变化，从 0 数起，只用于装饰物和可破坏物。

只改朝向也可以用 `entities_rotate`。复制使用 `entities_copy` 的世界 XYZ 偏移。普通单位
也可以用 `entities_set_fields` 的 `x/y/z` 字段改绝对坐标；注意那里的 `facing` 使用度。

独立 MCP 事务里，同一实例可以连续调用 `entities_transform`，后一次没给的分量沿用前一次。
用 MCP 摆放或移动的装饰物，保存后进游戏的核对尚未完成。

## 预览、撤销与错误

上述四个放置工具都接受 `dry_run: true`。预览给出候选记录和变化，不提交界面草稿，
不申请事务、不消耗命令编号、不改变修订或撤销重做。创建和复制预览的身份放在
`candidate_ids`，`new_ids` 为空；候选身份不代表已经创建实例。

预览只反映当时已提交到工程的内容，不包含编辑控件里尚未提交的草稿，也不预留后续
写入权限。实际应用仍会重新核对修订、来源、事务组合和完整回执预算。

内置助手可连续操作当前行，使用编辑器原有撤销重做。独立 MCP 的一个原来源事务暂时
只允许一批同类创建、删除或复制，或者反复修改同一原行的朝向；不能混入其它放置配方
或任意字段变化。批量中任意一项失败时，不发布前面的合法项目。

常见错误包括：

- `ENTITY_REVISION_CONFLICT` 或 `LIVE_EDITOR_REVISION_CONFLICT`：工程已经变化，重新查询。
- `MAP_PLACEMENT_MEMBER_STALE`、`MAP_PLACEMENT_ROW_STALE`：成员或行身份过期，重新取得定位。
- `MAP_PLACEMENT_NUMBERS_REPEATED`：这张地图里有几件摆放共用一个编号。请作者在世界页选中任意一件，点检查面板里的“换成新编号”，再重新查询；几个人一起编辑时要先离开房间，换好并保存。
- `ENTITY_CREATE_HOST_UNAVAILABLE`：创建所需的物编或地形宿主未接通。
- `PLACEMENT_OWNER_INVALID`、`PLACEMENT_DROPS_INVALID`：玩家或掉落字段不适用于该类型，或数值无效。
- `MCP_PLACEMENT_COMBINATION_UNSUPPORTED`：独立事务中已有不兼容的操作，应结束当前事务后重新打开候选。
- `ENTITY_RESPONSE_BUDGET`：完整回执超出预算，未发布；缩小批次后重试。

本程序写出和重开原生记录，与原版编辑器打开、地图初始化脚本生成、实际进游戏是不同
的验证步骤。涉及运行时效果时仍应另行确认。

## 导入摆放清单

世界页场景目录“新建”菜单中的“导入摆放清单…”读取一份 `sonne-placements/v1` 清单，一次完成三件事：
导入外部制作的模型文件，新建对应的自定义装饰物或单位类型，摆放全部实例。对话框先按当前地图给出
文件数量与大小、覆盖已有文件数量、装饰物与单位数量和每个新类型的 ID，确认后才修改地图。

清单为 JSON，未知字段一律拒绝：

| 字段 | 含义 |
|---|---|
| `format` | 固定为 `sonne-placements/v1` |
| `files` | 可选。`source` 为清单目录内的相对路径；`archivePath` 为地图内路径，须以 `Sonne\` 开头，不区分大小写不得重复。单个文件不超过 64MiB，合计不超过 1GiB |
| `types` | `key` 唯一；`kind` 为 `doodad` 或 `unit`；`model` 为模型路径，`Sonne\` 下的模型须列在 `files` 中；可选 `name`；`base` 为父类型，单位必填，装饰物缺省时使用无占地、无声音、无阴影的原版装饰物 `LOsp`；`followGround` 仅用于装饰物 |
| `instances` | `type` 为类型的 `key`；`x`、`y`、`z` 为世界坐标；`facing` 为角度（度）；`scale` 为三轴缩放，每轴大于 0 且不超过 1000；可选 `variation`（0–1023） |

新类型的 ID 和原版编辑器一样编：装饰物以 `D` 开头，单位沿用父类型的首字母；顺延分配，避开原版和地图已有的 ID，并写入模型字段。单位归中立被动。
装饰物默认保持清单中的绝对高度（存储标志 0x04）；`followGround` 为 `true` 时贴地。使用默认父类型的
装饰物只有一种变化，`variation` 须为 0。任何实例落在地图范围外时整份拒绝，并列出前 32 个位置。

导入按编辑器分开记录撤销：导入的文件在资源导入里作为一步；新建的装饰物类型和单位类型分别记在
对应物编分类里；全部摆放在世界页作为一步。在世界页撤销只撤回这次的摆放，不会撤回物编类型或导入的
文件，反之亦然。任何一步失败时整份不导入，已完成的步骤撤回并从撤销记录中移除。编辑器内导入的文件
合计不超过 256MiB，更大的清单使用命令行。

命令行在 `map-edit-save` 后追加 `--placements 清单.json`，W3E 的 SHA 参数传 `-`。摆放清单须单独保存，
不能与其它修改组合。回执中的 `placement_import_files`、`placement_import_replaced_files`、
`placement_import_doodads`、`placement_import_fixed_height_doodads`、`placement_import_units` 和
`placement_import_type_count` 给出数量；`placement_import_type_N` 依次为类型的 key、种类、新 ID、父类型和实例数。

### 模型写明范围检查

魔兽 1.27a 只在装饰物模型文件里写明的范围（MDX 的 MODL、每个动作的 SEQS、每个几何体的 GEOS 范围，
不是按顶点算出的范围）与镜头目标附近的区域相交时才绘制它。镜头目标在观察点前方几百单位，游戏里验证过的
可靠做法是 MODL 与每条 SEQS 范围都包住观察点 ±512 的立方体。导入时对清单里自带的每个装饰物模型，按每个
摆放的位置、朝向和三轴缩放（与游戏相同：先绕 Z 旋转，再沿世界轴缩放）逐个摆放检查（地图外按全部写明范围
的并集换算到世界坐标判断）：

| 问题 | 诊断码 | 含义 |
|---|---|---|
| 地图外 | `PLACEMENT_IMPORT_BOUNDS_OFF_MAP` | 换算后的范围在 x/y 上整个落在地图地形范围之外，游戏里永远不画 |
| 未包住观察点 | `PLACEMENT_IMPORT_BOUNDS_FAR` | 给了观察点 P 时，以 P 为中心、半边长为余量（默认 512）的立方体没有完整落在 MODL 与每条 SEQS 范围里（按摆放的朝向与缩放）；括号内为 P 在范围里的深度，负值是在范围外的距离 |
| 未检查 | `PLACEMENT_IMPORT_BOUNDS_UNCHECKED` | 清单里的模型读不出写明范围（不是经典 MDX 800、字段顺序不符或数值无效），写明原因 |

每个类型分“地图外”和“未包住观察点”各给一条提醒，列出实例序号（两项都有的实例两条里都列）。只检查清单
`files` 里的装饰物模型：游戏自带模型、单位（高度和缩放由游戏决定）不检查，计入未检查数量。贴地装饰物按
地面高度检查。检查只提醒，不拦截导入。

可选“加宽模型范围”需要观察点：对有问题的模型，取它全部摆放处的 P±余量（各自按轴心、朝向和缩放换到模型
局部坐标）的并集，把文件里每条写明范围都扩到包含这个并集，半径取新盒对角线的一半；已经包含的范围不改。
只改导入副本里这些 28 字节字段，文件长度和其余字节不变，作者的源文件不动；改过的模型给出
`PLACEMENT_IMPORT_BOUNDS_WIDENED`。要加宽的模型不能安全改写时整份不导入（`PLACEMENT_IMPORT_BOUNDS_WIDEN`）。
观察点须在地图范围内，余量大于 0 且不超过 1000000，否则整份拒绝（`PLACEMENT_IMPORT_BOUNDS_OPTIONS`）。

编辑器导入对话框里勾选“观察点”后填写 X/Y/Z 与余量，可再勾选“加宽模型范围”；报告随之重新计算。命令行在
`--placements` 之外追加 `--placements-standpoint X Y Z`、`--placements-margin 余量`、`--placements-widen-bounds`。
回执另给：

- `placement_import_type_N_bounds`：是否检查、地图外、未包住观察点、两者都有的实例数（仅装饰物类型）；
- `placement_import_bounds_standpoint`、`_margin`、`_widen`、`_checked_instances`、`_unchecked_instances`、`_off_map`、
  `_far`、`_both`、`_widened_models`（三类问题互斥计数）；
- `placement_import_bounds_finding_N`：实例序号、类型 key、`off_map`/`far`/`both`、观察点在范围里的深度（小于余量即为 far，负值在范围外）；
- `placement_import_bounds_model_N`：包内路径、是否检查、摆放数、地图外数、未包住观察点数、加宽改写的范围条数。

装饰物有变化的保存会重建通行数据，此时整张地图已有的全部自定义装饰物类型与摆放、游戏自带的装饰物与
可破坏物表都计入同一份单次保存的解析预算（至多 64MiB）。这份预算按整张地图的累计量计算，分几次导入不能
绕过。在 192×128 的测试地图上实测，大约能容纳 1500 个自定义装饰物类型（摆放约 1600 个），或 50 个类型配
约 1 万个摆放；地图更大或摆放更多时上限更低。超出时报错写明是哪一项、需要多少、还剩多少。
