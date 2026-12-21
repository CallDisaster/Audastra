#pragma once
// 第三方插件用 Lua 写的脚本段（清单 contributes.scriptSections）。保存时在后台线程、用新建的 Lua 状态调一次处理函数
// （Plugins/PluginSaveLua.h），同样的输入要得到同样的结果。和官方插件包的段（LuaScriptSection.h）不同，处理函数只调一步：
// 段要不要地形由清单 inputs 里写没写 terrain.ground 决定；地图里还没有这一段依赖的任何一个成员时不调用、什么都不写。
//
// 处理函数收到：
//   { section = 段 id, target = "jass"|"lua", testCopy = 是不是测试副本,
//     inputs = { ["清单里写的路径"] = 文本 | { hex = "…" } | audastra.null }, settings = 地图设置的值（inputs 里有它才给）,
//     terrain = { west, east, south, north, lowest } | audastra.null }
// 返回：
//   { anchors = { globals = {行…}, functions = {行…}, main_begin = {行…}, main_end = {行…} }, diagnostics = { … } }，都可省。
// 约束：只有 JASS 地图能写；声明的全局变量和函数名以“<插件 id>_”开头；整段不超过 256 KiB。
#include "War3MapCore/Plugins/PluginSaveLua.h"
#include "War3MapCore/Script/ScriptSections.h"

#include <memory>

namespace War3Map::Script::detail {

inline constexpr std::size_t kPluginSectionMaxBytes = 256 * 1024;

[[nodiscard]] ScriptSection PluginLuaSection(std::shared_ptr<const Plugins::PluginSavePackage> package,
    const Plugins::ScriptSectionDecl& decl);

} // namespace War3Map::Script::detail
