#include "PluginsSettingsPage.h"

#include "EditorPlugins.h"
#include "EditorPluginReliability.h"
#include "PluginConsentDialog.h"
#include "PluginPanelView.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/PluginDescription.h"

#include <QDesktopServices>
#include <QDir>
#include <QGroupBox>
#include <QJsonDocument>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace War3Map::QtApp {
namespace {
bool InEnabledList(const QString& pluginId) {
    const auto key = QString::fromLatin1(Plugins::kEnabledPluginsSettingsKey.data(),
        static_cast<qsizetype>(Plugins::kEnabledPluginsSettingsKey.size()));
    return QSettings().value(key).toStringList().contains(pluginId);
}

bool ThirdParty(const Plugins::PluginRecord& record) {
    return (record.location == Plugins::PluginLocation::Installed || record.location == Plugins::PluginLocation::User)
        && !Plugins::IsFirstPartyRecord(record);
}

bool Broken(Plugins::PluginState state) {
    return state == Plugins::PluginState::Invalid || state == Plugins::PluginState::Incompatible
        || state == Plugins::PluginState::Duplicate;
}

// 改动编辑器底层、作者没在这一版测过的插件：可以“仍然尝试”（平台设计 §8.2）。
bool Untested(const Plugins::PluginRecord& record) {
    return record.state == Plugins::PluginState::Incompatible
        && std::any_of(record.diagnostics.begin(), record.diagnostics.end(),
            [](const Diagnostic& diagnostic) { return diagnostic.code == "PLUGIN_UNSAFE_UNTESTED"; });
}
} // namespace

