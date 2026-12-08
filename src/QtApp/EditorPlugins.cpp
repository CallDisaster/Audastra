#include "EditorPlugins.h"

#include "../QtCommon/ApplicationPaths.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/PluginDescription.h"
#include "War3MapCore/Plugins/UiContributions.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSettings>
#include <QStringList>
#include <QStandardPaths>

#include <atomic>
#include <mutex>

namespace War3Map::QtApp {
namespace {
std::atomic_bool safeMode{false};

struct AutoDisabledState {
    std::mutex mutex;
    QMap<QString, QString> reasons;  // 按 id 排序
    QStringList reenabled;
};
AutoDisabledState& AutoDisabled() {
    static AutoDisabledState state;
    return state;
}

std::filesystem::path PathOf(const QString& directory) { return std::filesystem::path(directory.toStdWString()); }

// 版本号取开头的 主.次.修订 部分（预览版带后缀）。
Plugins::PluginVersion EditorVersion() {
    const auto match = QRegularExpression(QStringLiteral("^[0-9]+(\\.[0-9]+){0,2}")).match(QCoreApplication::applicationVersion());
    const auto parsed = match.hasMatch() ? Plugins::ParsePluginVersion(match.captured(0).toStdString()) : std::nullopt;
    return parsed.value_or(Plugins::PluginVersion{});
}

QString Text(std::string_view value) { return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size())); }
} // namespace

void SetPluginSafeMode(bool enabled) { safeMode = enabled; }
bool PluginSafeMode() { return safeMode; }

void SetPluginAutoDisabled(const QString& pluginId, const QString& reason) {
    auto& state = AutoDisabled();
    const std::lock_guard lock(state.mutex);
    if (!state.reasons.contains(pluginId)) state.reasons.insert(pluginId, reason);
}

std::vector<std::string> PluginAutoDisabledIds() {
    auto& state = AutoDisabled();
    const std::lock_guard lock(state.mutex);
    std::vector<std::string> ids;
    for (const auto& id : state.reasons.keys()) ids.push_back(id.toStdString());
    return ids;
}

QString PluginAutoDisabledReason(const QString& pluginId) {
    auto& state = AutoDisabled();
    const std::lock_guard lock(state.mutex);
    return state.reasons.value(pluginId);
}

void MarkPluginReenabled(const QString& pluginId) {
    auto& state = AutoDisabled();
    const std::lock_guard lock(state.mutex);
    if (!state.reenabled.contains(pluginId)) state.reenabled << pluginId;
}

bool PluginReenabledPendingRestart(const QString& pluginId) {
    auto& state = AutoDisabled();
    const std::lock_guard lock(state.mutex);
    return state.reenabled.contains(pluginId);
}

QString InstalledPluginsDirectory() { return QDir(QtCommon::InstallationRoot()).filePath(QStringLiteral("plugins")); }

QString UserPluginsDirectory() {
    const auto data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return data.isEmpty() ? QString{} : QDir(data).filePath(QStringLiteral("plugins"));
}

std::filesystem::path ProjectPluginsRoot(const std::filesystem::path& mapSource) {
    std::error_code error;
    if (mapSource.empty() || !std::filesystem::is_directory(mapSource, error)) return {};
    return mapSource / L".audastra" / L"plugins";
}

QString ProjectPluginsEnabledKey(const std::filesystem::path& projectRoot) {
    const auto normalized = QString::fromStdWString(projectRoot.lexically_normal().wstring()).toLower();
    return QStringLiteral("plugins/project/%1/enabled")
        .arg(QString::fromLatin1(QCryptographicHash::hash(normalized.toUtf8(), QCryptographicHash::Sha1).toHex()));
}

