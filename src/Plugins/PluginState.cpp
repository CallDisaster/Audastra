#include "War3MapCore/Plugins/PluginState.h"

#include <nlohmann/json.hpp>

#include <map>
#include <mutex>

namespace War3Map::Plugins {
namespace {

struct Store {
    std::mutex mutex;
    std::map<std::string, std::map<std::string, std::string, std::less<>>, std::less<>> values;
    std::map<std::string, std::uint64_t, std::less<>> revisions;
    PluginStateListener listener;
};

Store& TheStore() {
    static Store store;
    return store;
}

Status Fail(std::string code, std::string message) {
    return Status::Failure("Plugins", std::move(code), std::move(message));
}

void Notify(std::string_view pluginId, std::string_view key) {
    PluginStateListener listener;
    {
        auto& store = TheStore();
        const std::lock_guard lock(store.mutex);
        listener = store.listener;
    }
    if (listener) listener(pluginId, key);
}

} // namespace

bool IsPluginStateKey(std::string_view key) noexcept {
    if (key.empty() || key.size() > kPluginStateMaxKeyBytes || key.front() == '.' || key.back() == '.') return false;
    char previous = 0;
    for (const char c : key) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok || (c == '.' && previous == '.')) return false;
        previous = c;
    }
    return true;
}

std::optional<std::string> PluginStateGet(std::string_view pluginId, std::string_view key) {
    auto& store = TheStore();
    const std::lock_guard lock(store.mutex);
    const auto plugin = store.values.find(pluginId);
    if (plugin == store.values.end()) return std::nullopt;
    const auto found = plugin->second.find(key);
    if (found == plugin->second.end()) return std::nullopt;
    return found->second;
}

Status PluginStateSet(std::string_view pluginId, std::string_view key, std::string_view valueJson) {
    if (!IsPluginStateKey(key)) return Fail("PLUGIN_STATE_KEY", "状态区的键“" + std::string(key) + "”不合法。");
    if (valueJson.size() > kPluginStateMaxValueBytes)
        return Fail("PLUGIN_STATE_TOO_LARGE", "状态区的一个值最多 16 KiB（键“" + std::string(key) + "”）。");
    const auto parsed = nlohmann::json::parse(valueJson, nullptr, false);
    if (parsed.is_discarded()) return Fail("PLUGIN_STATE_VALUE", "状态区的值要是 JSON（键“" + std::string(key) + "”）。");
    {
        auto& store = TheStore();
        const std::lock_guard lock(store.mutex);
        auto& values = store.values[std::string(pluginId)];
        if (parsed.is_null()) {
            const auto found = values.find(key);
            if (found == values.end()) return Status::Ok();
            values.erase(found);
        } else {
            const auto found = values.find(key);
            if (found == values.end() && values.size() >= kPluginStateMaxKeys)
                return Fail("PLUGIN_STATE_TOO_MANY", "状态区最多 256 个键。");
            if (found != values.end() && found->second == valueJson) return Status::Ok();  // 没变，修订号不动
            values[std::string(key)] = std::string(valueJson);
        }
        ++store.revisions[std::string(pluginId)];
    }
    Notify(pluginId, key);
    return Status::Ok();
}

std::uint64_t PluginRevision(std::string_view pluginId) {
    auto& store = TheStore();
    const std::lock_guard lock(store.mutex);
    const auto found = store.revisions.find(pluginId);
    return found == store.revisions.end() ? 0 : found->second;
}

void BumpPluginRevision(std::string_view pluginId) {
    {
        auto& store = TheStore();
        const std::lock_guard lock(store.mutex);
        ++store.revisions[std::string(pluginId)];
    }
    Notify(pluginId, {});
}

void SetPluginStateListener(PluginStateListener listener) {
    auto& store = TheStore();
    const std::lock_guard lock(store.mutex);
    store.listener = std::move(listener);
}

void ClearPluginStateForTesting() {
    auto& store = TheStore();
    const std::lock_guard lock(store.mutex);
    store.values.clear();
    store.revisions.clear();
}

} // namespace War3Map::Plugins
