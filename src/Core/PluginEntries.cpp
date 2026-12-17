// 插件入口开关：进程级状态，启动时设一次，之后只读。
#include "War3MapCore/PluginEntries.h"

#include <algorithm>
#include <iterator>
#include <functional>
#include <mutex>

namespace War3Map::Plugins {
namespace {
std::mutex& StateMutex() {
    static std::mutex mutex;
    return mutex;
}

std::vector<std::string>& DisabledIds() {
    static std::vector<std::string> ids;
    return ids;
}

std::vector<std::string>& SuspendedIds() {
    static std::vector<std::string> ids;
    return ids;
}

std::vector<std::string>& ScannedIds() {
    static std::vector<std::string> ids;
    return ids;
}

struct InstalledState {
    InstalledPluginPackages registered;
    bool committed = false;
};
InstalledState& Installed() {
    static InstalledState state;
    return state;
}

void Normalize(std::vector<std::string>& pluginIds) {
    std::erase(pluginIds, std::string(kCorePluginId));
    std::sort(pluginIds.begin(), pluginIds.end());
    pluginIds.erase(std::unique(pluginIds.begin(), pluginIds.end()), pluginIds.end());
}

bool Contains(const std::vector<std::string>& ids, std::string_view pluginId) {
    return std::binary_search(ids.begin(), ids.end(), pluginId, std::less<>{});
}
} // namespace

void SetDisabledPluginEntries(std::vector<std::string> pluginIds) {
    Normalize(pluginIds);
    const std::lock_guard lock(StateMutex());
    DisabledIds() = std::move(pluginIds);
}

void SetSuspendedPluginEntries(std::vector<std::string> pluginIds) {
    Normalize(pluginIds);
    const std::lock_guard lock(StateMutex());
    SuspendedIds() = std::move(pluginIds);
}

void SetScannedPlugins(std::vector<std::string> pluginIds) {
    std::sort(pluginIds.begin(), pluginIds.end());
    pluginIds.erase(std::unique(pluginIds.begin(), pluginIds.end()), pluginIds.end());
    const std::lock_guard lock(StateMutex());
    ScannedIds() = std::move(pluginIds);
}

bool PluginScanned(std::string_view pluginId) {
    const std::lock_guard lock(StateMutex());
    return Contains(ScannedIds(), pluginId);
}

bool PluginEntriesSuspended(std::string_view pluginId) {
    const std::lock_guard lock(StateMutex());
    return Contains(SuspendedIds(), pluginId);
}

std::vector<std::string> DisabledPluginEntries() {
    const std::lock_guard lock(StateMutex());
    return DisabledIds();
}

bool PluginEntriesDisabledByUser(std::string_view pluginId) {
    const std::lock_guard lock(StateMutex());
    return Contains(DisabledIds(), pluginId);
}

bool CommitInstalledPluginPackages(InstalledPluginPackages registered) {
    const std::lock_guard lock(StateMutex());
    auto& state = Installed();
    if (state.committed) return false;
    state.registered = std::move(registered);
    state.committed = true;
    return true;
}

void SetInstalledPluginPackagesForTesting(InstalledPluginPackages registered) {
    const std::lock_guard lock(StateMutex());
    Installed().registered = std::move(registered);
}

std::optional<InstalledPluginPackage> FindInstalledPluginPackage(std::string_view pluginId) {
    const std::lock_guard lock(StateMutex());
    for (const auto& package : Installed().registered.packages)
        if (package.id == pluginId) return package;
    return std::nullopt;
}

InstalledPluginPackages RegisteredInstalledPluginPackages() {
    const std::lock_guard lock(StateMutex());
    return Installed().registered;
}

bool PluginEntriesBuilt(std::string_view pluginId) noexcept {
    if (pluginId == kCorePluginId) return true;
    // 只有官方插件会登记进来（第三方插件包本版本不加载）。
    const std::lock_guard lock(StateMutex());
    const auto& packages = Installed().registered.packages;
    return std::any_of(packages.begin(), packages.end(), [&](const InstalledPluginPackage& package) { return package.id == pluginId; });
}

bool PluginEntriesShown(std::string_view pluginId) {
    return PluginEntriesBuilt(pluginId) && !PluginEntriesDisabledByUser(pluginId) && !PluginEntriesSuspended(pluginId);
}

PluginPresence PluginPresenceOf(std::string_view pluginId) {
    if (!PluginPresent(pluginId)) return PluginPresence::Absent;
    return PluginEntriesDisabledByUser(pluginId) || PluginEntriesSuspended(pluginId) ? PluginPresence::Disabled : PluginPresence::Enabled;
}

bool IsOfficialPlugin(std::string_view pluginId) noexcept {
    return std::find(std::begin(kOfficialPluginIds), std::end(kOfficialPluginIds), pluginId) != std::end(kOfficialPluginIds);
}

std::string PluginMention(std::string_view pluginId) {
    if (pluginId == kWarVKPluginId) return "插件“WarVK”";
    return "插件“" + std::string(pluginId) + "”";
}

std::string PluginAbsentAdvice(std::string_view pluginId, bool installed) {
    const auto id = std::string(pluginId);
    if (IsOfficialPlugin(pluginId))
        return "它随编辑器发布：请把程序目录下的 plugins\\" + id + " 放回去（重新解压同版本的便携包即可）后再保存，"
               "或在带着它的编辑器里保存一次（会把它的脚本段缓存写进地图），之后不带它也能保存。";
    if (installed) return "请到 设置 → 插件 启用“" + id + "”（或更新到兼容的版本）后再保存。";
    return "请装上插件“" + id + "”后再保存，或在装着它的编辑器里保存一次。";
}

std::string PluginRefreshAdvice(std::string_view pluginId, bool installed) {
    if (IsOfficialPlugin(pluginId)) return "要更新，请在带着它的编辑器里保存一次。";
    const auto id = std::string(pluginId);
    if (installed) return "要更新，请到 设置 → 插件 启用“" + id + "”后保存一次。";
    return "要更新，请在装着插件“" + id + "”的编辑器里保存一次。";
}

namespace {
std::vector<std::string>& LoadedThirdParty() {
    static std::vector<std::string> ids;
    return ids;
}
} // namespace

void SetLoadedThirdPartyPlugins(std::vector<std::string> pluginIds) {
    Normalize(pluginIds);
    const std::lock_guard lock(StateMutex());
    LoadedThirdParty() = std::move(pluginIds);
}

namespace {
std::vector<PluginAssetCheck>& LoadedAssetChecks() {
    static std::vector<PluginAssetCheck> checks;
    return checks;
}
} // namespace

void SetLoadedPluginAssetChecks(std::vector<PluginAssetCheck> checks) {
    const std::lock_guard lock(StateMutex());
    LoadedAssetChecks() = std::move(checks);
}

std::vector<Diagnostic> PluginAssetCheckFindings(std::string_view condition, std::string_view path) {
    std::vector<PluginAssetCheck> rules;
    for (const auto& package : RegisteredInstalledPluginPackages().packages)
        if (PluginEntriesShown(package.id))
            for (const auto& check : package.assetChecks) rules.push_back({package.id, check});
    {
        const std::lock_guard lock(StateMutex());
        rules.insert(rules.end(), LoadedAssetChecks().begin(), LoadedAssetChecks().end());
    }
    std::vector<Diagnostic> findings;
    for (const auto& [pluginId, check] : rules) {
        if (check.condition != condition) continue;
        std::string message;
        for (std::size_t at = 0; at < check.message.size();) {
            if (check.message.compare(at, 6, "{path}") == 0) { message += path; at += 6; }
            else message += check.message[at++];
        }
        findings.push_back({check.warning ? DiagnosticSeverity::Warning : DiagnosticSeverity::Info, "plugin:" + pluginId + "/Assets",
            check.code, std::move(message), OriginSpan{std::filesystem::path(std::u8string(path.begin(), path.end())), 0, 0, {}}});
    }
    return findings;
}

bool PluginPresent(std::string_view pluginId) noexcept {
    // 官方插件包在（启动时登记、核对通过）就带了它的数据通路；停用只关入口。
    if (PluginEntriesBuilt(pluginId)) return true;
    const std::lock_guard lock(StateMutex());
    return Contains(LoadedThirdParty(), pluginId);
}

} // namespace War3Map::Plugins