std::vector<Plugins::PluginRecord> ScanEditorPlugins(const std::filesystem::path& projectRoot) {
    Plugins::PluginCatalogOptions options;
    options.roots.emplace_back(Plugins::PluginLocation::Installed, PathOf(InstalledPluginsDirectory()));
    if (const auto user = UserPluginsDirectory(); !user.isEmpty())
        options.roots.emplace_back(Plugins::PluginLocation::User, PathOf(user));
    if (const auto project = ProjectPluginsRoot(projectRoot); !project.empty())
        options.roots.emplace_back(Plugins::PluginLocation::Project, project);
    options.editorVersion = EditorVersion();
    options.safeMode = PluginSafeMode();
    options.autoDisabled = PluginAutoDisabledIds();
    QSettings settings;
    QStringList granted;
    const auto readGrant = [&](const QString& id) {
        if (granted.contains(id)) return;
        granted << id;
        const auto grant = settings.value(QString::fromStdString(Plugins::PluginGrantSettingsKey(id.toStdString()))).toString();
        if (auto decoded = Plugins::DecodePluginGrant(grant.toStdString())) options.grants.push_back(std::move(*decoded));
    };
    for (const auto& id : settings.value(Text(Plugins::kEnabledPluginsSettingsKey)).toStringList()) {
        options.enabled.push_back(id.toStdString());
        readGrant(id);
    }
    if (!projectRoot.empty())
        for (const auto& id : settings.value(ProjectPluginsEnabledKey(projectRoot)).toStringList()) {
            options.projectEnabled.push_back(id.toStdString());
            readGrant(id);
        }
    return Plugins::ScanPluginCatalog(options);
}

QString PluginLogPath(const QString& pluginId) {
    const auto data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return data.isEmpty() ? QString{} : QDir(data).filePath(QStringLiteral("plugin-state/%1/log.txt").arg(pluginId));
}

bool PluginGranted(const Plugins::PluginRecord& record) {
    if ((record.location != Plugins::PluginLocation::User && record.location != Plugins::PluginLocation::Project) || !record.manifest)
        return false;
    const auto text = QSettings().value(QString::fromStdString(Plugins::PluginGrantSettingsKey(record.id))).toString();
    const auto grant = Plugins::DecodePluginGrant(text.toStdString());
    return grant && !Plugins::GrantMismatch(&*grant, record.id, record.fingerprint, IO::PathUtf8(record.root),
        record.manifest->permissions);
}

bool CanDisablePluginEntries(const Plugins::PluginRecord& record) {
    return record.location == Plugins::PluginLocation::Builtin && record.id != Plugins::kCorePluginId;
}

bool PluginEntriesDisabledSetting(const QString& pluginId) {
    return QSettings().value(Text(Plugins::kDisabledPluginsSettingsKey)).toStringList().contains(pluginId);
}

void SetPluginEntriesDisabledSetting(const QString& pluginId, bool disabled) {
    QSettings settings;
    auto ids = settings.value(Text(Plugins::kDisabledPluginsSettingsKey)).toStringList();
    ids.removeAll(pluginId);
    if (disabled) ids << pluginId;
    ids.sort();
    if (ids.isEmpty()) settings.remove(Text(Plugins::kDisabledPluginsSettingsKey));
    else settings.setValue(Text(Plugins::kDisabledPluginsSettingsKey), ids);
}

QString PluginLocationLabel(Plugins::PluginLocation location) {
    switch (location) {
    case Plugins::PluginLocation::Builtin: return QObject::tr("内置");
    case Plugins::PluginLocation::Installed: return QObject::tr("安装目录");
    case Plugins::PluginLocation::User: return QObject::tr("用户目录");
    case Plugins::PluginLocation::Project: return QObject::tr("项目目录");
    }
    return {};
}

QString PluginStateLabel(Plugins::PluginState state) {
    switch (state) {
    case Plugins::PluginState::Active: return QObject::tr("已启用");
    case Plugins::PluginState::NotLoaded: return QObject::tr("未加载");
    case Plugins::PluginState::Disabled: return QObject::tr("未启用");
    case Plugins::PluginState::NeedsConsent: return QObject::tr("待确认");
    case Plugins::PluginState::SafeMode: return QObject::tr("安全模式");
    case Plugins::PluginState::AutoDisabled: return QObject::tr("已自动停用");
    case Plugins::PluginState::Incompatible: return QObject::tr("版本不兼容");
    case Plugins::PluginState::Invalid: return QObject::tr("清单无效");
    case Plugins::PluginState::Duplicate: return QObject::tr("重名");
    }
    return {};
}

