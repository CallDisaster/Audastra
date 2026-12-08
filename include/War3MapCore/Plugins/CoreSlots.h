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
// 右键菜单。
inline constexpr std::string_view kContextObjectsItem = "contextMenus.objects.item";    // 物编对象列表
inline constexpr std::string_view kContextObjectsTree = "contextMenus.objects.tree";    // 物编目录树
inline constexpr std::string_view kContextObjectsField = "contextMenus.objects.field";  // 物编字段表
inline constexpr std::string_view kContextAssetsItem = "contextMenus.assets.item";      // 资源页的文件夹树和文件列表
inline constexpr std::string_view kContextTriggersTree = "contextMenus.triggers.tree";  // 触发器目录
inline constexpr std::string_view kContextTriggersNode = "contextMenus.triggers.node";  // 传统视图的语句树
inline constexpr std::string_view kContextTriggersBlueprint = "contextMenus.triggers.blueprint";  // 蓝图画布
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
// contextMenus.objects.item、contextMenus.objects.tree
inline constexpr std::string_view kObjectsReferences = "references";
inline constexpr std::string_view kObjectsCreate = "create";  // 新建、复制、修改
inline constexpr std::string_view kObjectsDelete = "delete";
// contextMenus.objects.field
inline constexpr std::string_view kFieldClipboard = "clipboard";
inline constexpr std::string_view kFieldEdit = "edit";
// contextMenus.assets.item
inline constexpr std::string_view kAssetsFile = "file";      // 点中的资源
inline constexpr std::string_view kAssetsFolder = "folder";  // 点中的文件夹
inline constexpr std::string_view kAssetsCreate = "create";  // 新建文件夹、导入
// contextMenus.triggers.tree
inline constexpr std::string_view kTriggersNew = "new";
inline constexpr std::string_view kTriggersEdit = "edit";      // 转换、副本、复制粘贴、重命名
inline constexpr std::string_view kTriggersState = "state";    // 允许、初始打开、移到类别
inline constexpr std::string_view kTriggersManage = "manage";  // 引用、删除
// contextMenus.triggers.node、contextMenus.triggers.blueprint
inline constexpr std::string_view kNodeStructure = "structure";    // 语句树：添加、上移、下移
inline constexpr std::string_view kBlueprintInsert = "insert";     // 蓝图：这里可以添加语句的位置
inline constexpr std::string_view kNodeStatement = "statement";    // 编辑参数、启用与禁用
inline constexpr std::string_view kNodeClipboard = "clipboard";
inline constexpr std::string_view kNodeManage = "manage";          // 定位、删除
} // namespace SlotGroup

// 定义编辑器自己的全部插槽，并把沿用旧名的 6 个界面入口位置（UiContributions.h）和内置插件在上面登记的入口放进去。
// 组装时调一次；失败说明这张表自己写错了。
[[nodiscard]] Status DefineCoreSlots(SlotRegistry& registry);

} // namespace War3Map::Plugins
