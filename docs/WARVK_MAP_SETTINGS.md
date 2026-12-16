# WarVK 地图设置

“地图设置 → WarVK”保存给 WarVK 渲染器用的地图级设置：镜头限制、执行时机、天空模型、太阳方向与颜色、昼夜光照开关、云海、远景装饰物和点光。设置存在地图内的编辑器成员 `audastra\warvk.ini`（`schema=1`），游戏本身不读它；每次重新生成脚本时，编辑器按设置写出一段受管的 JASS 初始化代码。物体编辑器中装饰物的“远景”勾选改的是同一份设置。

每次修改是地图设置撤销栈上的一条记录。有未保存的设置改动时，保存必须真正重建脚本；没有可用的脚本工具链就拒绝保存，不会悄悄保留旧脚本。Lua 地图暂不支持写出这些设置，保存时报 `WARVK_LUA_UNSUPPORTED`。

## 设置项

| 键 | 界面 | 取值 | 写出的指令 |
|---|---|---|---|
| `timing` | 执行时机 | `timer`（默认，地图初始化触发器之后的 0 秒计时器）或 `main`（main 开头） | 决定受管函数何时运行 |
| `camera.limits` | 镜头限制 | `远距上限,近裁剪`；远距 10000–400000，近裁剪 1–100 | `camera.setLimits;r:远距;r:近裁剪` |
| `doodad.far` | 远景装饰物 | 逗号分隔的四字符物编 ID，排序去重，最多 16 个 | `doodad.setFarTypes;s:ID,ID,…` |
| `sky.model` | 天空模型 | `.mdx` / `.mdl` 相对路径，反斜杠分隔，最多 259 字节 | 指令之后 `call SetSkyModel( "路径" )` |
| `lighting.celestialMotion` | 天体运行 | `0` 或 `1` | `lightingCycle.setCelestialMotionEnabled;b:0/1` |
| `lighting.timeColorGrading` | 按时间调色 | `0` 或 `1` | `lightingCycle.setTimeColorGradingEnabled;b:0/1` |
| `sun.direction` | 太阳方向 | `方位角,仰角`（度）；方位角 0–360（不含 360），仰角 -90–90 | `sun.setDirection;r:x;r:y;r:z` |
| `sun.color` | 太阳颜色、太阳强度 | `红,绿,蓝,强度`；颜色各 0–1，强度 0–10 | `sun.setColorIntensity;r:红;r:绿;r:蓝;r:强度` |
| `cloud.sea` | 云海、云海顶高、云海覆盖度 | `顶高,覆盖度`；顶高为世界 z（绝对值不超过 1000000），覆盖度 0–1 | `localFog.createBox;r:cx;r:cy;r:cz;r:sx;r:sy;r:sz;r:覆盖度;r:0.15` |
| `light.pointShadow` | 点光阴影设置、阴影图分辨率、阴影偏移 | `分辨率,偏移`；分辨率 128、256、512、1024 或 2048，偏移 0–10 | 第一盏点光建成后 `pointLight.setShadowConfig;d:灯;i:分辨率;r:偏移`（全图一次）；不写时游戏用 1024、0.05 |
| `light.point.<编号>` | 点光表的一行 | `x,y,z,半径,红,绿,蓝,强度`，投影的灯末尾再加 `,1`；编号为非零十进制整数（不带前导 0），坐标绝对值不超过 1000000，半径 1–100000，颜色各 0–1，强度 0–100；最多 16 盏 | `pointLight.create;r:x;r:y;r:z;r:半径;r:红;r:绿;r:蓝;r:强度`；投影的灯之后 `pointLight.setShadowEnabled;d:灯;b:1` |

每条指令前面都带 `warvk:v1;`。省略的键不写指令，WarVK 保持自己的默认值（两个光照开关例外，见下）。越界、格式错误、未知键或重复键都整份拒绝，不截断、不改成边界值。天空模型路径按 MPQ 路径上限计算，含结尾 0 共 260 字节。

