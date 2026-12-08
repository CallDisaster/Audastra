#include "AbsentPlugins.h"

#include "EditorPlugins.h"
#include "EditorProject.h"
#include "War3MapCore/PluginEntries.h"

#include <QJsonObject>
#include <QJsonValue>

#include <algorithm>

namespace War3Map::QtApp {

std::vector<AbsentPluginSummary> AbsentPluginSummaries(const QtProject::EditorProject& project) {
    std::vector<AbsentPluginSummary> result;
    std::optional<std::vector<Plugins::PluginRecord>> catalog;
    for (const auto& data : project.PluginDataInMap()) {
        if (data.present) continue;
        if (!catalog) catalog = ScanEditorPlugins();
        AbsentPluginSummary summary;
        summary.pluginId = data.pluginId;
        summary.members = data.members.size();
        summary.hasCache = data.hasCache;
        const auto id = data.pluginId.toStdString();
        const auto record = std::find_if(catalog->begin(), catalog->end(), [&](const Plugins::PluginRecord& item) {
            return item.id == id;
        });
        if (record != catalog->end()) {
            const auto name = Plugins::PluginStateName(record->state);
            summary.stateName = QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size()));
            summary.stateLabel = PluginStateLabel(record->state);
        } else if (Plugins::IsOfficialPlugin(id)) {
            summary.stateName = QStringLiteral("not_built");
            summary.stateLabel = QObject::tr("本版本不带");
        } else {
            summary.stateName = QStringLiteral("not_installed");
            summary.stateLabel = QObject::tr("未安装");
        }
        if (data.hasCache) {
            const auto cache = project.ReadPluginCache(data.pluginId);
            if (cache.Succeeded() && cache.value && *cache.value) {
                std::size_t lines = 0;
                for (const auto& section : (*cache.value)->sections) lines += Script::ScriptAnchorLineCount(section.anchors);
                summary.lines = lines;
            } else {
                summary.cacheProblem = cache.diagnostics.empty() ? QObject::tr("读不了脚本段缓存。")
                    : QString::fromStdString(cache.diagnostics.front().message);
            }
        }
        result.push_back(std::move(summary));
    }
    return result;
}

QJsonArray AbsentPluginsJson(const std::vector<AbsentPluginSummary>& summaries) {
    QJsonArray result;
    for (const auto& summary : summaries) {
        QJsonObject row{{"id", summary.pluginId}, {"state", summary.stateName}, {"state_label", summary.stateLabel},
            {"members", static_cast<qint64>(summary.members)}, {"has_cache", summary.hasCache},
            {"lines", summary.lines ? QJsonValue(static_cast<qint64>(*summary.lines)) : QJsonValue(QJsonValue::Null)}};
        if (!summary.cacheProblem.isEmpty()) row.insert("cache_problem", summary.cacheProblem);
        result.append(row);
    }
    return result;
}

QString PluginMentionText(const QString& pluginId) {
    return QString::fromStdString(Plugins::PluginMention(pluginId.toStdString()));
}

QString AbsentPluginNotice(const AbsentPluginSummary& summary) {
    const auto head = QObject::tr("此地图用到了%1（%2），它的 %3 个文件原样保留")
        .arg(PluginMentionText(summary.pluginId), summary.stateLabel).arg(summary.members);
    if (summary.lines)
        return head + QObject::tr("；重建脚本时按地图里的缓存插回它的段（%1 行）。").arg(*summary.lines);
    if (summary.hasCache) return head + QObject::tr("；它的脚本段缓存不能用：%1").arg(summary.cacheProblem);
    return head + QObject::tr("；图里没有它的脚本段缓存，重建脚本时不插入它的段。");
}

} // namespace War3Map::QtApp
