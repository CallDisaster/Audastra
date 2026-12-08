#pragma once
// 服务表里各项的 id。按含义起名，写进接口描述文件和以后每一版的挂点清单；定下来以后不改名。

#include <string_view>

namespace War3Map::Plugins::ServiceId {

inline constexpr std::string_view kShellModules = "shell.modules";
inline constexpr std::string_view kShellCommands = "shell.commands";
// 菜单类插槽的宿主：内容由贡献决定，本身不能替换。
inline constexpr std::string_view kShellMenus = "shell.menus";
inline constexpr std::string_view kProjectDocument = "project.document";
// 下面四项已经有自己的登记表或函数表，服务表里只登记一行指过去。
inline constexpr std::string_view kSaveParticipants = "save.participants";
inline constexpr std::string_view kScriptSections = "script.sections";
inline constexpr std::string_view kWorldRenderBackend = "world.renderBackend";
inline constexpr std::string_view kAgentTools = "agent.tools";

} // namespace War3Map::Plugins::ServiceId
