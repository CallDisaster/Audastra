#include "War3MapCore/Plugins/PluginDiagnostics.h"

#include "War3MapCore/Plugins/PluginManifest.h"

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

} // namespace War3Map::Plugins
