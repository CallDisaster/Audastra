// 地图成员按所属插件分组：audastra\<id>\ 前缀，或登记表里的旧路径成员。
#include "War3MapCore/Plugins/PluginMapData.h"

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"

#include <algorithm>
#include <map>

namespace War3Map::Plugins {

std::optional<std::string> PluginOfMember(std::string_view member, const OwnedMemberRegistry* owned) {
    const auto key = OwnedMemberKey(member);
    constexpr std::string_view prefix = "audastra\\";
    if (key.starts_with(prefix)) {
        const auto rest = std::string_view(key).substr(prefix.size());
        const auto slash = rest.find('\\');
        if (slash != std::string_view::npos && slash + 1 < rest.size()) {
            const auto id = rest.substr(0, slash);
            if (ValidatePluginId(id).Succeeded()) return std::string(id);
        }
    }
    if (owned)
        if (const auto* entry = owned->FindByMember(member); entry && entry->pluginId != kCorePluginId) return entry->pluginId;
    return std::nullopt;
}

std::vector<PluginMapMembers> FindPluginMapMembers(std::span<const std::string> names, const OwnedMemberRegistry* owned) {
    std::map<std::string, std::map<std::string, std::string>> grouped;  // id → 比较键 → 原写法
    for (const auto& name : names)
        if (auto plugin = PluginOfMember(name, owned)) grouped[*plugin].emplace(OwnedMemberKey(name), name);
    std::vector<PluginMapMembers> result;
    for (auto& [id, members] : grouped) {
        PluginMapMembers entry{id, {}, false};
        const auto cache = OwnedMemberKey(ScriptSectionCacheMember(id));
        for (auto& [key, name] : members) {
            entry.hasCache = entry.hasCache || key == cache;
            entry.members.push_back(std::move(name));
        }
        result.push_back(std::move(entry));
    }
    return result;
}

Status CheckPluginMembersWritable(std::span<const std::string> members, const OwnedMemberRegistry* owned,
    const std::function<bool(std::string_view)>& present, std::span<const std::string> removable) {
    for (const auto& member : members) {
        const auto plugin = PluginOfMember(member, owned);
        if (!plugin || std::find(removable.begin(), removable.end(), *plugin) != removable.end()) continue;
        const bool cache = OwnedMemberKey(member) == OwnedMemberKey(ScriptSectionCacheMember(*plugin));
        if (!cache && (present ? present(*plugin) : PluginPresent(*plugin))) continue;
        Diagnostic diagnostic{DiagnosticSeverity::Error, "Asset", "PLUGIN_MEMBER_READONLY",
            cache ? "“" + member + "”是" + PluginMention(*plugin) + "的脚本段缓存，由编辑器保存地图时维护，不能手动改动。"
                  : "“" + member + "”是" + PluginMention(*plugin) + "的数据。本编辑器没有在用这个插件，它的数据只能原样保留，"
                    "或用“移除插件数据”整个删掉，不能单独改动。",
            std::nullopt};
        AttributeToPlugin(diagnostic, *plugin);
        Status status;
        status.diagnostics.push_back(std::move(diagnostic));
        return status;
    }
    return Status::Ok();
}

} // namespace War3Map::Plugins
