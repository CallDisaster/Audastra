#pragma once
// 交给插件的编辑器工具结果里会带本机路径的字段。插件可能把结果写进地图（字符串、触发器），地图公开后会带出作者的
// 用户名和目录，所以这些字段里的本机绝对路径只留文件名；别的字段（地图正文、字符串表）一律原样给，
// 不按“值长得像路径”去截（渲染会话 12-16）。清单来自 sdk/plugins/api/tools.reference.json 的结果形状里
// 键名含 path、folder、file 的字段，加上 editor_state.map；editor_state.map_file 说的是地图文件还是不是打开时的样子，
// 不是路径，不在清单里。测试逐项核对。

#include <span>
#include <string_view>

namespace War3Map::Plugins {

struct PluginToolPathField {
    std::string_view tool;
    // 用点隔开的键；键后写 [] 表示数组里的每一项，例如 rows[].source_path。
    std::string_view field;
};

[[nodiscard]] std::span<const PluginToolPathField> PluginToolPathFields();

} // namespace War3Map::Plugins
