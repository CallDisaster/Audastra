#include "War3MapCore/Plugins/OfficialLua.h"

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginLoad.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace War3Map::Plugins {
namespace {

std::mutex gTestingMutex;
std::map<std::string, OfficialLuaPackage, std::less<>> gTesting;
// 登记变了（测试换包、重新登记）就加一；各线程留的宿主代数不对就丢掉重建。
std::atomic<std::uint64_t> gGeneration{1};

struct CachedHost {
    std::uint64_t generation = 0;
    std::unique_ptr<PluginLuaHost> host;
};
thread_local std::map<std::string, CachedHost, std::less<>> tHosts;

Result<std::unique_ptr<PluginLuaHost>> LoadHost(std::string_view pluginId) {
    using Output = Result<std::unique_ptr<PluginLuaHost>>;
    PluginLuaLoad load;
    bool testing = false;
    {
        std::lock_guard lock(gTestingMutex);
        if (const auto found = gTesting.find(pluginId); found != gTesting.end()) {
            load.manifest = found->second.manifest;
            load.files = found->second.files;
            testing = true;
        }
    }
    if (!testing) {
        const auto package = IsOfficialPlugin(pluginId) ? FindInstalledPluginPackage(pluginId) : std::nullopt;
        if (!package)
            return Output::Failure("Plugins", "PLUGIN_OFFICIAL_LUA_ABSENT", "插件包 " + std::string(pluginId) + " 没有装或者装坏了。");
        auto prepared = PrepareInstalledPluginLua(*package);
        if (!prepared.Succeeded() || !prepared.value) return {std::nullopt, std::move(prepared.diagnostics)};
        load.manifest = std::move(prepared.value->manifest);
        load.files = std::move(prepared.value->files);
    }
    return PluginLuaHost::Load(std::move(load));
}

} // namespace

Result<std::string> CallOfficialLua(std::string_view pluginId, std::string_view handler, std::string_view inputJson) {
    const auto generation = gGeneration.load();
    auto found = tHosts.find(pluginId);
    if (found != tHosts.end() && (found->second.generation != generation || !found->second.host)) {
        tHosts.erase(found);
        found = tHosts.end();
    }
    if (found == tHosts.end()) {
        auto loaded = LoadHost(pluginId);
        if (!loaded.Succeeded() || !loaded.value || !*loaded.value) return {std::nullopt, std::move(loaded.diagnostics)};
        found = tHosts.emplace(std::string(pluginId), CachedHost{generation, std::move(*loaded.value)}).first;
    }
    auto& host = *found->second.host;
    if (!host.HasHandler(handler))
        return Result<std::string>::Failure("Plugins", "PLUGIN_OFFICIAL_LUA_HANDLER",
            "插件包 " + std::string(pluginId) + " 的 Lua 没有处理函数 " + std::string(handler) + "。");
    auto result = host.CallHandler(handler, inputJson);
    // 出过错的状态不再信：报错、超时、超内存之后丢掉，下次重建。
    if (!result.Succeeded()) tHosts.erase(std::string(pluginId));
    return result;
}

std::optional<OfficialLuaMemory> OfficialLuaMemoryOf(std::string_view pluginId) {
    const auto found = tHosts.find(pluginId);
    if (found == tHosts.end() || !found->second.host || found->second.generation != gGeneration.load()) return std::nullopt;
    return OfficialLuaMemory{found->second.host->MemoryUsed(), found->second.host->MemoryPeak()};
}

void ResetOfficialLuaHosts() noexcept { gGeneration.fetch_add(1); }

void SetOfficialLuaPackageForTesting(std::string_view pluginId, std::optional<OfficialLuaPackage> package) {
    {
        std::lock_guard lock(gTestingMutex);
        if (package) gTesting.insert_or_assign(std::string(pluginId), std::move(*package));
        else if (const auto found = gTesting.find(pluginId); found != gTesting.end()) gTesting.erase(found);
    }
    ResetOfficialLuaHosts();
}

} // namespace War3Map::Plugins
