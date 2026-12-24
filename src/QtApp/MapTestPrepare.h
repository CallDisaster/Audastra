#pragma once
// mapTest.prepare 挂点（平台设计 §11.4 第 1 处）：作者按测试或助手要求只准备联动测试时，先走这条 hook 链，
// 再按上下文准备测试副本。0.6.0 只开“调用前”一种（HookChain.h 的挂点清单），所以链的原实现是空的：
// hook 都跑完之后，StartMapTest 照上下文接着做。
//
// hook 能写的只有两样，都由宿主逐条核对：
//   - 环境变量：只许写自己前缀（大写插件 id 加下划线）下的键，不许改别人已写的；第三方插件还要 game.env 权限。
//   - 状态行备注：写进测试回执的状态行。

#include "War3MapCore/Plugins/HookChain.h"

#include <QString>

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace War3Map::QtApp {

struct MapTestPrepareContext {
    // 宿主给的，hook 只读。
    bool interactive = false;  // 作者自己按的测试
    bool prepareOnly = false;  // 只准备联动测试副本、不启动游戏（map_test_prepare_warvk_link）
    bool luaMap = false;       // h-lua 工程打包的 Lua 地图
    bool match = false;        // 几个游戏窗口打一局（多开测试）；写的环境变量每个窗口都有
    // hook 写的。
    std::vector<std::pair<std::wstring, std::wstring>> environment;
    std::vector<std::string> statusNotes;
};

using MapTestPrepareChain = War3Map::Plugins::HookChain<MapTestPrepareContext>;

// 环境变量前缀：大写插件 id 加下划线（warvk → WARVK_）。
[[nodiscard]] inline std::wstring PluginEnvironmentPrefix(std::string_view pluginId) {
    std::wstring prefix;
    for (const char c : pluginId) prefix.push_back(static_cast<wchar_t>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c));
    prefix.push_back(L'_');
    return prefix;
}

// 把一个“调用前”的 hook 包上宿主的核对：hook 跑完以后，新加的环境变量不在自己前缀下的去掉，改了别人已写的
// 恢复原样，各记一条问题（不挡测试）；allowEnvironment 为 false（第三方没有 game.env 权限）时新加的全部去掉。
// problem 收到 (code, message)。
template <class Problem>
[[nodiscard]] MapTestPrepareChain::Step GuardMapTestPrepareStep(std::string pluginId, bool allowEnvironment,
    MapTestPrepareChain::Step step, Problem problem) {
    return [pluginId = std::move(pluginId), allowEnvironment, step = std::move(step), problem = std::move(problem)](
               MapTestPrepareContext& context) -> War3Map::Status {
        const auto before = context.environment;
        const bool interactive = context.interactive, prepareOnly = context.prepareOnly, luaMap = context.luaMap, match = context.match;
        auto status = step(context);
        context.interactive = interactive;
        context.prepareOnly = prepareOnly;
        context.luaMap = luaMap;
        context.match = match;
        if (context.environment.size() < before.size()
            || !std::equal(before.begin(), before.end(), context.environment.begin())) {
            auto added = std::vector<std::pair<std::wstring, std::wstring>>(
                context.environment.size() > before.size() ? context.environment.begin() + static_cast<std::ptrdiff_t>(before.size())
                                                           : context.environment.end(),
                context.environment.end());
            context.environment = before;
            context.environment.insert(context.environment.end(), added.begin(), added.end());
            problem("PLUGIN_HOOK_ENV_TOUCHED", "插件“" + pluginId + "”改了别的插件写的测试环境变量，已恢复原样。");
        }
        const auto prefix = PluginEnvironmentPrefix(pluginId);
        for (auto at = context.environment.begin() + static_cast<std::ptrdiff_t>(before.size()); at != context.environment.end();) {
            if (allowEnvironment && at->first.size() > prefix.size() && at->first.starts_with(prefix)) {
                ++at;
                continue;
            }
            problem("PLUGIN_HOOK_ENV_PREFIX", allowEnvironment
                ? "插件“" + pluginId + "”写的测试环境变量不在它自己的前缀下，没有用。"
                : "插件“" + pluginId + "”没有 game.env 权限，它写的测试环境变量没有用。");
            at = context.environment.erase(at);
        }
        return status;
    };
}

} // namespace War3Map::QtApp
