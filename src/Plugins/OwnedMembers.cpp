// 自有成员登记表与内置条目。
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"

#include "War3MapCore/MapData/WarVKMapSettings.h"

#include <algorithm>
#include <cstdlib>

namespace War3Map::Plugins {
namespace {
// 运行库设置成员；与 Services::kMapRuntimeSettingsMember 一致（测试核对）。
constexpr std::string_view kRuntimeSettingsMember = "audastra/runtime/settings.json";
constexpr std::size_t kRuntimeSettingsMaxBytes = 4096;

Status Fail(std::string code, std::string message) {
    return Status::Failure("Plugins", std::move(code), std::move(message));
}

} // namespace

OwnedMemberRegistry MakeBuiltinOwnedMembers() {
    OwnedMemberRegistry registry;
    const auto add = [&](std::string_view plugin, std::string_view id, OwnedMember member,
                         std::span<const std::string> legacy = {}) {
        if (!registry.Add(std::string(plugin), std::string(id), std::move(member), legacy).Succeeded()) std::abort();
    };
    add(kCorePluginId, kRuntimeSettingsOwnedId,
        {std::string(kRuntimeSettingsMember), kRuntimeSettingsMaxBytes, "MapRuntime", "RUNTIME_SETTINGS_INVALID", "运行库设置",
            false, false, {}});
    // WarVK 迁出成插件前由编辑器代为登记；路径沿用已发布的地图格式。
    const std::vector<std::string> warvkLegacy{std::string(MapData::kWarVKSettingsMember), std::string(kWarVKMaterialsMember)};
    add(kWarVKPluginId, kWarVKSettingsOwnedId,
        {std::string(MapData::kWarVKSettingsMember), MapData::kWarVKSettingsMaxBytes, "MapData.WarVK", "WARVK_SETTINGS_INVALID",
            "WarVK 设置", true, true, std::string(kWarVKSettingsChangeScope)},
        warvkLegacy);
    add(kWarVKPluginId, kWarVKMaterialsOwnedId,
        {std::string(kWarVKMaterialsMember), kWarVKMaterialsMaxBytes, "SurfaceMaterial", "SURFACE_MATERIAL_TABLE_INVALID",
            "表面材质表", false, false, std::string(kWarVKMaterialsChangeScope)},
        warvkLegacy);
    return registry;
}

std::string PluginMemberPrefix(std::string_view pluginId) {
    return "audastra\\" + std::string(pluginId) + "\\";
}

std::string MapSettingsMemberPath(std::string_view pluginId, const MapSettingsDecl& decl) {
    return decl.legacyMember.empty() ? PluginMemberPrefix(pluginId) + decl.member : decl.legacyMember;
}

std::vector<Diagnostic> AddManifestOwnedMembers(OwnedMemberRegistry& registry, const PluginManifest& manifest, bool runsSections) {
    std::vector<Diagnostic> problems;
    // 段读的成员（清单里写相对路径）变了就要重建脚本。
    const auto sectionInput = [&](const std::string& path) {
        if (!runsSections) return false;
        const auto key = OwnedMemberKey(path);
        for (const auto& section : manifest.contributes.scriptSections)
            for (const auto& input : section.inputs)
                if (OwnedMemberKey(input) == key) return true;
        return false;
    };
    const auto add = [&](const std::string& id, OwnedMember member) {
        if (const auto* owner = registry.FindByMember(member.member); owner && owner->pluginId == manifest.id) return;
        const auto added = registry.Add(manifest.id, id, std::move(member), manifest.legacy.members);
        problems.insert(problems.end(), added.diagnostics.begin(), added.diagnostics.end());
    };
    for (const auto& decl : manifest.contributes.ownedMembers)
        add(decl.id, {PluginMemberPrefix(manifest.id) + decl.path, decl.maxBytes, "Plugins", "PLUGIN_OWNED_MEMBER_INVALID",
            manifest.name + "：" + decl.id, sectionInput(decl.path), sectionInput(decl.path), {}});
    for (const auto& decl : manifest.contributes.mapSettings)
        add(std::string(kMapSettingsOwnedId), {MapSettingsMemberPath(manifest.id, decl), kPluginMapSettingsMaxBytes, "Plugins.MapSettings",
            "PLUGIN_MAP_SETTING_INVALID", manifest.name + "：" + decl.title, sectionInput(decl.member), sectionInput(decl.member),
            "plugin:" + manifest.id + ".mapSettings"});
    return problems;
}

std::string ScriptSectionCacheMember(std::string_view pluginId) {
    return PluginMemberPrefix(pluginId) + std::string(kScriptSectionCacheFileName);
}

std::string OwnedMemberKey(std::string_view path) {
    std::string key(path);
    for (auto& c : key) {
        if (c == '/') c = '\\';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return key;
}

Status OwnedMemberRegistry::Add(std::string pluginId, std::string id, OwnedMember member,
    std::span<const std::string> legacyMembers) {
    const auto key = OwnedMemberKey(member.member);
    if (key.empty() || member.maxBytes == 0)
        return Fail("PLUGIN_OWNED_MEMBER_INVALID", "插件“" + pluginId + "”登记的自有成员缺少路径或大小上限。");
    if (pluginId != kCorePluginId) {
        const auto prefix = "audastra\\" + pluginId + "\\";
        const bool legacy = std::any_of(legacyMembers.begin(), legacyMembers.end(),
            [&](const std::string& item) { return OwnedMemberKey(item) == key; });
        if (!key.starts_with(prefix) && !legacy)
            return Fail("PLUGIN_OWNED_MEMBER_NAMESPACE",
                "插件“" + pluginId + "”的成员“" + member.member + "”不在 audastra\\" + pluginId + "\\ 下，也不在它的 legacy 列表里。");
    }
    if (const auto* owner = FindByMember(member.member))
        return Fail("PLUGIN_OWNED_MEMBER_DUPLICATE",
            "成员“" + member.member + "”已由插件“" + owner->pluginId + "”登记。");
    return entries_.Add(std::move(pluginId), std::move(id), 0, std::move(member));
}

const OwnedMemberRegistry::Entry* OwnedMemberRegistry::FindByMember(std::string_view path) const {
    const auto key = OwnedMemberKey(path);
    for (const auto& entry : entries_.Ordered())
        if (OwnedMemberKey(entry.item.member) == key) return &entry;
    return nullptr;
}

bool OwnedMemberRegistry::AffectsScript(std::string_view path) const {
    const auto* entry = FindByMember(path);
    return entry && entry->item.affectsScript;
}

std::vector<std::string> OwnedMemberRegistry::ScriptInputMembers() const {
    std::vector<std::string> members;
    for (const auto& entry : entries_.Ordered())
        if (entry.item.scriptInput) members.push_back(entry.item.member);
    return members;
}

Status OwnedMemberRegistry::AddScriptSectionCache(std::string_view pluginId) {
    const auto member = ScriptSectionCacheMember(pluginId);
    if (const auto* existing = Find(pluginId, kScriptSectionCacheOwnedId)) {
        if (OwnedMemberKey(existing->item.member) == OwnedMemberKey(member)) return Status::Ok();
        return Fail("PLUGIN_OWNED_MEMBER_DUPLICATE", "插件“" + std::string(pluginId) + "”的 script-sections 条目已被别的成员占用。");
    }
    // 插件不存在时缓存是生成输入，和地图初始化输入在同一个只读租约里读；插件在时它是生成物，不影响重建判定。
    return Add(std::string(pluginId), std::string(kScriptSectionCacheOwnedId),
        {member, kScriptSectionCacheMaxBytes, "Script.Sections", "SCRIPT_SECTION_CACHE_INVALID", "脚本段缓存", false, true, {}});
}

} // namespace War3Map::Plugins
