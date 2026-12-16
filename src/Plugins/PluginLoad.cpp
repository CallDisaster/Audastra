#include "War3MapCore/Plugins/PluginLoad.h"

#include "War3MapCore/IO/FileBytes.h"

#include <algorithm>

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
    return record.location == PluginLocation::User && record.state == PluginState::NotLoaded && record.manifest
        && HasLua(*record.manifest);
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
    // a) 快照的指纹必须和扫描时的一致：扫描到加载之间目录被换掉，就当没确认过。
    if (snapshot.value->fingerprint.sha256 != record.fingerprint)
        return Fail("PLUGIN_LOAD_CHANGED", "插件 " + record.id + " 的文件在确认之后变了，需要在插件页重新确认。");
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
