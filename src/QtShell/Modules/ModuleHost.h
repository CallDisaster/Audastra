#pragma once

#include "Modules/EditorModule.h"
#include "War3MapCore/Plugins/NotificationQueue.h"
#include "War3MapCore/Plugins/SelectionBroadcast.h"
#include <cstdint>

namespace War3Map::UiKit { class FieldPresence; }

namespace War3Map::Shell {

// Shell 向模块提供的服务。模块之间不互相 include，跨模块交互都经由这里。
class ModuleHost {
public:
    virtual ~ModuleHost() = default;

    // 跳到目标模块并定位；记录返回栈。
    virtual void Navigate(const NavigationTarget& target) = 0;
    // 切到模块（浮动窗口提到最前、右侧组激活、主区显示）。
    virtual void ActivateModule(const ModuleId& id) = 0;
    virtual void ShowStatusMessage(const QString& text, int timeoutMs = 0) = 0;
    // 模块的撤销栈变了（例如物体编辑器切换了类别），Shell 重新路由顶栏撤销 / 重做。
    virtual void UndoStackChanged(const ModuleId& id) = 0;
    [[nodiscard]] virtual std::uint64_t NavigationEpoch() const { return 0; }
    // 模块报自己当前选中的东西（稳定标识）。宿主交给选中广播；不关心选中的宿主不用管。
    virtual void ReportSelection(const Plugins::SelectionRecord& /*selection*/) {}
    // 模块发一张通知到窗口右下角的通知浮窗（shell.notifications）。来源写模块 id。不显示浮窗的宿主不用管。
    virtual void PostNotification(const Plugins::NotificationPost& /*post*/) {}
    // 自己停在哪一格、别人停在哪一格（联机时用）。不管这件事的宿主返回空，用的地方都认空。
    [[nodiscard]] virtual UiKit::FieldPresence* Fields() { return nullptr; }
};

} // namespace War3Map::Shell
