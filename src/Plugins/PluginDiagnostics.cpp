#include "War3MapCore/IO/PathText.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"

#include "War3MapCore/Plugins/PluginManifest.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <map>

namespace War3Map::Plugins {
namespace {

std::optional<std::string> ReadOne(std::string_view pluginId, const nlohmann::json& item, std::string_view defaultSubsystem, Diagnostic& out) {
    if (!item.is_object()) return "问题不是对象";
    const auto text = [&](const char* key) -> std::optional<std::string> {
        const auto found = item.find(key);
        if (found == item.end() || !found->is_string()) return std::nullopt;
        return found->get<std::string>();
    };
    const auto severity = text("severity");
    const auto code = text("code");
    const auto message = text("message");
    if (!severity || !code || !message || message->empty() || message->size() > 4096) return "问题缺少 severity、code 或 message";
    if (*severity == "error") out.severity = DiagnosticSeverity::Error;
    else if (*severity == "warning") out.severity = DiagnosticSeverity::Warning;
    else if (*severity == "info") out.severity = DiagnosticSeverity::Info;
    else return "问题的 severity 只能是 error、warning、info";
    // 码以大写的插件 id 加下划线开头，和编辑器自己的码分开。
    std::string prefix(pluginId);
    std::transform(prefix.begin(), prefix.end(), prefix.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    prefix += '_';
    if (code->size() <= prefix.size() || code->size() > 64 || !code->starts_with(prefix)
        || !std::all_of(code->begin(), code->end(), [](unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }))
        return "问题的码“" + *code + "”要以 " + prefix + " 开头、只用大写字母数字和下划线";
    out.subsystem = defaultSubsystem;
    if (const auto subsystem = text("subsystem")) {
        if (subsystem->empty() || subsystem->size() > 48 || !std::all_of(subsystem->begin(), subsystem->end(), [](unsigned char c) {
                return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.'; }))
            return "问题的 subsystem“" + *subsystem + "”只能用字母、数字和点，最长 48 字节";
        out.subsystem = *subsystem;
    }
    out.code = *code;
    out.message = *message;
    if (const auto member = text("member")) out.origin = OriginSpan{IO::PathFromUtf8(*member), 0, 0, {}};
    return std::nullopt;
}

} // namespace

std::optional<std::string> ReadReportedDiagnostics(std::string_view pluginId, std::string_view arrayJson,
    std::string_view defaultSubsystem, std::vector<Diagnostic>& out) {
    const auto list = nlohmann::json::parse(arrayJson.begin(), arrayJson.end(), nullptr, false);
    if (!list.is_array()) return "问题不是数组";
    if (list.size() > 256) return "问题超过 256 条";
    for (const auto& item : list) {
        Diagnostic diagnostic;
        if (auto why = ReadOne(pluginId, item, defaultSubsystem, diagnostic)) return why;
        out.push_back(std::move(diagnostic));
    }
    return std::nullopt;
}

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
