#pragma once
// 给作者看的插件说明（P3 设计稿 §6.2、§10）：权限的白话、插件会加什么，以及插件日志。
// 插件页的详情区和启用确认框共用；editor_plugins_list 的贡献计数也从这里取。不依赖 Qt。

#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

// 权限的白话说明，如 map.edit：“修改它自己的地图成员和地图设置（可以撤销）”。
[[nodiscard]] std::string_view PluginPermissionText(PluginPermission permission);

// 插件会加什么，一行一项（命令、Agent 工具和档位、保存检查、“会往地图脚本里写代码”、地图成员、设置页、
// 函数库包、文字表、Skill、渲染后端）。什么都不加时只有一行说明。
[[nodiscard]] std::vector<std::string> PluginContributionLines(const PluginManifest& manifest);
// hook 方式给作者看的说法：包住调用、调用前、调用后、整个替掉。
[[nodiscard]] std::string_view PluginHookModeText(PluginHookMode mode);
// 插件页“底层改动”一栏（平台设计 §8.4）：每个插件 hook 了什么、替换了什么、和谁在同一处；与 records 一一对应，
// 不改底层的插件为空。同一处有 replace（声明的）又有别的 hook 时写“冲突”。
[[nodiscard]] std::vector<std::string> PluginInternalsSummaries(std::span<const PluginRecord> records);
// 各贡献点的个数，按清单 schema 的固定顺序；只列出现过的键。
[[nodiscard]] std::vector<std::pair<std::string, std::size_t>> PluginContributionCounts(const PluginContributions& contributes);

// 插件日志 <AppData>/plugin-state/<id>/log.txt：每行带本地时间；超过 kPluginLogMaxBytes 时旧日志改名为
// log.1.txt（只留一份），再写新文件。目录不在时建目录。
inline constexpr std::uint64_t kPluginLogMaxBytes = 1024 * 1024;
[[nodiscard]] Status AppendPluginLog(const std::filesystem::path& file, std::string_view line);

} // namespace War3Map::Plugins
