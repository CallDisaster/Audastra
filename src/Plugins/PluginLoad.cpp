#include "War3MapCore/Plugins/PluginLoad.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/PluginEntries.h"

#include <algorithm>
#include <cctype>
#include <optional>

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

Result<PreparedPlugin> PrepareInstalledPluginLua(const InstalledPluginPackage& package, const PluginFolderLimits& limits) {
    // 只读 Lua 用得到的：plugin.json 和 Lua 入口所在目录（lua/）。包里的其余文件（渲染后端 DLL 等）启动时核对过，
    // 由各自的加载方再核对，这里不为跑 Lua 每个线程重读、重算一遍。
    // 登记的文件名是“/”分隔、小写；交给 Lua 的文件名只换分隔符、保留大小写（require 按原名找）。
    const auto slashed = [](std::string key) {
        std::replace(key.begin(), key.end(), '\\', '/');
        return key;
    };
    const auto lowered = [](std::string key) {
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return key;
    };
    const auto check = [&](const std::string& path, const std::string& sha) -> std::optional<Result<PreparedPlugin>> {
        const auto key = lowered(path);
        const auto found = std::find_if(package.files.begin(), package.files.end(), [&](const auto& item) { return item.first == key; });
        if (found == package.files.end() || (!found->second.empty() && found->second != sha))
            return Fail("PLUGIN_LOAD_CHANGED", "插件包 " + package.id + " 的文件在启动核对之后变了（" + path + "），请重新解压编辑器。");
        return std::nullopt;
    };
    auto manifestBytes = IO::ReadFileBytes(package.root / kManifestFileName, 1024 * 1024);
    if (!manifestBytes.Succeeded() || !manifestBytes.value) return Fail("PLUGIN_LOAD_SNAPSHOT", "读不了插件包 " + package.id + " 的 plugin.json。");
    const auto manifestSha = Sha256(*manifestBytes.value);
    if (!manifestSha.Succeeded() || !manifestSha.value) return Fail("PLUGIN_LOAD_SNAPSHOT", "算不出插件包 " + package.id + " 的 plugin.json 的摘要。");
    if (auto changed = check(std::string(kManifestFileName), *manifestSha.value)) return std::move(*changed);
    auto manifest = ParsePluginManifest(*manifestBytes.value);
    if (!manifest.Succeeded() || !manifest.value || manifest.value->id != package.id || !HasLua(*manifest.value))
        return Fail("PLUGIN_LOAD_MANIFEST", "插件包 " + package.id + " 的 plugin.json 读不出来，或者没有 Lua 入口。");
    if (auto refused = CheckPluginLocation(*manifest.value, PluginLocation::Installed); !refused.empty()) {
        Result<PreparedPlugin> result;
        result.diagnostics = std::move(refused);
        return result;
    }
    const auto& entry = std::find_if(manifest.value->runtimes.begin(), manifest.value->runtimes.end(),
        [](const PluginRuntimeDecl& runtime) { return runtime.kind == PluginRuntimeDecl::Kind::Lua; })->entry;
    auto folder = slashed(entry);
    folder = folder.find('/') == std::string::npos ? std::string{} : folder.substr(0, folder.rfind('/') + 1);
    if (folder.empty()) return Fail("PLUGIN_LOAD_MANIFEST", "插件包 " + package.id + " 的 Lua 入口要放在子目录里（例如 lua/main.lua）。");
    auto snapshot = ReadPluginFolderSnapshot(package.root / std::filesystem::path(folder), limits);
    if (!snapshot.Succeeded() || !snapshot.value) {
        Result<PreparedPlugin> result;
        result.diagnostics = std::move(snapshot.diagnostics);
        if (result.diagnostics.empty())
            result.diagnostics.push_back({DiagnosticSeverity::Error, "Plugins", "PLUGIN_LOAD_SNAPSHOT",
                "读不了插件包 " + package.id + " 的 " + folder + " 目录。", std::nullopt});
        return result;
    }
    // 这个目录下的文件要和启动时登记的一一对上（安装清单核对过的 SHA-256；开发构建没有 SHA，只核对有哪些文件）。
    std::size_t seen = 0;
    for (const auto& file : snapshot.value->listing) {
        if (auto changed = check(folder + slashed(file.relative), file.sha256)) return std::move(*changed);
        ++seen;
    }
    const auto registered = std::count_if(package.files.begin(), package.files.end(),
        [&, prefix = lowered(folder)](const auto& item) { return item.first.starts_with(prefix); });
    if (seen != static_cast<std::size_t>(registered))
        return Fail("PLUGIN_LOAD_CHANGED", "插件包 " + package.id + " 的 " + folder + " 少了文件，请重新解压编辑器。");
    PreparedPlugin prepared;
    prepared.manifest = std::move(*manifest.value);
    prepared.fingerprint = *manifestSha.value;
    for (auto& [path, bytes] : snapshot.value->files) prepared.files.emplace(folder + slashed(path), std::move(bytes));
    return Result<PreparedPlugin>::Success(std::move(prepared));
}

Result<PreparedPlugin> PreparePluginLoad(const PluginRecord& record, const PluginGrant* grant, const PluginFolderLimits& limits) {
    if (!IsLoadableLuaPlugin(record))
        return Fail("PLUGIN_LOAD_STATE", "插件 " + record.id + " 不是已确认的用户目录 Lua 插件，不加载。");
    if (record.location == PluginLocation::Installed) {
        const auto package = FindInstalledPluginPackage(record.id);
        if (!package) return Fail("PLUGIN_LOAD_STATE", "插件包 " + record.id + " 没有登记。");
        return PrepareInstalledPluginLua(*package, limits);
    }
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
