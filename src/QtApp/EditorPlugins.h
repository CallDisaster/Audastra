#pragma once
// 编辑器插件清单的宿主侧：插件目录位置、启用列表、安全模式，以及给界面和 Agent 的列表。
// 只列出插件，不加载外部插件代码。

#include "War3MapCore/Plugins/PluginCatalog.h"

#include <QJsonObject>
#include <QMap>
#include <QString>

#include <filesystem>
#include <functional>

#include <string>
#include <vector>

namespace War3Map::QtApp {

// 启动参数 --safe-mode：只加载内置插件。启动时设置一次。
void SetPluginSafeMode(bool enabled);
[[nodiscard]] bool PluginSafeMode();
// 安全模式第一级“停用底层改动”（平台设计 §8.4）：第三方的危险层、替换层插件不加载，官方插件的 hook 退回默认实现，
// 标准层照常。由插件可靠性模块在启动时设置一次（EditorPluginReliability.h）。
void SetPluginSafeModeUnsafe(bool enabled);
[[nodiscard]] bool PluginSafeModeUnsafe();
// 插件页“仍然尝试”：记进 plugins/tryUntested（只由内核写），停用插件时一并去掉。
void SetPluginTryUntested(const QString& pluginId, bool tryAnyway);
// 本次运行按停用处理的插件（崩溃后自动停用、本会话连续出错）和给作者看的原因；由插件可靠性模块设置
// （EditorPluginReliability.h），目录扫描据此给 AutoDisabled。作者重新启用后记下，重启后生效。
void SetPluginAutoDisabled(const QString& pluginId, const QString& reason);
[[nodiscard]] std::vector<std::string> PluginAutoDisabledIds();
[[nodiscard]] QString PluginAutoDisabledReason(const QString& pluginId);
void MarkPluginReenabled(const QString& pluginId);
[[nodiscard]] bool PluginReenabledPendingRestart(const QString& pluginId);

// 随编辑器发布的插件在安装根目录的 plugins/ 下；用户插件在应用数据目录（随设置档区分）的 plugins/ 下。
[[nodiscard]] QString InstalledPluginsDirectory();
[[nodiscard]] QString UserPluginsDirectory();

// 地图项目的插件目录（<项目>\.audastra\plugins）：只有打开的是地图文件夹时才有，归档地图没有项目目录。
[[nodiscard]] std::filesystem::path ProjectPluginsRoot(const std::filesystem::path& mapSource);
// 项目目录插件按项目记启用：plugins/project/<项目根小写路径的 SHA-1>/enabled（P3a 只列出，不能启用）。
[[nodiscard]] QString ProjectPluginsEnabledKey(const std::filesystem::path& projectRoot);
// projectRoot 为当前地图项目（ProjectPluginsRoot 的上两级）；为空时不扫项目目录。
[[nodiscard]] std::vector<Plugins::PluginRecord> ScanEditorPlugins(const std::filesystem::path& projectRoot = {});
// 插件日志 <AppData>/plugin-state/<id>/log.txt（Core 的 AppendPluginLog 写）。
[[nodiscard]] QString PluginLogPath(const QString& pluginId);
// 本次运行里第三方 Lua 插件的加载结果（PluginRuntime 写，插件页读）。没加载过的返回空。
void SetPluginLoadStatus(const QString& pluginId, bool loaded, const QString& message);
[[nodiscard]] QString PluginLoadStatus(const QString& pluginId, bool* loaded = nullptr);
// 本次运行里加载成功的第三方插件的设置页布局（清单 contributes.settings；PluginRuntime 写，插件页读）。没有时为空。
void SetPluginSettingsLayout(const QString& pluginId, const QString& layoutJson);
[[nodiscard]] QString PluginSettingsLayout(const QString& pluginId);
// 插件页改了某个插件的设置以后通知运行时（重画这个插件的面板）。运行时登记处理函数，析构时登记空函数。
void SetPluginSettingChangedHandler(std::function<void(const QString& pluginId)> handler);
void NotifyPluginSettingChanged(const QString& pluginId);
// 用户目录、项目目录插件：授权记录在，并且和现在的指纹、权限、目录对得上。其他来源不需要授权，返回 false。
[[nodiscard]] bool PluginGranted(const Plugins::PluginRecord& record);

// 内置插件（core 除外）可以停用入口：写设置 plugins/disabled，重启后生效。插件的数据照常读写。
[[nodiscard]] bool CanDisablePluginEntries(const Plugins::PluginRecord& record);
[[nodiscard]] bool PluginEntriesDisabledSetting(const QString& pluginId);
void SetPluginEntriesDisabledSetting(const QString& pluginId, bool disabled);

[[nodiscard]] QString PluginLocationLabel(Plugins::PluginLocation location);
[[nodiscard]] QString PluginStateLabel(Plugins::PluginState state);
// 状态之外的原因：清单无效、版本不兼容、重名的诊断，或本版本尚不加载外部插件。
[[nodiscard]] QString PluginReason(const Plugins::PluginRecord& record);

// 登记的界面入口清单（--dump-ui-contributions）：每个入口的位置、标题、objectName 和本进程是否显示，
// 以及各内置插件入口的构建/停用状态。只读，不建界面。
[[nodiscard]] QJsonObject UiContributionsJson();

// 给 Agent 的插件列表；toolCounts 为各插件登记的 MCP 工具数。
[[nodiscard]] QJsonObject PluginCatalogJson(const std::vector<Plugins::PluginRecord>& records,
    const QMap<QString, int>& toolCounts);

} // namespace War3Map::QtApp
