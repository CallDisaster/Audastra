#include "War3MapCore/Plugins/PluginLoad.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/PluginEntries.h"

#include <algorithm>
#include <cctype>

namespace War3Map::Plugins {
namespace {

Result<PreparedPlugin> Fail(std::string code, std::string message) {
    return Result<PreparedPlugin>::Failure("Plugins", std::move(code), std::move(message));
}

bool HasLua(const PluginManifest& manifest) {
    return std::any_of(manifest.runtimes.begin(), manifest.runtimes.end(),
        [](const PluginRuntimeDecl& runtime) { return runtime.kind == PluginRuntimeDecl::Kind::Lua; });
}

} // namespace

bool IsLoadableLuaPlugin(const PluginRecord& record) noexcept {
    if (!record.manifest || !HasLua(*record.manifest)) return false;
    if (record.location == PluginLocation::User) return record.state == PluginState::NotLoaded;
    return record.location == PluginLocation::Installed && IsOfficialPlugin(record.id)
        && (record.state == PluginState::Active || PluginLuaDataOnly(record));
}

bool PluginLuaDataOnly(const PluginRecord& record) noexcept {
    return record.location == PluginLocation::Installed && IsOfficialPlugin(record.id)
        && (record.state == PluginState::Disabled || record.state == PluginState::SafeMode || record.state == PluginState::AutoDisabled);
}

Result<PreparedPlugin> PreparePluginLoad(const PluginRecord& record, const PluginGrant* grant, const PluginFolderLimits& limits) {
    if (!IsLoadableLuaPlugin(record))
        return Fail("PLUGIN_LOAD_STATE", "插件 " + record.id + " 不是已确认的用户目录 Lua 插件，不加载。");
    auto snapshot = ReadPluginFolderSnapshot(record.root, limits);
    if (!snapshot.Succeeded() || !snapshot.value) {
        Result<PreparedPlugin> result;
        result.diagnostics = std::move(snapshot.diagnostics);
        if (result.diagnostics.empty())
            result.diagnostics.push_back({DiagnosticSeverity::Error, "Plugins", "PLUGIN_LOAD_SNAPSHOT",
                "读不了插件 " + record.id + " 的目录。", std::nullopt});
        return result;
    }
    const bool installed = record.location == PluginLocation::Installed;
    if (installed) {
        // 官方插件包：快照里的文件要和启动时登记的一一对上（安装清单核对过的 SHA-256；开发构建没有 SHA，只核对有哪些文件）。
        const auto package = FindInstalledPluginPackage(record.id);
        if (!package) return Fail("PLUGIN_LOAD_STATE", "插件包 " + record.id + " 没有登记。");
        std::vector<std::string> seen;
        for (const auto& file : snapshot.value->listing) {
            auto key = file.relative;
            std::replace(key.begin(), key.end(), '\\', '/');
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            const auto found = std::find_if(package->files.begin(), package->files.end(), [&](const auto& item) { return item.first == key; });
            if (found == package->files.end() || (!found->second.empty() && found->second != file.sha256))
                return Fail("PLUGIN_LOAD_CHANGED", "插件包 " + record.id + " 的文件在启动核对之后变了（" + file.relative + "），请重新解压编辑器。");
            seen.push_back(key);
        }
        if (seen.size() != package->files.size())
            return Fail("PLUGIN_LOAD_CHANGED", "插件包 " + record.id + " 少了文件，请重新解压编辑器。");
    } else if (snapshot.value->fingerprint.sha256 != record.fingerprint) {
        // a) 快照的指纹必须和扫描时的一致：扫描到加载之间目录被换掉，就当没确认过。
        return Fail("PLUGIN_LOAD_CHANGED", "插件 " + record.id + " 的文件在确认之后变了，需要在插件页重新确认。");
    }
    const auto manifestBytes = snapshot.value->files.find(std::string(kManifestFileName));
    if (manifestBytes == snapshot.value->files.end())
        return Fail("PLUGIN_LOAD_MANIFEST", "插件 " + record.id + " 的快照里没有 plugin.json。");
    auto manifest = ParsePluginManifest(manifestBytes->second);
    if (!manifest.Succeeded() || !manifest.value)
        return Fail("PLUGIN_LOAD_MANIFEST", "插件 " + record.id + " 的 plugin.json 读不出来。");
    if (manifest.value->id != record.id || !HasLua(*manifest.value))
        return Fail("PLUGIN_LOAD_MANIFEST", "插件 " + record.id + " 的清单和扫描时不同。");
    if (auto refused = CheckPluginLocation(*manifest.value, record.location); !refused.empty()) {
        Result<PreparedPlugin> result;
        result.diagnostics = std::move(refused);
        return result;
    }
    if (!installed)
        if (const auto mismatch = GrantMismatch(grant, record.id, snapshot.value->fingerprint.sha256, IO::PathUtf8(record.root),
                manifest.value->permissions))
            return Fail("PLUGIN_LOAD_GRANT", "插件 " + record.id + "：" + *mismatch);
    PreparedPlugin prepared;
    prepared.manifest = std::move(*manifest.value);
    prepared.fingerprint = snapshot.value->fingerprint.sha256;
    for (auto& [path, bytes] : snapshot.value->files) prepared.files.emplace(path, std::move(bytes));
    return Result<PreparedPlugin>::Success(std::move(prepared));
}

} // namespace War3Map::Plugins
