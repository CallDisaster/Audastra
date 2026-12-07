#pragma once
// 编辑器插件清单的宿主侧：插件目录位置、启用列表、安全模式，以及给界面和 Agent 的列表。
// 只列出插件，不加载外部插件代码。

#include "War3MapCore/Plugins/PluginCatalog.h"

#include <QJsonObject>
#include <QMap>
#include <QString>

#include <vector>

namespace War3Map::QtApp {

// 启动参数 --safe-mode：只加载内置插件。启动时设置一次。
void SetPluginSafeMode(bool enabled);
[[nodiscard]] bool PluginSafeMode();

// 随编辑器发布的插件在安装根目录的 plugins/ 下；用户插件在应用数据目录（随设置档区分）的 plugins/ 下。
[[nodiscard]] QString InstalledPluginsDirectory();
[[nodiscard]] QString UserPluginsDirectory();

[[nodiscard]] std::vector<Plugins::PluginRecord> ScanEditorPlugins();

[[nodiscard]] QString PluginLocationLabel(Plugins::PluginLocation location);
[[nodiscard]] QString PluginStateLabel(Plugins::PluginState state);
// 状态之外的原因：清单无效、版本不兼容、重名的诊断，或本版本尚不加载外部插件。
[[nodiscard]] QString PluginReason(const Plugins::PluginRecord& record);

// 给 Agent 的插件列表；toolCounts 为各插件登记的 MCP 工具数。
[[nodiscard]] QJsonObject PluginCatalogJson(const std::vector<Plugins::PluginRecord>& records,
    const QMap<QString, int>& toolCounts);

} // namespace War3Map::QtApp
