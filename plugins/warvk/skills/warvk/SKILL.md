---
name: warvk
description: 用 Audastra 的 WarVK 工具读取和修改地图的 WarVK 光影设置（太阳与昼夜开关、云海、点光、远景装饰物、天空模型、表面材质），理解保存时写出的受管脚本和脚本段缓存，并准备联动测试。只在装了 WarVK 插件的编辑器里可用；参数以实际 tools/list 的 schema 为准。
---

# WarVK 地图光影

WarVK 是魔兽争霸 III 1.27a 的光影渲染器。地图里的 WarVK 设置由编辑器保存成 `audastra\warvk.ini`，游戏本身不读它；每次重建脚本时，编辑器按设置写出受管函数 `AudastraWarVKInit`，游戏里的 WarVK 在运行时读这些指令。没有 WarVK 的玩家看到的是原版画面，这些指令对他们无效但无害。

工具改的是编辑器里的设置，不是游戏画面。光影看起来怎样，只有在装了 WarVK 的游戏里才能确认；不要凭设置值断言画面效果。

## 先确认插件在

1. `tools/list` 里有 `map_warvk_get` 才说明 WarVK 已安装并启用。没有时用 `editor_plugins_list` 看 warvk 的状态和原因，告诉用户；Agent 不能替用户启用插件。
2. 不要用归档成员、导入或资源工具直接改 `audastra\warvk.ini`、`WarVK\materials.ini` 或 `audastra\warvk\script-sections.json`。前两个只经 WarVK 工具改；最后一个由编辑器维护，手工改动会让不带 WarVK 的编辑器拒绝保存这张图。

## 读设置：`map_warvk_get`

返回全部设置；两个光照开关的实际写出值（`effective_celestial_motion`、`effective_time_color_grading`）；保存时会写出的指令列表；提醒 `warnings`；天空模型是否在地图里（`sky_model_in_map`）；有地形时还有地面范围 `map_ground` 和云海盒 `cloud_sea_box`。改之前先读，改之后再读一次核对。

## 改设置：`map_warvk_set`

- 只改请求里给出的项，一次调用记一条撤销。
- `camera_limits`、`sun_direction`、`sun_color`、`cloud_sea` 是带 `enabled` 的对象，`enabled:false` 表示取消该项。
- `far_doodad_types` 和 `point_lights` 都是整表替换：先读出现有的表，改完整张表再写回，否则会删掉没列出的项。
- `point_lights` 每项必须有 `x`、`y`、`z`；带 `id`（十进制字符串）的保留编号，不带的分配新编号。
- `celestial_motion`、`time_color_grading` 取 `default`、`on`、`off`；`default` 表示不设置。
- `sky_model` 传空串表示取消；正斜杠会按反斜杠写。
- 单独标记或取消一个远景装饰物类型用 `map_warvk_far_doodad_set`，最多 16 个类型。
- 越界、格式错误、未知键都会整份拒绝，不会截断或改成边界值。被拒时读错误信息改正后重试，不要反复试探边界。

常用取值范围（以工具 schema 为准）：

| 项 | 取值 |
|---|---|
| 镜头限制 | 远距上限 10000–400000，近裁剪 1–100 |
| 太阳方向 | 方位角 0–360（不含 360），仰角 -90–90；0° 为东，90° 为北，和单位朝向同一约定 |
| 太阳颜色 | 红绿蓝各 0–1，强度 0–10 |
| 云海 | `top` 为世界 z 顶高，`cover` 覆盖度 0–1 |
| 点光 | 最多 16 盏；坐标绝对值 ≤ 1000000；半径 1–100000；颜色 0–1；强度 0–100 |
| 天空模型 | `.mdx`/`.mdl` 相对路径，最多 259 字节 |

## 太阳和昼夜开关

WarVK 的日夜循环默认开着，会每帧覆盖地图给的太阳：天体运行覆盖方向，按时间调色覆盖颜色。

- 设了太阳方向、天体运行为 `default` 时，保存按“关”写出；太阳颜色和按时间调色同理。
- 明确设成 `on` 时照写，并给出提醒 `WARVK_SUN_DIRECTION_OVERRIDDEN` 或 `WARVK_SUN_COLOR_OVERRIDDEN`：设的方向或颜色在游戏里看不出来。
- 按时间调色的开关同时开关整个昼夜系统。想要固定的日出或黄昏光，设太阳方向和颜色，开关留 `default` 或 `off`。

