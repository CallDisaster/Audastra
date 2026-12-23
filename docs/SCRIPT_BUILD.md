# 脚本编译与后端选项

普通保存、另存为，以及编辑器和独立 MCP 的保存入口，按实际工具链配置生成并检查脚本。工具链可以使用内置编译后端；需要且已经配置时，也可以使用外部编译器回退。未知语法、缺少定义或编译失败会明确拒绝本次保存，保留当前编辑。

命令行需要只用内置后端时，在正常保存参数后追加 `--in-process-only`：

```text
war3-map-cli map-edit-save <source> <source-sha256> <w3e-sha256> <tool-root> <game-root> <new-candidate> --in-process-only <编辑参数>
```

地图自定义设置等不需要地形身份的操作，仍按该命令的要求填写 `-`；此选项不改变领域参数和来源核对。它只限制本次调用，不修改地图、工程或工具目录的默认配置。若该次脚本需要外部预处理、vJass 后端或外部回退，会返回 `SCRIPT_IN_PROCESS_BACKEND_REQUIRED` 等具体诊断，不会静默执行外部程序。

没有 YDWE / KKWE 时，`<tool-root>`、`script-build` 的 `<ydwe-root>` 和查询命令的 `<ui-root>` 可以直接填游戏目录：触发器函数表从游戏的 `UI\TriggerData.txt` 读取（先扩展版，再经典版），`common.j` 和 `Blizzard.j` 先用地图里的，没有再用游戏的。这时：

- 触发器用到 YDWE / KKWE 的函数时，整份触发器都读不出来：文件里不记参数个数，缺了定义就不知道下一项从哪里开始。错误里会写明是哪个触发器、缺哪个函数。
- YDWE 的局部变量、自定义值和多维变量要用它自己的存取库，返回 `TRIGGER_VALUE_STORAGE_NEEDS_YDWE`。
- vJass 由内置翻译处理；它不支持的写法返回 `VJASS_UNSUPPORTED`，并写出是哪一行。
- 脚本直接调用暴雪原版函数，不做 YDWE 的泄漏修复。用到了哪些会漏句柄的函数，写在 `SCRIPT_STOCK_FUNCTIONS_LEAK`（只是提示，不影响保存）；其中 `GetRandomSubGroup` 和 `CreatePermanentCorpseLocBJ` 的结果也和 YDWE 的写法不同，会单独说明。
- 地图原来的脚本里有 YDWE 换上的写法（`YDWE<函数名>Null`）时，第一次要重写脚本的保存先停下，返回 `SCRIPT_STOCK_FUNCTIONS_CONFIRM_REQUIRED`，写明换回暴雪原版会改变什么。编辑器会弹窗问作者；命令行在作者同意后加 `--accept-stock-functions`。改动不影响脚本时沿用原脚本，不问。
- 把脚本输出成 Lua 的地图要靠 YDWE / KKWE 的 Lua 引擎运行，返回 `LUA_MAP_TARGET_NEEDS_YDWE`。
- `<tool-root>` 和 `<game-root>` 要是同一个游戏目录，否则返回 `SCRIPT_GAME_ROOT_MISMATCH`。

插件写进脚本的段不能有预处理命令（`#` 开头的行和 `//!`），按地图里的缓存插回的段也一样。脚本检查没有通过、出错的那一行来自插件时，诊断写明是哪个插件。

保存回执中的 `script_backend_policy=configured` 表示按配置选择后端，`in_process_only` 表示本次显式限制；前者不等于实际一定启动了外部程序。脚本检查本身也可以使用此选项：

```text
war3-map-cli script-build <ydwe-root> <war3-root> <map> <out.j> --compile <work-dir> --in-process-only
```

内置编译链不把 `.ai` 文件当作脚本文本来源。直接、嵌套和强制包含、vJass import，以及编译模板读取这类文件时，会在打开前返回 `SCRIPT_INCLUDE_AI_UNSUPPORTED`，说明“AI 文件按不透明成员保留，不作为文本包含”。这条规则默认生效，与是否填写 `--in-process-only` 无关；合法的 `.j` 包含不受影响。

地图中的 `.ai` 导入仍由正常保存链按不透明成员保留；拒绝文本包含不表示删除它，也不改变地图调用 AI 的方式。单独选择的外部编译器有自己的文件读取行为；需要保证当前编译只经过内置链时，应显式使用上述选项。