## 太阳与昼夜开关

太阳方位角与单位朝向是同一约定：0° 为东，90° 为北。写出的是光线方向，也就是从太阳射向地面的向量 (-cos仰角·cos方位, -cos仰角·sin方位, -sin仰角)，东为 +X，北为 +Y，保留 6 位小数。例如东方地平线上 6° 的太阳写成 `r:-0.994522;r:0;r:-0.104528`。

WarVK 的日夜循环会每帧覆盖地图给的太阳：天体运行开着时覆盖方向，按时间调色开着时覆盖颜色。两者在 WarVK 里默认都开，所以：

- 设了太阳方向而天体运行为“不设置”时，保存按关写出；设了太阳颜色而按时间调色为“不设置”时，同样按关写出。界面上对应开关直接显示“关”，“不设置”项不可选。设置文件里仍记为不设置，取消太阳方向或颜色后恢复原样。
- 明确选了“开”时照写，并给出提醒：`WARVK_SUN_DIRECTION_OVERRIDDEN`（方向被覆盖）或 `WARVK_SUN_COLOR_OVERRIDDEN`（颜色被覆盖）。提醒显示在页面下方、保存诊断和 `map_warvk_get` 的 `warnings` 里，不阻止保存。保存时由 WarVK 插件报出，问题列表的来源写作 `plugin:warvk/…`，`editor_save_map` 回执的 `warnings` 里带 `"plugin": "warvk"`。
- 按时间调色的开关会同时开关整个昼夜系统：选“开”等于打开日夜系统，选“关”（含设了太阳颜色时自动写出的关）等于关闭它。

## 云海

玩家打开物理天空和云层、而且地图没有打开体积光时，WarVK 把地图里最大的扁平局部雾盒画成云海：盒顶就是云海顶，雾盒密度就是覆盖度。玩家没开云层时这个雾盒不显示，也没有别的作用；不认识它的旧版 WarVK 只会忽略。编辑器不写 `volumetric.setEnabled`：体积光一打开，雾盒就归体积光，不再是云海，而是覆盖整图、密度等于覆盖度的体积雾。地图自己的自定义脚本或触发器里出现 `volumetric.setEnabled` 字面文本时，保存给出提醒 `WARVK_CLOUD_SEA_VOLUMETRIC`；拼接出来的指令串和导入的脚本库检查不到，需要作者自己留意。

雾盒在保存时按待写出的地形（完整 `war3map.w3e`）计算，不旋转：

- 中心 cx、cy 为地图中心；水平全尺寸 sx、sy 为地图宽、高的 1.5 倍，至少 4096，最多 200000。
- 盒底为地图最低地面再往下 100；sz = 顶高 − 盒底，cz = (顶高 + 盒底) / 2。
- 顶高不高于盒底（`WARVK_CLOUD_SEA_BELOW_GROUND`）、盒高超过 sx、sy 中较小者（`WARVK_CLOUD_SEA_TOO_TALL`）、中心超出 WarVK 坐标范围（`WARVK_CLOUD_SEA_RANGE`）或读不到地形（`WARVK_CLOUD_SEA_TERRAIN`）时拒绝保存并说明，不改成边界值。页面下方按当前地形提前显示这些问题，顶高的提示里给出盒底和顶高上限。
- 数值保留 3 位小数，羽化固定 0.15。

## 写出的脚本

受管函数 `AudastraWarVKInit` 先用 `GetLocalizedHotkey("warvk:v1;system.protocolVersion")` 读取协议版本，存入 `AudastraWarVKProtocol`；WarVK 接管时它非零，未接管时为 0。随后逐条 `call Preloader( "…" )`：镜头限制、远景类型、两个光照开关（实际写出值）、太阳方向、太阳颜色。设了云海时接着写 `set AudastraWarVKCloudSea = GetLocalizedHotkey( "warvk:v1;localFog.createBox;…" )`，保存雾盒 id（未接管时为 0）。然后按编号顺序逐盏 `call GetLocalizedHotkey( "warvk:v1;pointLight.create;…" )` 建点光；点光的 id 不存进变量，触发器操作不到这些点光。每条指令、云海和每盏点光之后都用 `warvk:v1;system.lastErrorCode` 把结果码存入 `AudastraWarVKErrors[序号]`，序号按实际写出的顺序从 0 编起，0 表示被接受。最后调用 `SetSkyModel`。默认时机下函数由计时器调用，结束时销毁计时器。

