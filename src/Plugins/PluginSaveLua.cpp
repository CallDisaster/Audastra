#include "War3MapCore/Plugins/PluginSaveLua.h"

#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/Plugins/PluginState.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <utility>

namespace War3Map::Plugins {
namespace {

std::atomic<std::shared_ptr<const PluginSavePackages>>& Loaded() {
    static std::atomic<std::shared_ptr<const PluginSavePackages>> packages;
    return packages;
}

// 保存在后台跑，界面不等它，处理函数可以比界面上的调用用得久一些。
PluginLuaLimits SaveLimits() {
    PluginLuaLimits limits;
    limits.callInstructions = 100'000'000;
    limits.callTimeout = std::chrono::milliseconds(10000);
    return limits;
}

Result<std::unique_ptr<PluginLuaHost>> NewState(const PluginSavePackage& package, PluginLuaServices services) {
    PluginLuaLoad load;
    load.manifest = package.manifest;
    load.files = package.files;
    load.limits = SaveLimits();
    load.services = std::move(services);
    // 状态区每次都是新的空表：保存在后台跑，不能改到界面上那张；结果也不能随编辑器这次打开以来做过什么而变。
    load.services.state = std::make_shared<PluginStateTable>();
    load.services.log = [id = package.manifest.id](PluginLogLevel level, std::string_view text) {
        const auto line = id + "（保存）：" + std::string(text);
        if (level == PluginLogLevel::Info) RunLog::Info("插件", line);
        else RunLog::Warning("插件", line);
    };
    return PluginLuaHost::Load(std::move(load));
}

} // namespace

void SetLoadedPluginSavePackages(PluginSavePackages packages) {
    Loaded().store(std::make_shared<const PluginSavePackages>(std::move(packages)));
}

std::shared_ptr<const PluginSavePackages> LoadedPluginSavePackages() {
    if (auto packages = Loaded().load()) return packages;
    static const auto empty = std::make_shared<const PluginSavePackages>();
    return empty;
}

Result<std::string> CallPluginSaveLua(const PluginSavePackage& package, std::string_view handler, std::string_view inputJson,
    PluginLuaServices services) {
    auto state = NewState(package, std::move(services));
    if (!state.Succeeded() || !state.value) return {std::nullopt, std::move(state.diagnostics)};
    return (*state.value)->CallHandler(handler, inputJson);
}

Result<std::string> CallPluginSaveLuaTwice(const PluginSavePackage& package, std::string_view handler, std::string_view inputJson) {
    // 两个状态同时留着：地址不同，字符串哈希的种子也就不同，靠 pairs 顺序或对象地址写出来的内容才比得出来。
    auto first = NewState(package, {});
    if (!first.Succeeded() || !first.value) return {std::nullopt, std::move(first.diagnostics)};
    auto second = NewState(package, {});
    if (!second.Succeeded() || !second.value) return {std::nullopt, std::move(second.diagnostics)};
    auto result = (*first.value)->CallHandler(handler, inputJson);
    if (!result.Succeeded() || !result.value) return result;
    const auto again = (*second.value)->CallHandler(handler, inputJson);
    if (!again.Succeeded() || !again.value) return again;
    if (*result.value != *again.value)
        return Result<std::string>::Failure("Plugins", "PLUGIN_SECTION_NONDETERMINISTIC",
            "处理函数“" + std::string(handler) + "”对同样的输入两次给出了不同的结果，多半是按 pairs 的顺序写出来的；先把键排好序再写。");
    return result;
}

} // namespace War3Map::Plugins
