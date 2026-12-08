#pragma once
// 编辑器自己发的事件：id 和字段都写在这一处（CoreEvents.cpp 的表），接口描述文件和导出以它为准。
// id 按含义起名，定下来以后不改；字段名同样是契约的一部分。selection.changed 由 SelectionBroadcast 定义。

#include "War3MapCore/Plugins/EventBus.h"

#include <string_view>

namespace War3Map::Plugins {

namespace EventId {
// 一张地图（归档或目录）打开完了，包括从工程文件恢复的编辑。字段：path、kind（archive / directory）、generation。
inline constexpr std::string_view kMapOpened = "map.opened";
// 当前地图要被换掉了（开另一张图之前）。这时还读得到旧地图。字段：path。
inline constexpr std::string_view kMapClosed = "map.closed";
// 一次地图保存开始写了（已经过了前面的各种拒绝）。字段：target、kind（save / saveAs / test）。
inline constexpr std::string_view kMapSaving = "map.saving";
// 那次保存结束了。字段：target、kind、ok。
inline constexpr std::string_view kMapSaved = "map.saved";
// 前台模块变了。字段：module（没有可见模块时为空）。
inline constexpr std::string_view kModuleChanged = "module.changed";
// 某个撤销栈上做了一步：新编辑、撤销或重做。字段：stack、action（edit / undo / redo）、text。
inline constexpr std::string_view kHistoryChanged = "history.changed";
// 一局地图测试的游戏已经启动。字段：run、map、interactive。
inline constexpr std::string_view kTestStarted = "test.started";
// 编辑器发现那一局结束了。字段：run。
inline constexpr std::string_view kTestFinished = "test.finished";
// 界面主题换了。字段：theme。
inline constexpr std::string_view kThemeChanged = "theme.changed";
} // namespace EventId

// 定义上面这些事件。组装时调一次；失败说明这张表自己写错了。
[[nodiscard]] Status DefineCoreEvents(EventBus& bus);

} // namespace War3Map::Plugins
