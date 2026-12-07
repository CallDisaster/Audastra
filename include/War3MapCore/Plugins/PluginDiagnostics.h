#pragma once
// 插件来源的诊断：宿主收下插件（保存参与者、脚本段等）报的诊断时，把子系统改写成
// “plugin:<插件 id>/<原子系统>”。只有宿主做这一步，插件自己写的子系统一律排在后面，
// 所以插件不能冒用别的插件或编辑器的身份。保存回执、问题列表据此标出诊断来自哪个插件。

#include "War3MapCore/Types.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace War3Map::Plugins {

inline constexpr std::string_view kPluginSubsystemPrefix = "plugin:";

// core 的诊断保持原样。
void AttributeToPlugin(Diagnostic& diagnostic, std::string_view pluginId);
void AttributeToPlugin(std::span<Diagnostic> diagnostics, std::string_view pluginId);

// 子系统以“plugin:<合法插件 id>”开头时给出插件 id，否则为空。
[[nodiscard]] std::optional<std::string> PluginOfSubsystem(std::string_view subsystem);

} // namespace War3Map::Plugins
