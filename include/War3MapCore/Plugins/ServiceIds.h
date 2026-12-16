#pragma once
// 服务表里各项的 id。按含义起名，写进接口描述文件和以后每一版的挂点清单；定下来以后不改名。

#include <string_view>

namespace War3Map::Plugins::ServiceId {

inline constexpr std::string_view kShellModules = "shell.modules";
inline constexpr std::string_view kShellCommands = "shell.commands";
// 菜单类插槽的宿主：内容由贡献决定，本身不能替换。
inline constexpr std::string_view kShellMenus = "shell.menus";
// 右键菜单、按钮条和面板、状态栏。前两样和顶栏菜单用的是同一张插槽表，状态栏这一版还是手写的；
// 三项都没有单独的对象，服务表里各登记一行说明，把名字和“不能替换”的规矩先定下。
inline constexpr std::string_view kShellContextMenus = "shell.contextMenus";
inline constexpr std::string_view kShellToolbars = "shell.toolbars";
inline constexpr std::string_view kShellStatus = "shell.status";
// 事件总线：编辑器里“发生了什么”的统一出口。
inline constexpr std::string_view kShellEvents = "shell.events";
// 选中广播：各模块当前选中了什么。
inline constexpr std::string_view kShellSelection = "shell.selection";
// 通知：窗口右下角的通知浮窗。卡片上的按钮是命令 id。
inline constexpr std::string_view kShellNotifications = "shell.notifications";
inline constexpr std::string_view kProjectDocument = "project.document";
// 撤销与重做：每类文档一个撤销栈，归工程所有。
inline constexpr std::string_view kProjectUndo = "project.undo";
// 下面四项已经有自己的登记表或函数表，服务表里只登记一行指过去。
inline constexpr std::string_view kSaveParticipants = "save.participants";
inline constexpr std::string_view kScriptSections = "script.sections";
inline constexpr std::string_view kWorldRenderBackend = "world.renderBackend";
// 视口光照：清单 contributes.lightingProviders 登记的原生提供者（AudastraLightingV1.h），一次用一个。
inline constexpr std::string_view kWorldLighting = "world.lighting";
inline constexpr std::string_view kAgentTools = "agent.tools";
// 地图测试的准备：按测试或只准备联动测试时先走这里的 hook 链（0.6.0 只开“调用前”）。
inline constexpr std::string_view kMapTestPrepare = "mapTest.prepare";

} // namespace War3Map::Plugins::ServiceId