### 脚本段缓存

只要地图里有 `audastra\warvk.ini`，编辑器每次生成脚本时就把这一段的原文另存一份，放在地图成员 `audastra\warvk\script-sections.json` 里。存的内容有两样：WarVK 段在各个插入位置写出的原始文本，以及它依赖的输入的哈希（`warvk.ini`，设了云海时还有地形地面）。`warvk.ini` 里没有任何指令时也照样写，只是段的文本为空。地图里没有 `warvk.ini` 了，这份缓存就一起删掉。只在 WarVK 设置里关掉 WarVK（插件停用）时，生成和缓存都照常进行。联动测试的副本不写这份缓存。

用不带 WarVK 的编辑器保存时，编辑器按缓存把 WarVK 段原样插回脚本，生成的脚本和带 WarVK 时逐字节相同：
- 只有地形地面变了：照样插回，同时给出提醒 `PLUGIN_SCRIPT_CACHE_INPUT_CHANGED`，说明云海范围可能已经过时。
- `warvk.ini` 和缓存里记的不一致，或者缓存本身损坏：拒绝保存。
- 地图里根本没有这份缓存（比如在加入缓存之前保存过的图），而这次改动需要重建脚本：拒绝保存，错误码 `PLUGIN_SCRIPT_SECTION_UNAVAILABLE`。处理方法是装上 WarVK，或者先在带 WarVK 的编辑器里保存一次。改动不影响脚本、编辑器沿用原脚本时，这种情况照常允许保存。

## 点光

“点光”表一行一盏：X、Y、离地高度、半径、颜色、强度、投影，数值格直接改，颜色格双击选色，投影格勾选（游戏里同时只有 1 盏灯有阴影：勾选的灯按 强度 × 颜色峰值 × 半径² / (1 + 到镜头距离²) 排第一的那盏）。文件里存的 z 是世界绝对高度；表里显示和改的是离该点地面的高度，改 X、Y 时保持离地高度、按新位置的地面重算 z。“显示原始字段”时这一列显示并直接改 z；点不在地形内时这一格是绝对高度，用斜体显示。添加的点光放在地图中心、离地 300。半径默认 600，颜色默认白，强度默认 1。每次添加、修改或删除是一条撤销记录。

世界页的“点光”面板是同一张表，改的是同一份设置、记在同一条撤销记录上。“在视口添加”后单击地面，在单击处离地 300 建一盏；“移到单击处”把选中的一盏移过去，保持离地高度；Esc 或右键取消。视口按每盏灯的颜色画标记：灯处的小十字、灯高度上表示半径的淡色水平圈、到地面的竖线，以及地面上实际照到的范围圈。点光按三维距离衰减，离地 h、半径 R 时地面圈半径为 √(R² − h²)；h 不小于 R 时照不到地面，不画地面圈。标记只取灯色的色相，暗灯和强度为 0 的灯也看得见；选中的用选中色，关掉面板时不画。焦点在点光面板里时，世界页的撤销作用于点光。视口不预览光照效果。

## 测试时联动

