-- WarVK 官方插件包的 Lua（受限模式）。地图设置 → WarVK 命令和受管初始化段都只在这里写一份：
-- 编辑器保存、测试运行、CLI 和独立 MCP 的脚本段调 scriptSection；测试联动和 map_warvk_get 调 commandSet。
-- 处理函数只读输入、不改状态；设置由编辑器解析核对后交来。
local section = require("warvk.section")
local commands = require("warvk.commands")

return {
  scriptSection = section.run,
  commandSet = function(input) return commands.commandSet(input.settings, input.terrainGround) end,
}
