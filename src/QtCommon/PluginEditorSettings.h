#pragma once
// 插件的编辑器级设置：键是 plugins/settings/<插件 id>/<键>，值是 JSON 文本（与 Lua 插件的 audastra.settings 同一份）。
// 官方插件在清单 legacy.settingsKeys 里写旧键到新键的对应：启动时把旧值迁移一次（每个插件记一次），之后只读写新键，
// 旧键留在原处不再写。编辑器、独立 MCP 和测试共用。

#include "War3MapCore/PluginEntries.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QSettings>
#include <QString>
#include <QVariant>

#include <optional>
#include <string_view>
#include <vector>

namespace War3Map::QtCommon {

inline QString PluginSettingsFullKey(std::string_view pluginId, std::string_view key) {
    return QStringLiteral("plugins/settings/") + QString::fromUtf8(pluginId.data(), static_cast<qsizetype>(pluginId.size()))
        + QLatin1Char('/') + QString::fromUtf8(key.data(), static_cast<qsizetype>(key.size()));
}

// 存的 JSON 文本按一个值解析；没有或写坏时为空。
inline std::optional<QJsonValue> ReadPluginSetting(const QSettings& settings, const QString& fullKey) {
    if (!settings.contains(fullKey)) return std::nullopt;
    const auto document = QJsonDocument::fromJson(QByteArray("[") + settings.value(fullKey).toString().toUtf8() + QByteArray("]"));
    if (!document.isArray() || document.array().size() != 1) return std::nullopt;
    return document.array().first();
}

inline QString PluginSettingText(const QJsonValue& value) {
    const auto text = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(text.mid(1, text.size() - 2));
}

inline bool PluginSettingBool(const QSettings& settings, const QString& fullKey, bool fallback) {
    const auto value = ReadPluginSetting(settings, fullKey);
    return value && value->isBool() ? value->toBool() : fallback;
}

inline qint64 PluginSettingInteger(const QSettings& settings, const QString& fullKey, qint64 fallback) {
    const auto value = ReadPluginSetting(settings, fullKey);
    if (!value || !value->isDouble()) return fallback;
    const auto number = value->toDouble();
    return number == static_cast<double>(static_cast<qint64>(number)) ? static_cast<qint64>(number) : fallback;
}

inline void SetPluginSetting(QSettings& settings, const QString& fullKey, const QJsonValue& value) {
    settings.setValue(fullKey, PluginSettingText(value));
}

// 旧设置值换成 JSON：true/false 为布尔，整数和小数为数值，其余为字符串。
inline QJsonValue LegacySettingJson(const QVariant& value) {
    if (value.typeId() == QMetaType::Bool) return value.toBool();
    const auto text = value.toString();
    if (text == QStringLiteral("true")) return true;
    if (text == QStringLiteral("false")) return false;
    bool integer = false;
    const auto whole = text.toLongLong(&integer);
    if (integer) return static_cast<double>(whole);
    bool real = false;
    const auto fraction = text.toDouble(&real);
    if (real) return fraction;
    return text;
}

// 每个插件只迁移一次（记在 plugins/legacySettingsMigrated/<id>）：新键已有值时不覆盖，旧键不删。
// 返回这次迁移了几个键。
inline int MigrateLegacyPluginSettings(QSettings& settings, const std::vector<Plugins::InstalledPluginPackage>& packages) {
    int migrated = 0;
    for (const auto& package : packages) {
        if (package.legacySettings.empty()) continue;
        const auto marker = QStringLiteral("plugins/legacySettingsMigrated/") + QString::fromStdString(package.id);
        if (settings.value(marker).toBool()) continue;
        for (const auto& [legacy, key] : package.legacySettings) {
            const auto from = QString::fromStdString(legacy);
            const auto to = PluginSettingsFullKey(package.id, key);
            if (!settings.contains(from) || settings.contains(to)) continue;
            SetPluginSetting(settings, to, LegacySettingJson(settings.value(from)));
            ++migrated;
        }
        settings.setValue(marker, true);
    }
    return migrated;
}

} // namespace War3Map::QtCommon