QString PluginReason(const Plugins::PluginRecord& record) {
    QStringList messages;
    for (const auto& diagnostic : record.diagnostics) messages << QString::fromStdString(diagnostic.message);
    if (messages.isEmpty() && record.state == Plugins::PluginState::NotLoaded)
        messages << QObject::tr("本版本只检查、不加载外部插件的贡献。");
    if (record.state == Plugins::PluginState::SafeMode)
        messages << (record.location == Plugins::PluginLocation::Builtin
            ? QObject::tr("安全模式下关掉入口，插件的数据照常读写。") : QObject::tr("安全模式下不加载第三方插件。"));
    if (record.state == Plugins::PluginState::AutoDisabled) {
        const auto id = QString::fromStdString(record.id);
        if (const auto reason = PluginAutoDisabledReason(id); !reason.isEmpty()) messages << reason;
        if (PluginReenabledPendingRestart(id)) messages << QObject::tr("已重新启用，重启后生效。");
    }
    if (CanDisablePluginEntries(record)
        && PluginEntriesDisabledSetting(QString::fromStdString(record.id)) != Plugins::PluginEntriesDisabledByUser(record.id))
        messages << QObject::tr("重启后生效。");
    return messages.join(QStringLiteral("；"));
}

QJsonObject UiContributionsJson() {
    QJsonArray contributions;
    for (const auto& entry : Plugins::BuiltinUiContributions().Ordered())
        contributions.append(QJsonObject{{"plugin", QString::fromStdString(entry.pluginId)}, {"id", QString::fromStdString(entry.id)},
            {"slot", Text(Plugins::UiSlotName(entry.item.slot))}, {"order", entry.order},
            {"title", QString::fromStdString(entry.item.title)}, {"object_name", QString::fromStdString(entry.item.objectName)},
            {"shown", Plugins::ShownUiContribution(entry.item.slot, entry.pluginId, entry.id) != nullptr}});
    QJsonArray plugins;
    for (const auto id : {Plugins::kCorePluginId, Plugins::kWarVKPluginId})
        plugins.append(QJsonObject{{"id", Text(id)}, {"built", Plugins::PluginEntriesBuilt(id)},
            {"disabled", Plugins::PluginEntriesDisabledByUser(id)}, {"shown", Plugins::PluginEntriesShown(id)}});
    return {{"schema_version", 1}, {"count", contributions.size()}, {"contributions", contributions}, {"plugins", plugins}};
}

QJsonObject PluginCatalogJson(const std::vector<Plugins::PluginRecord>& records, const QMap<QString, int>& toolCounts) {
    QJsonArray plugins;
    for (const auto& record : records) {
        const auto id = QString::fromStdString(record.id);
        QJsonObject item{{"id", id}, {"name", QString::fromStdString(record.name)},
            {"version", QString::fromStdString(record.version)}, {"publisher", QString::fromStdString(record.publisher)},
            {"location", Text(Plugins::PluginLocationName(record.location))},
            {"state", Text(Plugins::PluginStateName(record.state))}, {"mcp_tools", toolCounts.value(id, 0)}};
        if (!record.root.empty()) item.insert("root", QString::fromStdString(IO::PathUtf8(record.root)));
        if (record.manifest) {
            if (!record.manifest->description.empty()) item.insert("description", QString::fromStdString(record.manifest->description));
            QJsonArray permissions;
            for (const auto permission : record.manifest->permissions) permissions.append(Text(Plugins::PluginPermissionName(permission)));
            item.insert("permissions", permissions);
            QJsonObject contributions;
            for (const auto& [key, count] : Plugins::PluginContributionCounts(record.manifest->contributes))
                contributions.insert(QString::fromStdString(key), static_cast<qint64>(count));
            item.insert("contributions", contributions);
        }
        if (record.location == Plugins::PluginLocation::User || record.location == Plugins::PluginLocation::Project)
            item.insert("granted", PluginGranted(record));
        if (const auto reason = PluginReason(record); !reason.isEmpty()) item.insert("state_reason", reason);
        if (record.id != Plugins::kCorePluginId) item.insert("log", PluginLogPath(id));
        QJsonArray diagnostics;
        for (const auto& diagnostic : record.diagnostics)
            diagnostics.append(QJsonObject{{"code", QString::fromStdString(diagnostic.code)},
                {"message", QString::fromStdString(diagnostic.message)}});
        if (!diagnostics.isEmpty()) item.insert("diagnostics", diagnostics);
        plugins.append(item);
    }
    return {{"ok", true}, {"api_version", QString::fromStdString(Plugins::FormatPluginVersion(Plugins::kPluginApiVersion))},
        {"safe_mode", PluginSafeMode()}, {"installed_directory", InstalledPluginsDirectory()},
        {"user_directory", UserPluginsDirectory()}, {"plugins", plugins}};
}

} // namespace War3Map::QtApp
