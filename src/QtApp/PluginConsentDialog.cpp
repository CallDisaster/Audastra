#include "PluginConsentDialog.h"

#include "EditorPlugins.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginDescription.h"

#include <QDialogButtonBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QStringList>
#include <QVBoxLayout>

namespace War3Map::QtApp {
namespace {
QString Text(std::string_view value) { return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size())); }

QString EnabledKey() { return Text(Plugins::kEnabledPluginsSettingsKey); }
} // namespace

QString PluginDetailsText(const Plugins::PluginRecord& record) {
    QStringList lines;
    lines << QObject::tr("%1（%2）  版本 %3%4").arg(QString::fromStdString(record.name.empty() ? record.id : record.name),
        QString::fromStdString(record.id), QString::fromStdString(record.version.empty() ? std::string("—") : record.version),
        record.publisher.empty() ? QString{} : QObject::tr("  发布者 %1").arg(QString::fromStdString(record.publisher)));
    lines << QObject::tr("来源：%1").arg(PluginLocationLabel(record.location));
    if (!record.root.empty()) lines << QObject::tr("目录：%1").arg(QString::fromStdString(IO::PathUtf8(record.root)));
    if (!record.manifest) return lines.join(QLatin1Char('\n'));
    const auto& manifest = *record.manifest;
    if (!manifest.description.empty()) lines << QString{} << QString::fromStdString(manifest.description);
    lines << QString{} << QObject::tr("会加：");
    for (const auto& line : Plugins::PluginContributionLines(manifest)) lines << QStringLiteral("  · ") + QString::fromStdString(line);
    lines << QString{} << QObject::tr("需要的权限：");
    if (manifest.permissions.empty()) lines << QObject::tr("  · 不需要权限");
    for (const auto permission : manifest.permissions)
        lines << QStringLiteral("  · %1：%2").arg(Text(Plugins::PluginPermissionName(permission)), Text(Plugins::PluginPermissionText(permission)));
    if (!record.fingerprint.empty()) lines << QString{} << QObject::tr("文件指纹：%1").arg(QString::fromStdString(record.fingerprint));
    return lines.join(QLatin1Char('\n'));
}

PluginConsentDialog::PluginConsentDialog(const Plugins::PluginRecord& record, QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("pluginConsentDialog"));
    // 改动编辑器底层的插件（危险层、替换层）用自己的标题和提醒（平台设计 §8.4），列表里逐项写出它挂的每一处。
    const bool internals = record.manifest && Plugins::ChangesEditorInternals(*record.manifest);
    const auto name = QString::fromStdString(record.name.empty() ? record.id : record.name);
    setWindowTitle(internals ? tr("启用改动编辑器底层的插件") : tr("启用插件"));
    auto* layout = new QVBoxLayout(this);
    auto* title = new QLabel(internals ? tr("启用改动编辑器底层的插件“%1”？").arg(name) : tr("启用插件“%1”？").arg(name), this);
    title->setObjectName(QStringLiteral("pluginConsentTitle"));
    layout->addWidget(title);
    if (internals) {
        auto* warning = new QLabel(tr("这个插件会改动编辑器自己的流程（见下面“底层改动”“替换编辑器的部件”各行）。"
            "它能做这台电脑上你能做的任何事。只启用你信任的作者的插件；出问题时可以用安全模式启动把它停掉。"), this);
        warning->setObjectName(QStringLiteral("pluginConsentUnsafeWarning"));
        warning->setWordWrap(true);
        layout->addWidget(warning);
    }
    auto* details = new QPlainTextEdit(PluginDetailsText(record), this);
    details->setObjectName(QStringLiteral("pluginConsentDetails"));
    details->setReadOnly(true);
    details->setMinimumSize(560, 320);
    layout->addWidget(details, 1);
    auto* buttons = new QDialogButtonBox(this);
    auto* enable = buttons->addButton(tr("启用"), QDialogButtonBox::AcceptRole);
    enable->setObjectName(QStringLiteral("pluginConsentEnable"));
    // 启用必须点：Enter 落在“取消”上，焦点也先给“取消”。
    enable->setAutoDefault(false);
    auto* cancel = buttons->addButton(QDialogButtonBox::Cancel);
    cancel->setObjectName(QStringLiteral("pluginConsentCancel"));
    cancel->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    cancel->setFocus();
}

QString EnableThirdPartyPlugin(const Plugins::PluginRecord& record) {
    if (!record.manifest || record.root.empty()) return QObject::tr("插件清单无效，不能启用。");
    if (record.location == Plugins::PluginLocation::Project) return QObject::tr("项目目录插件本版本只列出，还不能启用。");
    if (Plugins::IsFirstPartyRecord(record)) return QObject::tr("内置和官方插件不用确认启用。");
    QSettings settings;
    if (record.location == Plugins::PluginLocation::User) {
        const auto current = Plugins::FingerprintPluginFolder(record.root);
        if (!current.Succeeded() || !current.value)
            return current.diagnostics.empty() ? QObject::tr("读不了插件目录。") : QString::fromStdString(current.diagnostics.front().message);
        if (current.value->sha256 != record.fingerprint) return QObject::tr("插件目录在确认期间变了，请刷新后重新确认。");
        const auto grant = Plugins::MakePluginGrant(record.id, record.fingerprint, IO::PathUtf8(record.root), record.manifest->permissions);
        settings.setValue(QString::fromStdString(Plugins::PluginGrantSettingsKey(record.id)), QString::fromStdString(Plugins::EncodePluginGrant(grant)));
    }
    auto ids = settings.value(EnabledKey()).toStringList();
    const auto id = QString::fromStdString(record.id);
    if (!ids.contains(id)) ids << id;
    ids.sort();
    settings.setValue(EnabledKey(), ids);
    return {};
}

void DisableThirdPartyPlugin(const QString& pluginId) {
    QSettings settings;
    auto ids = settings.value(EnabledKey()).toStringList();
    ids.removeAll(pluginId);
    if (ids.isEmpty()) settings.remove(EnabledKey());
    else settings.setValue(EnabledKey(), ids);
    SetPluginTryUntested(pluginId, false);
}

} // namespace War3Map::QtApp
