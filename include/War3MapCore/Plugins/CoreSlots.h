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
inline constexpr std::string_view kMenuPlugins = "menus.plugins";  // 顶栏“插件”菜单：只放插件的操作
// 右键菜单。
inline constexpr std::string_view kContextObjectsItem = "contextMenus.objects.item";    // 物编对象列表
inline constexpr std::string_view kContextObjectsTree = "contextMenus.objects.tree";    // 物编目录树
inline constexpr std::string_view kContextObjectsField = "contextMenus.objects.field";  // 物编字段表
inline constexpr std::string_view kContextAssetsItem = "contextMenus.assets.item";      // 资源页的文件夹树和文件列表
inline constexpr std::string_view kContextTriggersTree = "contextMenus.triggers.tree";  // 触发器目录
inline constexpr std::string_view kContextTriggersNode = "contextMenus.triggers.node";  // 传统视图的语句树
inline constexpr std::string_view kContextTriggersBlueprint = "contextMenus.triggers.blueprint";  // 蓝图画布
// 模块页头的按钮条。世界页的那一条沿用旧名 world.toolbar（UiSlot::WorldToolbar），S2 再统一改名。
inline constexpr std::string_view kToolbarTriggers = "toolbars.triggers";
inline constexpr std::string_view kToolbarTriggersExplorer = "toolbars.triggers.explorer";  // 触发器目录栏的标题行
inline constexpr std::string_view kToolbarObjects = "toolbars.objects";
inline constexpr std::string_view kToolbarGameUi = "toolbars.gameUi";
inline constexpr std::string_view kToolbarAssets = "toolbars.assets";
inline constexpr std::string_view kToolbarCampaign = "toolbars.campaign";
inline constexpr std::string_view kToolbarEntities = "toolbars.entities";
// 停靠面板。世界页的面板沿用旧名 world.dock（UiSlot::WorldDock）。
inline constexpr std::string_view kPanelsShell = "panels.shell";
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
// menus.plugins
inline constexpr std::string_view kPluginsMain = "plugins";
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
// toolbars.triggers
inline constexpr std::string_view kBarTriggersStatement = "statement";  // 新事件、新条件、新动作、编辑参数
inline constexpr std::string_view kBarTriggersEdit = "edit";            // 撤销重做、变量、查找替换、地图脚本、全局代码
inline constexpr std::string_view kBarTriggersLibrary = "library";      // 函数库、UI 数据根（靠右）
// toolbars.triggers.explorer
inline constexpr std::string_view kBarExplorerNew = "new";
// toolbars.objects
inline constexpr std::string_view kBarObjectsActions = "actions";
// world.toolbar
inline constexpr std::string_view kBarWorldTools = "tools";            // 选择、摆放、地形、散布
inline constexpr std::string_view kBarWorldView = "view";              // 区域、镜头、路径阻断器、旋转步长
inline constexpr std::string_view kBarWorldExtensions = "extensions";  // 插件加的控件
inline constexpr std::string_view kBarWorldAnimation = "animation";
inline constexpr std::string_view kBarWorldPanels = "panels";          // 重置视角、大纲、属性（靠右）
// toolbars.gameUi
inline constexpr std::string_view kBarGameUiPreview = "preview";      // 种族、版本、画面比例
inline constexpr std::string_view kBarGameUiView = "view";            // 渲染、边框、名称、网格、参考图……
inline constexpr std::string_view kBarGameUiAuthoring = "authoring";  // 新建界面、添加控件、删除、生成触发器、运行库（靠右）
inline constexpr std::string_view kBarGameUiLibrary = "library";      // 添加界面、重新读取
// toolbars.assets
inline constexpr std::string_view kBarAssetsActions = "actions";
// toolbars.campaign
inline constexpr std::string_view kBarCampaignFile = "file";
inline constexpr std::string_view kBarCampaignShared = "shared";      // 共享数据的应用、放弃（靠右）
// toolbars.entities
inline constexpr std::string_view kBarEntitiesActions = "actions";
// 各页头按钮条共有：插件的按钮（world.toolbar 用它自己的 extensions）
inline constexpr std::string_view kBarPlugins = "plugins";
// world.dock、panels.shell：分组是面板默认停靠的一侧；同一侧的第二个起和第一个叠成标签页。
inline constexpr std::string_view kPanelLeft = "left";
inline constexpr std::string_view kPanelRight = "right";
inline constexpr std::string_view kPanelBottom = "bottom";
} // namespace SlotGroup

// 本版对第三方插件开放的插槽：“插件”菜单、物体与触发器与资源的右键菜单、外壳的停靠面板。
[[nodiscard]] bool IsOpenSlot(std::string_view id) noexcept;

// 定义编辑器自己的全部插槽，并把沿用旧名的 6 个界面入口位置（UiContributions.h）和内置插件在上面登记的入口放进去。
// 组装时调一次；失败说明这张表自己写错了。
[[nodiscard]] Status DefineCoreSlots(SlotRegistry& registry);

} // namespace War3Map::Plugins
