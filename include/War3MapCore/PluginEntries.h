#pragma once
// 插件三态：不存在（构建没带或插件包没装）、停用（带了，作者关掉入口）、启用。
// 入口（界面、Agent 工具和命令）只在启用时显示，看 PluginEntriesShown；
// 数据通路（脚本段、脚本段缓存的写入与插回）只看插件在不在，看 PluginPresent——停用的插件照常读取、保存、写出，
// 地图不会因为关掉插件丢掉插件的内容；插件不存在时才改用脚本段缓存。
// Core 里的查询，界面、MCP、脚本生成和渲染提示共用；不依赖 Qt。

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

// 编辑器自身登记的内置贡献都归在 core 名下；warvk 是第一个内置插件。
inline constexpr std::string_view kCorePluginId = "core";
inline constexpr std::string_view kWarVKPluginId = "warvk";

// 作者关掉入口的内置插件（设置 plugins/disabled 与启动参数 --disable-plugin）。
// 启动时、建任何界面和工具之前设一次；core 关不掉，传了也忽略。重复项合并，与顺序无关。
void SetDisabledPluginEntries(std::vector<std::string> pluginIds);
[[nodiscard]] std::vector<std::string> DisabledPluginEntries();
[[nodiscard]] bool PluginEntriesDisabledByUser(std::string_view pluginId);
// 本构建是否带这个插件的入口：core 总带；warvk 受 AUDASTRA_WARVK_FEATURES 控制；其他插件本版本不带。
[[nodiscard]] bool PluginEntriesBuilt(std::string_view pluginId) noexcept;
// 本构建带入口且作者没关。
[[nodiscard]] bool PluginEntriesShown(std::string_view pluginId);

enum class PluginPresence : std::uint8_t {
    Absent,    // 构建没带这个插件（编译关闭），或插件包没装
    Disabled,  // 带了，作者关掉了入口；数据通路照常
    Enabled,
};
[[nodiscard]] PluginPresence PluginPresenceOf(std::string_view pluginId);
// 插件在不在（停用也算在）：数据通路只看它。
[[nodiscard]] bool PluginPresent(std::string_view pluginId) noexcept;

} // namespace War3Map::Plugins
