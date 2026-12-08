#include "War3MapCore/Services/ScriptSectionCacheSave.h"

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"

#include <algorithm>

namespace War3Map::Services {

void MergeScriptSectionCaches(const MapArchiveSession& archive, std::vector<MemberReplacement>& replacements,
    std::vector<std::string>& removals, std::span<const Script::ScriptSectionCacheWrite> caches) {
    for (const auto& write : caches) {
        const auto key = Plugins::OwnedMemberKey(write.member);
        const auto same = [&](std::string_view name) { return Plugins::OwnedMemberKey(name) == key; };
        // 插件在时缓存是生成物：这次生成的结果取代任何待保存的版本。
        std::erase_if(replacements, [&](const MemberReplacement& member) { return same(member.name); });
        std::erase_if(removals, [&](const std::string& member) { return same(member); });
        const bool inSource = archive.HasMember(write.member);
        if (!write.bytes) {
            if (inSource) removals.push_back(write.member);
            continue;
        }
        if (inSource) {
            const auto source = archive.ReadMember(write.member);
            if (source.Succeeded() && source.value && *source.value == *write.bytes) continue;
        }
        replacements.push_back({write.member, *write.bytes});
    }
}

std::vector<Diagnostic> MissingScriptSectionDiagnostics(std::span<const std::string> plugins, bool scriptPreserved) {
    std::vector<Diagnostic> diagnostics;
    if (scriptPreserved) return diagnostics;
    for (const auto& pluginId : plugins) {
        Diagnostic diagnostic{DiagnosticSeverity::Error, "构建", "PLUGIN_SCRIPT_SECTION_UNAVAILABLE",
            "这张图用了" + Plugins::PluginMention(pluginId) + "，本版本没有在用这个插件，图里也没有它的脚本段缓存。这次改动要重建脚本，"
                "已拒绝保存，以免丢掉它的脚本段。" + Plugins::PluginAbsentAdvice(pluginId, true) + "不做改动的另存不受影响。",
            std::nullopt};
        Plugins::AttributeToPlugin(diagnostic, pluginId);
        diagnostics.push_back(std::move(diagnostic));
    }
    return diagnostics;
}

} // namespace War3Map::Services
