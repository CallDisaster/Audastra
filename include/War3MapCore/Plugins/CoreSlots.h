#pragma once
// 编辑器自己定义的插槽：id、分组和上下文字段都写在这一处（CoreSlots.cpp 的表），接口描述文件和导出以它为准。
// id 按含义起名，定下来以后不改；分组名同样是契约的一部分。

#include "War3MapCore/Plugins/SlotRegistry.h"

#include <string_view>

namespace War3Map::Plugins {

namespace SlotId {
// 顶栏的下拉菜单。
inline constexpr std::string_view kMenuFile = "menus.file";
inline constexpr std::string_view kMenuMap = "menus.map";
inline constexpr std::string_view kMenuSettings = "menus.settings";
inline constexpr std::string_view kMenuHelp = "menus.help";
} // namespace SlotId

// 各插槽的分组名。
namespace SlotGroup {
// menus.file
inline constexpr std::string_view kFileOpen = "open";        // 新建、打开、最近、恢复
inline constexpr std::string_view kFileMap = "map";          // 保存地图、测试、热重载
inline constexpr std::string_view kFileProject = "project";  // 工程文件
inline constexpr std::string_view kFileBuild = "build";      // 构建与导出
// menus.map
inline constexpr std::string_view kMapMain = "map";
// menus.settings
inline constexpr std::string_view kSettingsApplication = "application";
inline constexpr std::string_view kSettingsPaths = "paths";
inline constexpr std::string_view kSettingsAppearance = "appearance";
inline constexpr std::string_view kSettingsAbout = "about";
// menus.help
inline constexpr std::string_view kHelpMain = "help";
} // namespace SlotGroup

// 定义编辑器自己的全部插槽，并把沿用旧名的 6 个界面入口位置（UiContributions.h）和内置插件在上面登记的入口放进去。
// 组装时调一次；失败说明这张表自己写错了。
[[nodiscard]] Status DefineCoreSlots(SlotRegistry& registry);

} // namespace War3Map::Plugins
