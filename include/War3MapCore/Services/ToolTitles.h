#pragma once

#include <string_view>

namespace War3Map::Services {
// 助手和外部 MCP 工具给人看的中文短名：对话里的工具卡、设置里的工具开关、联机动态和工具清单的 title 都用这一份。
// 没有登记的（插件、外部 MCP 的工具）返回空，由使用处写它自己的说明或名字。
[[nodiscard]] std::string_view ToolTitle(std::string_view name) noexcept;
} // namespace War3Map::Services
