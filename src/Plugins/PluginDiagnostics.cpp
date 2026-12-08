#include "War3MapCore/Plugins/PluginDiagnostics.h"

#include "War3MapCore/Plugins/PluginManifest.h"

#include <algorithm>
#include <map>

namespace War3Map::Plugins {

void AttributeToPlugin(Diagnostic& diagnostic, std::string_view pluginId) {
    if (pluginId == kCorePluginId) return;
    std::string subsystem(kPluginSubsystemPrefix);
    subsystem += pluginId;
    if (!diagnostic.subsystem.empty()) {
        subsystem += '/';
        subsystem += diagnostic.subsystem;
    }
    diagnostic.subsystem = std::move(subsystem);
}

void AttributeToPlugin(std::span<Diagnostic> diagnostics, std::string_view pluginId) {
    for (auto& diagnostic : diagnostics) AttributeToPlugin(diagnostic, pluginId);
}

std::optional<std::string> PluginOfSubsystem(std::string_view subsystem) {
    if (!subsystem.starts_with(kPluginSubsystemPrefix)) return std::nullopt;
    subsystem.remove_prefix(kPluginSubsystemPrefix.size());
    const auto id = subsystem.substr(0, subsystem.find('/'));
    if (!ValidatePluginId(id).Succeeded()) return std::nullopt;
    return std::string(id);
}

PluginWarningSelection SelectPluginWarnings(std::span<const std::string> plugins, std::size_t limit) {
    struct Queue {
        std::vector<std::size_t> indexes;
        std::size_t taken = 0;
    };
    std::map<std::string, Queue, std::less<>> queues;
    for (std::size_t index = 0; index < plugins.size(); ++index) queues[plugins[index]].indexes.push_back(index);
    PluginWarningSelection result;
    for (bool progress = true; progress && result.kept.size() < limit;) {
        progress = false;
        for (auto& [id, queue] : queues) {
            if (result.kept.size() >= limit) break;
            if (queue.taken >= queue.indexes.size()) continue;
            result.kept.push_back(queue.indexes[queue.taken++]);
            progress = true;
        }
    }
    std::sort(result.kept.begin(), result.kept.end());
    for (const auto& [id, queue] : queues)
        if (queue.taken < queue.indexes.size()) result.omitted.emplace_back(id, queue.indexes.size() - queue.taken);
    return result;
}

} // namespace War3Map::Plugins
