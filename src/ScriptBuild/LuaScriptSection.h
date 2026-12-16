#pragma once
// 官方插件包用 Lua 写的脚本段（R5）：段的命令和 JASS 行由包里的 Lua 生成（Plugins/OfficialLua.h），编辑器只交输入、
// 照写结果。两步调同一个处理函数：准备时 phase = "prepare"（要不要这一段、要不要地形地面、准备阶段的问题），
// 写出时 phase = "emit"（各锚点的行、问题、写之前要查的已写正文）。Lua 报错、超时、超内存都按设置无效处理：
// 报一条点名插件的错误、保存失败，不插段缓存里的旧段。
//
// 处理函数的结果（JSON 对象）：
//   section        bool，这张图要不要这一段（false 时其余都不看）
//   needs          { terrainGround = bool }，写出时要不要带地形地面
//   omittedObjects 联动测试的副本这一次没建的对象数
//   diagnostics    [{ severity = "error"|"warning"|"info", code = "<插件 id 大写>_…", message, member? }]
//                  准备阶段的当场报；写出阶段的在 functions 锚点报（每次生成都会调到）
//   anchors        { globals, functions, main_begin, main_end }：行的数组，行内缩进每级 4 个空格，不带换行。
//                  行一般是字符串；JSON 放不下的字节（不是 UTF-8 的文字）写成 { hex = "原字节的十六进制" }，编辑器照字节写
//   textChecks     [{ anchor, contains, severity, code, message, member? }]：写那个锚点之前，已写出的正文里出现
//                  contains 就报这条问题（只查字面文本）
#include "War3MapCore/Script/ScriptSections.h"

#include <string>

namespace War3Map::Script::detail {

struct LuaSectionSource {
    std::string pluginId, sectionId, handler;
    std::string member;        // 诊断落在哪个成员上
    std::string settingsJson;  // 交给 Lua 的 settings（JSON 对象文本）
};

[[nodiscard]] PreparedScriptSection PrepareLuaScriptSection(const LuaSectionSource& source, const ScriptSectionRequest& request);
// 不经准备、直接写出（测试和 WarVKScriptSectionFor 用）：准备阶段的结果只看 section。
[[nodiscard]] ScriptSectionUse LuaScriptSectionUse(const LuaSectionSource& source);

} // namespace War3Map::Script::detail
