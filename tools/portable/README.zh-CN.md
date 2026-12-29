# Audastra（Windows x64）

Audastra 是一个新写的魔兽争霸 III 地图编辑器，面向经典版和 YDWE 地图。

## 第一次使用

1. 解压到任意文件夹，双击里面的 `Audastra.exe`。不要单独移动它，也不要删 `bin` 里的文件。
2. 在“设置”里选好《魔兽争霸 III》的安装目录（里面有 `war3.mpq` 和 `war3x.mpq`）。地图用到 YDWE 或 KKWE 的函数时，再选它们的安装目录（里面有 `ui` 和 `compiler`）；只用游戏自带函数的地图不需要。
3. 先用地图副本试。点“保存”会写回当前打开的地图；写之前自动备份，每张地图留最近 10 份，放在编辑器目录的 `Map/backups`。
4. 存好的地图请自己进游戏再看一遍。

包里没有游戏、地图和 YDWE 的文件，需要你本机已有。

## 去哪里看

- 怎么用：在编辑器里按 F1。
- 这一版改了什么、还有哪些做不到：[RELEASE_NOTES.zh-CN.md](RELEASE_NOTES.zh-CN.md)。
- 功能一览和许可证：[README.md](README.md)。
- 测试地图：[docs/MAP_TEST.zh-CN.md](docs/MAP_TEST.zh-CN.md)。
- AI 助手：[docs/AI_WORKSPACE.zh-CN.md](docs/AI_WORKSPACE.zh-CN.md)。需要你自己的模型 API 密钥，不用它也能完整使用编辑器。
- 命令行工具和 MCP（给外部 Agent 用）：[docs/AGENT_GUIDE.md](docs/AGENT_GUIDE.md)。

## 反馈

反馈群（QQ）：**1127618143**。

- 在编辑器里点“帮助 → 导出错误报告…”，写上做了什么、本来想要什么、实际看到什么，把导出的 ZIP 发到群里；最好附截图。
- 和某张地图有关时，说一下是哪类地图（经典，还是 YDWE 的哪个版本）；方便给副本更好。

## 许可

Audastra 按 PolyForm Noncommercial 许可提供。用它做的地图归你自己，可以自由发布和出售，收费地图也一样；出售或商业分发编辑器本身要作者另行授权，见 `licenses` 目录里的 NOTICE。第三方许可证也在那里。
