// 插件入口开关：进程级状态，启动时设一次，之后只读。
#include "War3MapCore/PluginEntries.h"

#include "War3MapCore/ProductFeatures.h"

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

bool PluginEntriesBuilt(std::string_view pluginId) noexcept {
    if (pluginId == kCorePluginId) return true;
    if (pluginId == kWarVKPluginId) return WarVKFeaturesShown();
    return false;
}

bool PluginEntriesShown(std::string_view pluginId) {
    return PluginEntriesBuilt(pluginId) && !PluginEntriesDisabledByUser(pluginId) && !PluginEntriesSuspended(pluginId);
}

PluginPresence PluginPresenceOf(std::string_view pluginId) {
    if (!PluginPresent(pluginId)) return PluginPresence::Absent;
    return PluginEntriesDisabledByUser(pluginId) || PluginEntriesSuspended(pluginId) ? PluginPresence::Disabled : PluginPresence::Enabled;
}

bool IsOfficialPlugin(std::string_view pluginId) noexcept {
    constexpr std::string_view kOfficial[]{kWarVKPluginId};
    return std::find(std::begin(kOfficial), std::end(kOfficial), pluginId) != std::end(kOfficial);
}

std::string PluginMention(std::string_view pluginId) {
    if (IsOfficialPlugin(pluginId)) return "预览版插件";
    return "插件“" + std::string(pluginId) + "”";
}

std::string PluginAbsentAdvice(std::string_view pluginId, bool installed) {
    if (IsOfficialPlugin(pluginId))
        return "请用最新的预览版打开这张图保存一次（会把插件的脚本段缓存写进地图），之后本版本就能保存。";
    const auto id = std::string(pluginId);
    if (installed) return "请到 设置 → 插件 启用“" + id + "”（或更新到兼容的版本）后再保存。";
    return "请装上插件“" + id + "”后再保存，或在装着它的编辑器里保存一次。";
}

std::string PluginRefreshAdvice(std::string_view pluginId, bool installed) {
    if (IsOfficialPlugin(pluginId)) return "要更新，请用最新的预览版打开这张图保存一次。";
    const auto id = std::string(pluginId);
    if (installed) return "要更新，请到 设置 → 插件 启用“" + id + "”后保存一次。";
    return "要更新，请在装着插件“" + id + "”的编辑器里保存一次。";
}

bool PluginPresent(std::string_view pluginId) noexcept {
    // 内置插件随构建：带了入口就带了它的数据通路。外部插件包要到 P3 才有。
    return PluginEntriesBuilt(pluginId);
}

} // namespace War3Map::Plugins