“设置 → 地图测试”里的“测试时 WarVK 联动”（默认关）只用于自己按的测试，AI 助手在后台跑的测试不联动。勾上后，编辑器经命名管道连上测试游戏里的 WarVK：握手和游戏里重进地图时整份发送上面的设置和点光，之后只发改动；世界视口的镜头换成魔兽镜头字段一并发出，视角换算成游戏里看到的水平范围与视口相同（游戏把画面拉伸到世界区，游戏窗口为 4:3、世界区为 16:9 时物体比例也一致）。状态栏显示等待、已连接或已断开；命令被拒、镜头被游戏夹住，或视口换了镜头却 2 秒内都没有画完的帧、镜头没能发出时，记入问题列表。编辑器发了太阳方向或太阳颜色，而游戏回报天体运行或按时间调色开着（地图脚本或游戏里的设置又打开了），问题列表各记一次：游戏会每帧覆盖发去的太阳方向或颜色。联动要游戏一侧的 WarVK 支持；整局没连上时问题列表会说明。

真的联动的那一局，测试副本不建点光，改由联动按编辑器编号建，避免同一盏点光建两遍；设置指令和云海照写。这一局没连上时，问题列表会说明地图里的点光这一局没有建。正常保存和不联动的测试照常写完整初始化。

## 设置的描述文件

这一页由 WarVK 插件包里的 `map-settings.json`（插件清单 `contributes.mapSettings`）描述：字段、取值范围、写出顺序、页面标题和提醒都以它为准，编辑器按它画页面、校验和读写 `audastra\warvk.ini`。上表与描述文件由测试核对（plugins-map-settings）：描述里每个字段都要在上表出现。

## AI 助手与 MCP

- 通用的 `map_plugin_settings_get` / `map_plugin_settings_set`（`plugin: "warvk"`）按描述文件读写同一份设置，键与上表相同；下面的 `map_warvk_*` 是沿用的旧接口。

- `map_warvk_get` 返回全部设置、两个光照开关的实际写出值（`effective_celestial_motion`、`effective_time_color_grading`）、保存时写出的指令列表、协议与结果码查询串、提醒（`warnings`），以及天空模型是否已在地图里（`sky_model_in_map`）。有已载入的地形时还返回地面范围（`map_ground`）和云海盒（`cloud_sea_box`，含查询串）；云海盒算不出时原因列在 `warnings` 里。
- `map_warvk_set` 只改请求里给出的项：
  - `camera_limits`、`sun_direction`、`sun_color`、`cloud_sea` 都是带 `enabled` 的对象，`enabled:false` 表示取消。`cloud_sea` 取 `top`（世界 z）与 `cover`（0–1）。
  - `far_doodad_types` 整表替换。
  - `point_lights` 整表替换点光：每项必须有 `x`、`y`、`z`，其余取默认；给了 `id`（十进制字符串）的保留编号，没给的分配比现有编号都大的新编号。`map_warvk_get` 的 `point_lights` 每项另带新建指令文本 `create_command`。
  - `sky_model` 传空串表示取消，正斜杠按反斜杠写。
  - `celestial_motion`、`time_color_grading` 取 `default`、`on` 或 `off`，`default` 表示不设置。
  - 一次调用记一条撤销。
- `map_warvk_far_doodad_set` 标记或取消单个装饰物类型；已有 16 个时，标记第 17 个会被拒绝。
- `map_test_result` 的 `warvk_live_link` 给出联动状态、副本没建的点光数（`omitted_objects`）、编辑器交给客户端发出的最后一个视口镜头（`sent_camera`）和游戏回传的实际镜头（`game_camera`，含 view/projection 矩阵）。
- `map_test_prepare_warvk_link` 只准备、不启动：用当前编辑内容生成联动测试副本（JASS 地图），编辑器开始等游戏连接，10 分钟内没连上就放弃。返回副本路径与 SHA-256、交给游戏的三个环境变量（`WARVK_LIVELINK`、`WARVK_LIVELINK_PEER`、`WARVK_LIVELINK_PIPE`）、副本没建的点光数，以及 `needs_launcher`：这张图正常测试时是否要由编辑器的启动器装入自带 Lua、扩展运行库、外部依赖或旧平台插件（清单在 `launcher_needs`）。游戏由调用方带着这三个变量在别处启动；副本在联动结束或下一次测试开始时清理。
