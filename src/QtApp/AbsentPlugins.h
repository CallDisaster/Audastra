#pragma once
// 地图里不在的插件留下的数据：开图提示、“查看”和 MCP 开图回执（editor_state 的 absent_plugins）共用一份汇总。

#include <QJsonArray>
#include <QString>

#include <cstddef>
#include <optional>
#include <vector>

namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::QtApp {

struct AbsentPluginSummary {
    QString pluginId;
    QString stateName;   // 插件目录里的状态名；目录里没有时为 not_installed
    QString stateLabel;  // 未安装 / 待确认 / 已停用 / 不兼容 / 未加载……
    qsizetype members = 0;
    bool hasCache = false;
    std::optional<std::size_t> lines;  // 缓存里各段插入的行数；没有缓存或读不了时为空
    QString cacheProblem;              // 缓存读不了或格式不对的原因
};

// 只列本编辑器没有的插件；地图里没有插件数据时为空，不扫描插件目录。
[[nodiscard]] std::vector<AbsentPluginSummary> AbsentPluginSummaries(const QtProject::EditorProject& project);
[[nodiscard]] QJsonArray AbsentPluginsJson(const std::vector<AbsentPluginSummary>& summaries);
// 提示里称呼插件（Plugins::PluginMention）：官方插件叫它的名字（插件“WarVK”），其他叫“插件“<id>””。
[[nodiscard]] QString PluginMentionText(const QString& pluginId);
// 开图提示的一行文字。
[[nodiscard]] QString AbsentPluginNotice(const AbsentPluginSummary& summary);

} // namespace War3Map::QtApp
