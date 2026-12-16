# world.lighting 契约期望值

`world.lighting`（视口光照提供者）要逐位复现的值。两份文件都由 WarVK 自己的游戏端代码生成，编辑器的光照预览和任何
`world.lighting` 提供者都拿它们核对。编辑器一侧的测试是 `tests/WorldLightingContractTests.cpp`（CTest 名
`plugins-contract-world-lighting`）。

| 文件 | 批次 | 内容 |
|---|---|---|
| `world-lighting-v1.json` | 1 | `sunCycle`：太阳周期在各时刻的结果；`frameLight`：一帧的光（太阳、写回后的设置、固定管线的光 0 和环境光）；`groundProbe`：取阴影地面高度的 15 个像素（8 种视口大小）；`groundMedian`：命中高度的中位数 |
| `world-lighting-commands-v1.json` | 2 | `warvk:v1` 光照命令序列：每条命令接受还是拒绝（错误名）、返回值，以及跑完后的光照状态 |

## 怎么比

- 浮点按 float32 逐位比较。文件里写成 `%.9g`，读回 float 就是原值；非有限值写成 `"nan"`、`"inf"`、`"-inf"`，NaN 只要求两边都是 NaN。
- `ambientColor` 是 `0xAARRGGBB` 文字，按整数比。
- `time01` 已经按编辑器的写法算好（24:00 当 00:00，再除以 24），直接用。
- `groundMedian.samples` 里的 `null` 是没打到地形的视线，不进中位数；`median` 为 `null` 表示有效的少于 5 条。
- 第 2 批不要求错误码一一对应，只要求接受/拒绝和最后状态相同。载体（Hotkey/Preloader）由命令名决定，编辑器不区分。

## 方向和单位

- 世界坐标，Z 向上，单位是游戏单位。颜色是线性浮点，不夹紧。
- `world.sunDirection` 等于 D3DLIGHT9::Direction，从光源指向场景，白天 z < 0；`AudastraSceneLightV1.towardLight` 指向光源，方向相反。
- `sunMode`：0 用游戏自己的光 0（编辑器里是地图的昼夜光）；1 太阳关了，只剩环境光；2 光 0 换成太阳。
- 视线穿过的像素：`ix = int(X + fx·W)` 夹在视口里，`ndc = (ix + 0.5 − X) / W · 2 − 1`，y 向上；fx 取 0.30–0.70 五个，fy 自上而下取 0.40、0.50、0.60。

## 线格式里容易对错的

- 实数收 `1000`、`1e3`、`1E3`；不收 `.5`、`2000.`、`+3000`、`007000`、十六进制、`nan`、`inf`、前后空白；`1e39` 超出 float 范围，拒绝。
- 整数不收 `+2`、`02`、`-0`、`2.0`、`0x2`；对象 id 必须是正的 int32。布尔只认 `0` 和 `1`。
- 整条命令最长 512 字节，只许可见 ASCII，不许空段（包括结尾多一个分号），参数最多 16 个。
- 点光：半径存成 `max(1, 半径)`；最多 16 盏；删掉的 id 不复用。点光阴影设置要有一盏活着的灯才能写，边长是 128–2048 之间的 2 的幂，偏移在 0–10 之间，写的是全局设置。

`generator` 字段记着生成它的 WarVK 文件和提交。期望值更新时整份替换，不手改。
