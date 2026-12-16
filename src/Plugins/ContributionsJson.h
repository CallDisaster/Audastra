#pragma once
// 清单解析内部用：把 contributes 对象解析成 PluginContributions（只给 PluginManifest.cpp 调用）。

#include "War3MapCore/Plugins/PluginContributions.h"
#include "War3MapCore/Types.h"

#include <nlohmann/json.hpp>

#include <string_view>

namespace War3Map::Plugins::Detail {

// hasLua：清单是否声明了 runtimes.lua。命令、MCP 工具、保存检查、脚本段的处理函数都在 Lua 里。
[[nodiscard]] Result<PluginContributions> ParseContributions(const nlohmann::json& contributes, std::string_view pluginId, bool hasLua);
// 处理函数名（Lua 标识符，最长 64）：贡献点和 unsafe.hooks 的 handler 共用。
[[nodiscard]] bool IsLuaHandlerName(std::string_view text);

} // namespace War3Map::Plugins::Detail
