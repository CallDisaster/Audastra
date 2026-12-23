#pragma once
// hook 链（平台设计 §8.1）：包住服务的一个方法。同一处多个 hook 按 priority → 插件 id 排成链，
// 链在组装时定好（Freeze 之后不能再加），运行中不变。宿主在运行时守三条：
//   - 同一次调用里 next 只能调一次，第二次报错（免得保存执行两遍）；
//   - before、after 的 hook 拿不到 next，截不断链；
//   - around 却没有调 next 的按 replace 处理，记下来给插件页标冲突。
// 不依赖 Qt：Lua 和原生两种 hook 都包成这里的函数对象再登记。

#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

struct HookInfo {
    std::string pluginId, target, reason;
    PluginHookMode mode = PluginHookMode::Around;
    int priority = 0;
};

// 链的顺序：priority 大的在外层（先进、后出），相同时按插件 id 字典序。
[[nodiscard]] bool HookRunsBefore(const HookInfo& a, const HookInfo& b);

// 同一处有 replace（声明的，或 around 没调 next 实测出来的）又有别的 hook：插件页标成冲突。
struct HookConflict {
    std::string target;
    std::vector<std::string> replacers;  // 截断链的插件
    std::vector<std::string> others;     // 被截掉或同处的其他插件
};
// declared：链上的全部 hook；observedReplacers：运行中实测为 replace 的 around。没有冲突时返回空。
[[nodiscard]] std::vector<HookConflict> FindHookConflicts(std::span<const HookInfo> declared,
    std::span<const std::string> observedReplacers);

// 这一版每个挂点开放哪几种方式（挂点清单 hook-points/<版本>.json 的来源）。没有列出的目标一律不开放；
// 流程类服务（保存、脚本生成、资源查找、测试启动）照样登记在服务表里，只是这里不开放（渲染会话 12-16 意见 1）。
struct HookPointPolicy {
    std::string target;
    std::vector<PluginHookMode> modes;
    std::string note;
    bool tested = false;  // 发版流程里有官方插件真挂在这里跑过
    bool thirdParty = false;  // 这一版第三方插件声明了会真挂上；false 时照常加载，hook 不挂，插件日志里写明
};
[[nodiscard]] std::span<const HookPointPolicy> OpenHookPoints();
// 清单里声明的 hook 在这一版能不能挂：目标不开放、方式不开放都返回失败，code PLUGIN_HOOK_TARGET_CLOSED。
[[nodiscard]] Status CheckHookDeclaration(const PluginHookDecl& hook, std::string_view pluginId);
// 挂点清单（平台设计 §8.4）：sdk/plugins/hook-points/<版本>.json 的内容，由 OpenHookPoints 导出，测试逐字节对。
// 危险层插件的 testedEditors 照它写。没列出的服务这一版都不开放 hook。
inline constexpr std::string_view kHookPointsListVersion = "0.8.0";
[[nodiscard]] std::string HookPointsJson();

template <class Context>
class HookChain {
public:
    using Next = std::function<Status()>;
    using Around = std::function<Status(Context&, const Next&)>;
    using Step = std::function<Status(Context&)>;  // before、after、replace
    using Base = std::function<Status(Context&)>;

    explicit HookChain(std::string target) : target_(std::move(target)) {}

    // around 用 AddAround；before、after、replace 用 AddStep。目标不是这条链、方式和函数对不上、已冻结、
    // 同一插件挂第二次都拒绝。
    [[nodiscard]] Status AddAround(HookInfo info, Around around) {
        if (info.mode != PluginHookMode::Around) return Refuse(info, "around 的 hook 要用 around 方式登记。");
        return Add(std::move(info), std::move(around), {});
    }
    [[nodiscard]] Status AddStep(HookInfo info, Step step) {
        if (info.mode == PluginHookMode::Around) return Refuse(info, "around 的 hook 要拿 next，不能按步骤登记。");
        return Add(std::move(info), {}, std::move(step));
    }
    void Freeze() noexcept { frozen_ = true; }
    [[nodiscard]] bool Frozen() const noexcept { return frozen_; }
    [[nodiscard]] bool Empty() const noexcept { return items_.empty(); }
    [[nodiscard]] const std::string& Target() const noexcept { return target_; }
    // 按链的顺序（外层在前）。
    [[nodiscard]] std::vector<HookInfo> Hooks() const {
        std::vector<HookInfo> hooks;
        hooks.reserve(items_.size());
        for (const auto& item : items_) hooks.push_back(item.info);
        return hooks;
    }
    // 运行中实测为 replace 的 around（按插件 id 去重，按第一次发现的先后）。
    [[nodiscard]] const std::vector<std::string>& ObservedReplacers() const noexcept { return observedReplacers_; }
    // 调用记录：插件的 hook 函数开始执行时通知它的 HookInfo，回到宿主代码（下一层、原实现或返回）时通知外层的
    // 或空指针。宿主用它写线程局部的调用记录，崩溃时按它归属（P3a）。
    void SetCallRecorder(std::function<void(const HookInfo*)> recorder) { recorder_ = std::move(recorder); }

