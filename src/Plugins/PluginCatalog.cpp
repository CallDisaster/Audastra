// 插件目录扫描：读取每个子目录的 plugin.json，判断有效性、版本兼容、来源权限与重名。
#include "War3MapCore/Plugins/PluginCatalog.h"

#include "War3MapCore/IO/FileBytes.h"

#include <algorithm>
#include <system_error>

namespace War3Map::Plugins {
namespace {
Diagnostic Error(std::string code, std::string message) {
    return Diagnostic{DiagnosticSeverity::Error, "Plugins", std::move(code), std::move(message), std::nullopt};
}

PluginRecord Builtin(std::string_view id, std::string name, const PluginVersion& editorVersion) {
    PluginRecord record;
    record.id = std::string(id);
    record.name = std::move(name);
    record.version = FormatPluginVersion(editorVersion);
    record.publisher = "Audastra";
    record.location = PluginLocation::Builtin;
    // 作者关掉入口的内置插件记为未启用；它的数据通路照常工作（PluginEntries.h）。
    record.state = PluginEntriesDisabledByUser(id) ? PluginState::Disabled : PluginState::Active;
    return record;
}

PluginRecord ReadCandidate(PluginLocation location, const std::filesystem::path& root, const PluginCatalogOptions& options) {
    PluginRecord record;
    record.location = location;
    record.root = root;
    record.id = IO::PathUtf8(root.filename());
    const auto bytes = IO::ReadFileBytes(root / IO::PathFromUtf8(kManifestFileName), kManifestMaxBytes);
    if (!bytes.Succeeded() || !bytes.value) {
        record.state = PluginState::Invalid;
        record.diagnostics = bytes.diagnostics;
        if (record.diagnostics.empty()) record.diagnostics.push_back(Error("PLUGIN_MANIFEST_READ", "无法读取插件清单。"));
        return record;
    }
    auto manifest = ParsePluginManifest(*bytes.value);
    if (!manifest.Succeeded() || !manifest.value) {
        record.state = PluginState::Invalid;
        record.diagnostics = std::move(manifest.diagnostics);
        return record;
    }
    record.name = manifest.value->name;
    record.version = FormatPluginVersion(manifest.value->version);
    record.publisher = manifest.value->publisher;
    if (manifest.value->id != record.id) {
        record.state = PluginState::Invalid;
        record.diagnostics.push_back(Error("PLUGIN_FOLDER_MISMATCH",
            "插件目录名“" + record.id + "”与清单 id“" + manifest.value->id + "”不一致。"));
        return record;
    }
    if (location != PluginLocation::Installed && !manifest.value->legacy.Empty()) {
        record.state = PluginState::Invalid;
        record.diagnostics.push_back(Error("PLUGIN_LEGACY_NOT_ALLOWED", "只有随编辑器发布的插件可以声明 legacy。"));
        return record;
    }
    if (!Satisfies(manifest.value->api, kPluginApiVersion)) {
        record.state = PluginState::Incompatible;
        record.diagnostics.push_back(Error("PLUGIN_API_INCOMPATIBLE",
            "插件要求接口 " + manifest.value->api.text + "，编辑器提供 " + FormatPluginVersion(kPluginApiVersion) + "。"));
    } else if (manifest.value->editor && !Satisfies(*manifest.value->editor, options.editorVersion)) {
        record.state = PluginState::Incompatible;
        record.diagnostics.push_back(Error("PLUGIN_EDITOR_INCOMPATIBLE",
            "插件要求编辑器 " + manifest.value->editor->text + "，当前是 " + FormatPluginVersion(options.editorVersion) + "。"));
    } else if (options.safeMode) {
        record.state = PluginState::SafeMode;
    } else if (std::find(options.enabled.begin(), options.enabled.end(), record.id) == options.enabled.end()) {
        record.state = PluginState::Disabled;
    } else {
        record.state = PluginState::NotLoaded;
    }
    record.manifest = std::move(*manifest.value);
    return record;
}
} // namespace

std::string_view PluginLocationName(PluginLocation location) {
    switch (location) {
    case PluginLocation::Builtin: return "builtin";
    case PluginLocation::Installed: return "installed";
    case PluginLocation::User: return "user";
    }
    return {};
}

std::string_view PluginStateName(PluginState state) {
    switch (state) {
    case PluginState::Active: return "active";
    case PluginState::NotLoaded: return "not_loaded";
    case PluginState::Disabled: return "disabled";
    case PluginState::SafeMode: return "safe_mode";
    case PluginState::Incompatible: return "incompatible";
    case PluginState::Invalid: return "invalid";
    case PluginState::Duplicate: return "duplicate";
    }
    return {};
}

std::vector<PluginRecord> BuiltinPluginRecords(const PluginVersion& editorVersion) {
    std::vector<PluginRecord> records;
    records.push_back(Builtin(kCorePluginId, "Audastra", editorVersion));
    // 构建没带的内置插件不列（编译关闭的 WarVK 不存在，不是"未启用"）。
    if (PluginPresent(kWarVKPluginId)) records.push_back(Builtin(kWarVKPluginId, "WarVK", editorVersion));
    return records;
}

std::vector<PluginRecord> ScanPluginCatalog(const PluginCatalogOptions& options) {
    auto records = BuiltinPluginRecords(options.editorVersion);
    const auto taken = [&](std::string_view id) {
        return std::any_of(records.begin(), records.end(), [&](const PluginRecord& record) {
            return record.id == id && record.state != PluginState::Invalid && record.state != PluginState::Duplicate;
        });
    };
    std::size_t found = 0;
    for (const auto& [location, root] : options.roots) {
        std::error_code error;
        if (root.empty() || !std::filesystem::is_directory(root, error)) continue;
        std::vector<std::filesystem::path> folders;
        for (std::filesystem::directory_iterator item(root, std::filesystem::directory_options::skip_permission_denied, error), end;
             !error && item != end; item.increment(error)) {
            std::error_code typeError;
            if (item->is_directory(typeError) && !typeError) folders.push_back(item->path());
        }
        std::sort(folders.begin(), folders.end());
        for (const auto& folder : folders) {
            if (found >= options.maxPlugins) break;
            std::error_code existsError;
            if (!std::filesystem::is_regular_file(folder / IO::PathFromUtf8(kManifestFileName), existsError)) continue;
            ++found;
            auto record = ReadCandidate(location, folder, options);
            if (record.state != PluginState::Invalid && taken(record.id)) {
                record.state = PluginState::Duplicate;
                record.diagnostics.push_back(Error("PLUGIN_DUPLICATE_ID", "已有同名插件“" + record.id + "”生效，此份被忽略。"));
            }
            records.push_back(std::move(record));
        }
    }
    return records;
}

std::string PluginSettingsKey(std::string_view pluginId, std::string_view key) {
    return "plugins/" + std::string(pluginId) + "/" + std::string(key);
}

} // namespace War3Map::Plugins
