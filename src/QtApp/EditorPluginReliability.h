#pragma once
// 插件装载可靠性的宿主侧（P3 设计稿 §8）：插件状态账本的位置、启动标记与自动安全模式、崩溃后自动停用、
// 本会话连续出错停用，以及错误报告的“插件”一节。规则在 Core 的 PluginReliability.h。

#include "War3MapCore/Feedback/ErrorReport.h"

#include <QString>
#include <QStringList>

#include <string_view>
#include <vector>


namespace War3Map::QtApp {

// <AppData>/plugin-state/ledger.json（随设置档区分）。
[[nodiscard]] QString PluginLedgerPath();

// 启动参数 --safe-mode：在建任何界面之前设一次；安全模式下内置插件（core 除外）的入口本次也关掉。
void ApplyPluginSafeModeArgument(bool safeMode);

// 会显示主窗口的正常运行在建主窗口之前调一次：读账本，上两次启动都在主窗口就绪前结束并启用了第三方插件时
// 本次自动进安全模式；崩溃后自动停用的插件本次不加载（内置插件关入口）；记下本次的启动标记；
// 设好崩溃归属。探针、导出清单等自动化运行不调，账本不读不写。
void StartManagedPluginStartup();
// 主窗口就绪：去掉启动标记、连续次数清零。
void MarkPluginStartupReady();
// RunApplication 正常返回：去掉还在的启动标记（就绪前因参数错等退出不算提前结束）。
void EndPluginStartup();

[[nodiscard]] bool PluginSafeModeAutomatic();
// 作者在插件页重新启用自动停用的插件：去掉账本记录，下次启动生效（本次运行仍按停用处理）。
// 账本里没有这条（或写不成）时返回 false。
bool ReenableAutoDisabledPlugin(const QString& pluginId);

// 宿主调插件出错（Lua 报错、超时、超预算）：同一插件连续 3 次本会话停用并记账本，返回 true（只返回一次）。
bool ReportPluginCallFailure(const QString& pluginId, const QString& detail);
void ReportPluginCallSuccess(const QString& pluginId);

// 启动提示（问题列表）：自动安全模式的原因（PLUGIN_SAFE_MODE_AUTO）、自动停用的插件（PLUGIN_AUTO_DISABLED）、
// 上次渲染后端崩溃后改用 D3D11（PLUGIN_RENDER_BACKEND_FALLBACK）、坏掉的官方插件包（PLUGIN_PACKAGE_INCOMPLETE）。
struct PluginStartupNotice {
    QString code, text;
};
[[nodiscard]] std::vector<PluginStartupNotice> PluginStartupNotices();
// 上次运行这个渲染后端（vulkan）崩溃、本次世界页已改用 D3D11。
[[nodiscard]] bool PluginRenderBackendFellBack(std::string_view backendId);
// 错误报告“插件”一节：安全模式、各插件的版本和状态、最后一次插件调用、自动停用记录。
[[nodiscard]] Feedback::ErrorReportSection PluginErrorReportSection();

} // namespace War3Map::QtApp