    // 没有 hook 时直接调 base，只多一次判空。
    [[nodiscard]] Status Call(Context& context, const Base& base) {
        if (items_.empty()) return base(context);
        return Invoke(0, context, base);
    }

private:
    struct Item {
        HookInfo info;
        Around around;
        Step step;
    };

    [[nodiscard]] Status Refuse(const HookInfo& info, std::string message) const {
        return Status::Failure("plugin:" + info.pluginId, "PLUGIN_HOOK_REFUSED", "hook “" + info.target + "”：" + message);
    }

    [[nodiscard]] Status Add(HookInfo info, Around around, Step step) {
        if (frozen_) return Refuse(info, "hook 链已经组装完成，运行中不能再加。");
        if (info.target != target_) return Refuse(info, "目标和这条链（" + target_ + "）不一致。");
        if (!around && !step) return Refuse(info, "没有 hook 函数。");
        for (const auto& item : items_)
            if (item.info.pluginId == info.pluginId) return Refuse(info, "同一个插件在一处只能挂一个 hook。");
        Item item{std::move(info), std::move(around), std::move(step)};
        auto at = items_.begin();
        while (at != items_.end() && HookRunsBefore(at->info, item.info)) ++at;
        items_.insert(at, std::move(item));
        return Status::Ok();
    }

    template <class F>
    [[nodiscard]] Status RunAs(const HookInfo* info, F&& run) {
        const HookInfo* previous = current_;
        current_ = info;
        if (recorder_) recorder_(current_);
        auto status = run();
        current_ = previous;
        if (recorder_) recorder_(current_);
        return status;
    }

    [[nodiscard]] Status Invoke(std::size_t index, Context& context, const Base& base) {
        if (index == items_.size()) return base(context);
        const auto& item = items_[index];
        switch (item.info.mode) {
        case PluginHookMode::Before: {
            auto status = RunAs(&item.info, [&] { return item.step(context); });
            if (!status.Succeeded()) return status;
            return Invoke(index + 1, context, base);
        }
        case PluginHookMode::After: {
            auto status = Invoke(index + 1, context, base);
            if (!status.Succeeded()) return status;
            return RunAs(&item.info, [&] { return item.step(context); });
        }
        case PluginHookMode::Replace:
            return RunAs(&item.info, [&] { return item.step(context); });
        case PluginHookMode::Around: {
            int calls = 0;
            const Next next = [&]() -> Status {
                if (++calls > 1)
                    return Status::Failure("plugin:" + item.info.pluginId, "PLUGIN_HOOK_NEXT_TWICE",
                        "插件“" + item.info.pluginId + "”在 " + target_ + " 的同一次调用里调了两次 next，第二次没有执行。");
                return RunAs(nullptr, [&] { return Invoke(index + 1, context, base); });
            };
            auto status = RunAs(&item.info, [&] { return item.around(context, next); });
            if (calls == 0) {
                bool known = false;
                for (const auto& id : observedReplacers_) known = known || id == item.info.pluginId;
                if (!known) observedReplacers_.push_back(item.info.pluginId);
            }
            return status;
        }
        }
        return base(context);
    }

    std::string target_;
    std::vector<Item> items_;
    bool frozen_ = false;
    std::vector<std::string> observedReplacers_;
    std::function<void(const HookInfo*)> recorder_;
    const HookInfo* current_ = nullptr;
};

} // namespace War3Map::Plugins