PluginsSettingsPage::PluginsSettingsPage(std::filesystem::path projectRoot, QWidget* parent)
    : QWidget(parent), projectRoot_(std::move(projectRoot)) {
    setObjectName(QStringLiteral("pluginsSettingsPage"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* actions = new QHBoxLayout;
    mode_ = new QLabel(this);
    mode_->setObjectName(QStringLiteral("pluginsSafeMode"));
    actions->addWidget(mode_);
    actions->addStretch();
    toggle_ = new QPushButton(tr("停用"), this);
    toggle_->setObjectName(QStringLiteral("pluginsToggle"));
    log_ = new QPushButton(tr("查看日志"), this);
    log_->setObjectName(QStringLiteral("pluginsLog"));
    auto* openFolder = new QPushButton(tr("打开目录"), this);
    openFolder->setObjectName(QStringLiteral("pluginsOpenFolder"));
    auto* refresh = new QPushButton(tr("刷新"), this);
    refresh->setObjectName(QStringLiteral("pluginsRefresh"));
    for (auto* button : {toggle_, log_, openFolder, refresh}) actions->addWidget(button);
    layout->addLayout(actions);
    table_ = new QTableWidget(0, 7, this);
    table_->setObjectName(QStringLiteral("pluginsTable"));
    table_->setHorizontalHeaderLabels({tr("名称"), tr("ID"), tr("版本"), tr("来源"), tr("状态"), tr("原因"), tr("底层改动")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->setVisible(false);
    table_->verticalHeader()->setDefaultSectionSize(32);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    details_ = new QPlainTextEdit(this);
    details_->setObjectName(QStringLiteral("pluginsDetails"));
    details_->setReadOnly(true);
    settingsBox_ = new QGroupBox(tr("插件设置"), this);
    settingsBox_->setObjectName(QStringLiteral("pluginsSettingsBox"));
    auto* settingsLayout = new QVBoxLayout(settingsBox_);
    settingsLayout->setContentsMargins(0, 0, 0, 0);
    settings_ = new PluginPanelView([this](const QString& key) {
        return PluginPanelView::ReadPluginSetting(settingsPlugin_, key);
    }, settingsBox_);
    settings_->setObjectName(QStringLiteral("pluginsSettingsView"));
    settingsLayout->addWidget(settings_);
    settingsBox_->setVisible(false);
    connect(settings_, &PluginPanelView::SettingChanged, this, [this](const QString& key, const QJsonValue& value) {
        if (settingsPlugin_.empty() || !PluginPanelView::WritePluginSetting(settingsPlugin_, key, value)) return;
        NotifyPluginSettingChanged(QString::fromStdString(settingsPlugin_));
    });
    auto* split = new QSplitter(Qt::Vertical, this);
    split->addWidget(table_);
    split->addWidget(details_);
    split->addWidget(settingsBox_);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    split->setStretchFactor(2, 2);
    layout->addWidget(split, 1);
    connect(refresh, &QPushButton::clicked, this, [this] { Refresh(); });
    connect(toggle_, &QPushButton::clicked, this, [this] { ToggleSelected(); });
    connect(table_, &QTableWidget::itemSelectionChanged, this, [this] { UpdateSelection(); });
    connect(log_, &QPushButton::clicked, this, [this] {
        const auto* record = Selected();
        const auto path = record ? PluginLogPath(QString::fromStdString(record->id)) : QString{};
        if (!path.isEmpty() && QFileInfo::exists(path)) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    });
    connect(openFolder, &QPushButton::clicked, this, [this] {
        const auto* record = Selected();
        auto directory = record && !record->root.empty() ? QString::fromStdWString(record->root.wstring()) : UserPluginsDirectory();
        if (directory.isEmpty() || !QDir().mkpath(directory)) return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
    });
    Refresh();
}

const Plugins::PluginRecord* PluginsSettingsPage::Selected() const {
    const auto row = table_->currentRow();
    return row >= 0 && static_cast<std::size_t>(row) < records_.size() ? &records_[static_cast<std::size_t>(row)] : nullptr;
}

void PluginsSettingsPage::Refresh() {
    const auto* previous = Selected();
    const auto selected = previous ? previous->id : std::string{};
    records_ = ScanEditorPlugins(projectRoot_);
    mode_->setText(PluginSafeMode() ? (PluginSafeModeAutomatic()
        ? tr("安全模式（上两次启动没有完成，自动进入）：只加载内置插件。") : tr("安全模式：只加载内置插件。"))
        : PluginSafeModeUnsafe() ? tr("停用底层改动（上两次启动没有完成，自动进入）：改动编辑器底层的插件和官方插件的 hook 没有加载，其他插件照常。")
        : QString{});
    mode_->setVisible(PluginSafeMode() || PluginSafeModeUnsafe());
    const auto internals = Plugins::PluginInternalsSummaries(records_);
    const QSignalBlocker blocker(table_);
    table_->setRowCount(static_cast<int>(records_.size()));
    int current = -1;
    for (int row = 0; row < table_->rowCount(); ++row) {
        const auto& record = records_[static_cast<std::size_t>(row)];
        const QStringList cells{QString::fromStdString(record.name.empty() ? record.id : record.name),
            QString::fromStdString(record.id), QString::fromStdString(record.version), PluginLocationLabel(record.location),
            PluginStateLabel(record.state), PluginReason(record),
            QString::fromStdString(internals[static_cast<std::size_t>(row)])};
        for (int column = 0; column < cells.size(); ++column) {
            auto* item = new QTableWidgetItem(cells[column]);
            if (!record.root.empty()) item->setToolTip(QString::fromStdString(IO::PathUtf8(record.root)));
            table_->setItem(row, column, item);
        }
        if (record.id == selected) current = row;
    }
    table_->setCurrentCell(current, 0);
    UpdateSelection();
}

void PluginsSettingsPage::UpdateSelection() {
    const auto* record = Selected();
    // 设置区：只给这次运行里已经加载、清单有设置描述的插件。
    const auto layout = record ? PluginSettingsLayout(QString::fromStdString(record->id)) : QString{};
    const auto document = QJsonDocument::fromJson(layout.toUtf8());
    settingsPlugin_ = record && document.isObject() ? record->id : std::string{};
    if (!settingsPlugin_.empty()) settings_->SetLayout(document.object());
    settingsBox_->setVisible(!settingsPlugin_.empty());
    if (!record) {
        details_->clear();
        toggle_->setEnabled(false);
        toggle_->setText(tr("停用"));
        log_->setEnabled(false);
        return;
    }
    const auto id = QString::fromStdString(record->id);
    auto text = PluginDetailsText(*record);
    if (const auto reason = PluginReason(*record); !reason.isEmpty()) text += QStringLiteral("\n\n") + tr("原因：%1").arg(reason);
    const auto log = record->id == Plugins::kCorePluginId ? QString{} : PluginLogPath(id);
    if (!log.isEmpty()) text += QStringLiteral("\n") + tr("日志：%1").arg(QDir::toNativeSeparators(log));
    details_->setPlainText(text);
    log_->setEnabled(!log.isEmpty() && QFileInfo::exists(log));

    // 按钮随选中的插件变：自动停用的先“重新启用”；内置插件停用/启用入口；第三方插件“启用…”走确认框。
    if (record->state == Plugins::PluginState::AutoDisabled) {
        toggle_->setEnabled(!PluginReenabledPendingRestart(id));
        toggle_->setText(tr("重新启用"));
    } else if (CanDisablePluginEntries(*record)) {
        toggle_->setEnabled(true);
        toggle_->setText(PluginEntriesDisabledSetting(id) ? tr("启用") : tr("停用"));
    } else if (ThirdParty(*record) && Untested(*record)) {
        toggle_->setEnabled(true);
        toggle_->setText(tr("仍然尝试…"));
    } else if (ThirdParty(*record) && !Broken(record->state)) {
        const bool enabled = InEnabledList(id);
        toggle_->setEnabled(true);
        toggle_->setText(record->state == Plugins::PluginState::NeedsConsent ? tr("确认…") : enabled ? tr("停用") : tr("启用…"));
    } else {
        // core、项目目录插件（本版本只列出）、清单无效 / 不兼容 / 重名的插件。
        toggle_->setEnabled(false);
        toggle_->setText(tr("启用…"));
    }
}

void PluginsSettingsPage::ToggleSelected() {
    const auto* record = Selected();
    if (!record) return;
    const auto id = QString::fromStdString(record->id);
    if (record->state == Plugins::PluginState::AutoDisabled) {
        (void)ReenableAutoDisabledPlugin(id);
    } else if (CanDisablePluginEntries(*record)) {
        SetPluginEntriesDisabledSetting(id, !PluginEntriesDisabledSetting(id));
    } else if (ThirdParty(*record) && Untested(*record)) {
        // 只记下“仍然尝试”（内核自己的设置键）；启用照旧走确认框。
        const auto answer = QMessageBox::question(this, tr("仍然尝试"),
            tr("插件“%1”改动编辑器底层，作者没有在这一版编辑器上测过，可能让编辑器出错或崩溃。仍然要列为可以启用吗？")
                .arg(QString::fromStdString(record->name.empty() ? record->id : record->name)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) return;
        SetPluginTryUntested(id, true);
    } else if (ThirdParty(*record) && !Broken(record->state)) {
        if (record->state != Plugins::PluginState::NeedsConsent && InEnabledList(id)) {
            DisableThirdPartyPlugin(id);
        } else {
            PluginConsentDialog dialog(*record, this);
            if (dialog.exec() != QDialog::Accepted) return;
            if (const auto refused = EnableThirdPartyPlugin(*record); !refused.isEmpty()) {
                QMessageBox::warning(this, tr("启用插件"), refused);
            }
        }
    }
    Refresh();
}

} // namespace War3Map::QtApp