## 云海

云海是一个按地形算出的扁平雾盒，只在玩家打开物理天空和云层、且地图没开体积光时显示成云海。雾盒在保存时按地形计算：中心在地图中心，水平尺寸为地图的 1.5 倍，盒底在最低地面下 100。顶高不高于盒底、盒子太高、超出范围或读不到地形时拒绝保存，`map_warvk_get` 的 `warnings` 会提前说明。地图脚本里出现 `volumetric.setEnabled` 时有提醒 `WARVK_CLOUD_SEA_VOLUMETRIC`：体积光一开，雾盒就不再是云海。

## 点光

- 文件里存的 `z` 是世界绝对高度，不是离地高度。按地面放灯时先查该点地面高度再加离地高度。
- 点光按三维距离衰减：离地 h、半径 R 时，地面被照到的圈半径为 √(R² − h²)；h ≥ R 时照不到地面。
- 点光由脚本在开局时建出，触发器操作不到它们。
- 编辑器视口只画点光标记，不预览光照效果。

## 表面材质

`WarVK\materials.ini` 给装饰物和可破坏物类型配法线、ORM 贴图和细节层。用 `world_surface_material_list`、`_get`、`_set`、`_remove` 管理类型条目，`world_surface_material_detail_list`、`_detail_set`、`_detail_remove` 管理细节集；保存前用 `world_surface_material_validate` 检查。一次最多导入 5 张图片；贴图尺寸和格式以返回的 `game_readable`、诊断为准。

## 保存

- 设置改动进撤销栈，保存走 `editor_save_map`。有 WarVK 设置改动时保存一定会重建脚本；没有可用的脚本工具链就拒绝保存。
- Lua 地图暂不支持写出 WarVK 设置，保存报 `WARVK_LUA_UNSUPPORTED`。
- 保存提示来自 WarVK 时，来源写作 `plugin:warvk/…`，回执里带 `"plugin": "warvk"`。
- 编辑器会顺带写 `audastra\warvk\script-sections.json`（脚本段缓存）。不带 WarVK 的编辑器靠它保存这张图：
  - `PLUGIN_SCRIPT_CACHE_INPUT_CHANGED`：地形变了，插回的云海范围可能过时；在带 WarVK 的编辑器里再存一次即可。
  - `PLUGIN_SCRIPT_CACHE_MEMBER_CHANGED`：`warvk.ini` 在别处被改过，拒绝保存。
  - `PLUGIN_SCRIPT_SECTION_UNAVAILABLE`：图里没有缓存又要重建脚本。用带 WarVK 的编辑器打开保存一次。

## 联动测试

- 用户自己按的测试可以开“测试时 WarVK 联动”（设置 → 地图测试，默认关）；Agent 在后台跑的测试不联动。
- `map_test_prepare_warvk_link` 只准备、不启动：生成联动测试副本，返回副本路径与 SHA-256、交给游戏的三个环境变量（`WARVK_LIVELINK`、`WARVK_LIVELINK_PEER`、`WARVK_LIVELINK_PIPE`）和 `needs_launcher`。游戏由调用方带着这些变量启动；10 分钟内没连上就放弃。
- `map_test_result` 的 `warvk_live_link` 给出联动状态、副本没建的点光数、发出的镜头和游戏回传的镜头。
- 独立 `war3-map-mcp` 的 `install_generated_warvk_module` 只接受编辑器固定清单里那一版 WarVK 生成物（逐文件核对 SHA-256），不能拿来装别的文件。

## 游戏限制（1.27a）

- 单个几何体超过 16,384 个顶点或 49,152 个索引，原版不画。WarVK 默认放宽了这个限制，但地图若要给没装 WarVK 的玩家玩，模型仍应控制在 16,000 顶点、48,000 索引以内。
- 地图相对路径超过 53 字节时游戏打不开这张图，表现得像声音设备出错。测试副本和地图文件名都要短。

## 报告时

说明改了哪些项、`map_warvk_get` 读回的结果、保存回执里的提醒；没有在游戏里看过的，明确说“未在游戏里验证画面”。
