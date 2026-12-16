#pragma once
// 插件设置的描述文件（清单 contributes.settings.schema 指向的 JSON）：列出插件的编辑器级设置，
// 编辑器在“设置 → 插件”里用原生控件画出来，没设过的键按这里的默认值读。
//
//   { "fields": [ { "key": "allKinds", "type": "bool", "text": "统计全部七类", "default": false,
//                   "description": "（可选）", "min": 0, "max": 10, "step": 1, "items": [ {"value": "a", "text": "A"} ] } ] }
//
// type 为 bool、integer、number、string、enum；default 必写且类型对得上；min、max、step 只给 integer、number；
// enum 要有 items（值是字符串或数字），default 是其中一个值；string 的默认值最长 4096 字节。最多 128 个字段，键不重复，
// 键的写法同 PluginSettingsKey（按“/”分段）。不认识的字段名一律报错，免得写错了没人发现。
#include "War3MapCore/Types.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

struct PluginSettingsSchema {
    // 面板布局（与 audastra.panels 的 draw 产出同一种 JSON）：一列 prop，有说明的字段下面跟一行灰字。
    std::string layoutJson;
    // 键 → 默认值的 JSON 文本，按键排序。
    std::vector<std::pair<std::string, std::string>> defaults;

    [[nodiscard]] const std::string* DefaultOf(std::string_view key) const;
};

inline constexpr std::size_t kPluginSettingsMaxFields = 128;

// pluginId 用来按 PluginSettingsKey 的规则核对每个键。失败码 PLUGIN_SETTINGS_SCHEMA_INVALID，消息写明哪个字段哪里不对。
[[nodiscard]] Result<PluginSettingsSchema> ParsePluginSettingsSchema(std::string_view pluginId, std::span<const std::byte> bytes);

} // namespace War3Map::Plugins
