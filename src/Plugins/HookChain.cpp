#include "War3MapCore/Plugins/HookChain.h"

#include "War3MapCore/Plugins/ServiceTable.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>

namespace War3Map::Plugins {

bool HookRunsBefore(const HookInfo& a, const HookInfo& b) {
    if (a.priority != b.priority) return a.priority > b.priority;
    return a.pluginId < b.pluginId;
}

std::vector<HookConflict> FindHookConflicts(std::span<const HookInfo> declared, std::span<const std::string> observedReplacers) {
    std::vector<std::string> targets;
    for (const auto& hook : declared)
        if (std::find(targets.begin(), targets.end(), hook.target) == targets.end()) targets.push_back(hook.target);
    std::sort(targets.begin(), targets.end());
    std::vector<HookConflict> conflicts;
    for (const auto& target : targets) {
        HookConflict conflict{target, {}, {}};
        for (const auto& hook : declared) {
            if (hook.target != target) continue;
            const bool observed = std::find(observedReplacers.begin(), observedReplacers.end(), hook.pluginId) != observedReplacers.end();
            const bool replaces = hook.mode == PluginHookMode::Replace || (hook.mode == PluginHookMode::Around && observed);
            (replaces ? conflict.replacers : conflict.others).push_back(hook.pluginId);
        }
        // 一个 replace 独占一处不算冲突（它就是这一处的实现）；和别的 hook 在一起，或者两个 replace，才算。
        if (!conflict.replacers.empty() && conflict.replacers.size() + conflict.others.size() > 1) conflicts.push_back(std::move(conflict));
    }
    return conflicts;
}

std::span<const HookPointPolicy> OpenHookPoints() {
    // 0.6.0 只开 WarVK 用到、也被它和捣乱插件实测到的两处（平台设计 §11.4）。
    static const std::array<HookPointPolicy, 2> kOpen{{
        {"mapTest.prepare", {PluginHookMode::Before}, "测试准备的调用前：只往编辑器管理的测试副本和自己前缀下的环境变量里放东西", true, true},
        {"world.viewport.frame", {PluginHookMode::After}, "视口每帧提交之后，只读：探针截图、计时。这一版没有接给第三方插件", false, false},
    }};
    return kOpen;
}

std::string HookPointsJson() {
    nlohmann::ordered_json points = nlohmann::ordered_json::array();
    for (const auto& point : OpenHookPoints()) {
        nlohmann::ordered_json modes = nlohmann::ordered_json::array();
        for (const auto mode : point.modes) modes.push_back(std::string(PluginHookModeName(mode)));
        points.push_back({{"target", point.target}, {"modes", std::move(modes)}, {"note", point.note}, {"tested", point.tested},
            {"thirdParty", point.thirdParty}});
    }
    nlohmann::ordered_json root{{"format", 1}, {"editor", std::string(kHookPointsListVersion)},
        {"note", "只列这一版开放 hook 的服务和方式；没列出的都不开放，插件声明了会被判为不兼容。tested 表示发版流程里用官方插件跑过；"
                 "thirdParty 为 false 的这一版没有接给第三方插件：声明了照常加载，hook 不挂，插件日志里写明。"},
        {"points", std::move(points)}};
    return root.dump(2) + "\n";
}

Status CheckHookDeclaration(const PluginHookDecl& hook, std::string_view pluginId) {
    const auto subsystem = "plugin:" + std::string(pluginId);
    if (IsKernelReservedServiceId(hook.target))
        return Status::Failure(subsystem, "PLUGIN_HOOK_TARGET_CLOSED", "“" + hook.target + "”留在内核里，任何插件都 hook 不到。");
    const auto points = OpenHookPoints();
    const auto point = std::find_if(points.begin(), points.end(), [&](const HookPointPolicy& open) { return open.target == hook.target; });
    if (point == points.end())
        return Status::Failure(subsystem, "PLUGIN_HOOK_TARGET_CLOSED", "这一版不开放 hook “" + hook.target + "”。");
    if (std::find(point->modes.begin(), point->modes.end(), hook.mode) == point->modes.end())
        return Status::Failure(subsystem, "PLUGIN_HOOK_TARGET_CLOSED",
            "“" + hook.target + "”这一版不开放 " + std::string(PluginHookModeName(hook.mode)) + " 方式。");
    return Status::Ok();
}

} // namespace War3Map::Plugins
