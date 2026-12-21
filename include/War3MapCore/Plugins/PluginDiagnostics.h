#pragma once
// 插件来源的诊断：宿主收下插件（保存参与者、脚本段等）报的诊断时，把子系统改写成
// “plugin:<插件 id>/<原子系统>”。只有宿主做这一步，插件自己写的子系统一律排在后面，
// 所以插件不能冒用别的插件或编辑器的身份。保存回执、问题列表据此标出诊断来自哪个插件。

#include "War3MapCore/Types.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

inline constexpr std::string_view kPluginSubsystemPrefix = "plugin:";

// core 的诊断保持原样。
void AttributeToPlugin(Diagnostic& diagnostic, std::string_view pluginId);
void AttributeToPlugin(std::span<Diagnostic> diagnostics, std::string_view pluginId);

// 子系统以“plugin:<合法插件 id>”开头时给出插件 id，否则为空。
[[nodiscard]] std::optional<std::string> PluginOfSubsystem(std::string_view subsystem);

// 插件的 Lua 处理函数报的问题（JSON 数组文本，最多 256 条），追加到 out；读不懂时返回原因。每条：
//   severity  "error"、"warning"、"info"
//   code      以大写的插件 id 加下划线开头，只用大写字母、数字和下划线，最长 64 字节
//   message   最长 4096 字节；member 可选，问题落在哪个地图成员上
//   subsystem 可选（问题列表按它分组）：字母、数字和点，最长 48 字节；不写时用 defaultSubsystem
[[nodiscard]] std::optional<std::string> ReadReportedDiagnostics(std::string_view pluginId, std::string_view arrayJson,
    std::string_view defaultSubsystem, std::vector<Diagnostic>& out);

// 回执里插件警告的名额：limit 条按插件 id 轮流取，每个插件内按出现顺序，一个插件报得再多也挤不掉别的插件。
// plugins[i] 是第 i 条警告的插件 id。只有一个插件时就是前 limit 条。
struct PluginWarningSelection {
    std::vector<std::size_t> kept;                              // 入选警告的下标，按原顺序
    std::vector<std::pair<std::string, std::size_t>> omitted;   // 各插件省略的条数，按插件 id；没有省略的插件不列
};
[[nodiscard]] PluginWarningSelection SelectPluginWarnings(std::span<const std::string> plugins, std::size_t limit);

} // namespace War3Map::Plugins
