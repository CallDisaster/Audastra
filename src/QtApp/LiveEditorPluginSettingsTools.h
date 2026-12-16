#pragma once
// 插件地图设置的通用 Agent 命令（R4）：map_plugin_settings_get / map_plugin_settings_set。助手和外部 MCP 用，
// 不进插件可调的工具名单（sdk/plugins/api/tools.json）；插件只能经标准库读写自己的设置。
// 身份/修订核对与写锁由活动编辑器工具宿主统一处理，这里只做参数与结果转换。
#include "LiveEditorWarVKTools.h"

#include <vector>

namespace War3Map::QtApp {

[[nodiscard]] std::vector<LiveWarVKTool> LivePluginMapSettingsTools();

} // namespace War3Map::QtApp
