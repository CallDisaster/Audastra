#pragma once
// 地图里属于插件的成员：audastra\<插件 id>\ 下的成员（id 合法、不是保留名），加上登记表里该插件的旧路径成员
// （例如 warvk 的 audastra\warvk.ini、WarVK\materials.ini）。脚本生成找缺席插件的缓存、开图提示、
// 不在的插件成员只读、“移除插件数据”都用这一处判定。core 的成员不属于任何插件。

#include "War3MapCore/Plugins/OwnedMembers.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

struct PluginMapMembers {
    std::string pluginId;
    std::vector<std::string> members;  // 按比较键排序，保留地图里的写法
    bool hasCache = false;             // 有 audastra\<id>\script-sections.json
};

// 成员属于哪个插件；不属于插件（含 core 的成员）返回空。owned 为空时只看 audastra\<id>\ 前缀。
[[nodiscard]] std::optional<std::string> PluginOfMember(std::string_view member, const OwnedMemberRegistry* owned = nullptr);

// 按插件 id 分组，结果按 id 排序。names 是地图的有效成员名（同一成员不分大小写和斜杠只算一次）。
[[nodiscard]] std::vector<PluginMapMembers> FindPluginMapMembers(std::span<const std::string> names,
    const OwnedMemberRegistry* owned = nullptr);

// 不在的插件，它的成员只读：只能原样保留，或用“移除插件数据”整个删掉。各插件的脚本段缓存（script-sections.json）
// 由编辑器保存时维护，插件在也不能手动改。members 里有这样的成员时返回 PLUGIN_MEMBER_READONLY（标上插件身份，
// 指出第一个）。present 为空时按 PluginPresent 判断；removable 列出这次正在整个移除数据的插件，它们的成员放行。
[[nodiscard]] Status CheckPluginMembersWritable(std::span<const std::string> members, const OwnedMemberRegistry* owned,
    const std::function<bool(std::string_view)>& present = {}, std::span<const std::string> removable = {});

} // namespace War3Map::Plugins
