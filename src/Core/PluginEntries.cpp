// 插件入口开关：进程级状态，启动时设一次，之后只读。
#include "War3MapCore/PluginEntries.h"

#include "War3MapCore/ProductFeatures.h"

#include <algorithm>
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
} // namespace

void SetDisabledPluginEntries(std::vector<std::string> pluginIds) {
    std::erase(pluginIds, std::string(kCorePluginId));
    std::sort(pluginIds.begin(), pluginIds.end());
    pluginIds.erase(std::unique(pluginIds.begin(), pluginIds.end()), pluginIds.end());
    const std::lock_guard lock(StateMutex());
    DisabledIds() = std::move(pluginIds);
}

std::vector<std::string> DisabledPluginEntries() {
    const std::lock_guard lock(StateMutex());
    return DisabledIds();
}

bool PluginEntriesDisabledByUser(std::string_view pluginId) {
    const std::lock_guard lock(StateMutex());
    const auto& ids = DisabledIds();
    return std::binary_search(ids.begin(), ids.end(), pluginId, std::less<>{});
}

bool PluginEntriesBuilt(std::string_view pluginId) noexcept {
    if (pluginId == kCorePluginId) return true;
    if (pluginId == kWarVKPluginId) return WarVKFeaturesShown();
    return false;
}

bool PluginEntriesShown(std::string_view pluginId) {
    return PluginEntriesBuilt(pluginId) && !PluginEntriesDisabledByUser(pluginId);
}

PluginPresence PluginPresenceOf(std::string_view pluginId) {
    if (!PluginPresent(pluginId)) return PluginPresence::Absent;
    return PluginEntriesDisabledByUser(pluginId) ? PluginPresence::Disabled : PluginPresence::Enabled;
}

bool PluginPresent(std::string_view pluginId) noexcept {
    // 内置插件随构建：带了入口就带了它的数据通路。外部插件包要到 P3 才有。
    return PluginEntriesBuilt(pluginId);
}

} // namespace War3Map::Plugins
