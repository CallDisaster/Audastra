#include "PluginsSettingsPage.h"

#include "EditorPlugins.h"
#include "War3MapCore/IO/FileBytes.h"

#include <QDesktopServices>
#include <QDir>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace War3Map::QtApp {

PluginsSettingsPage::PluginsSettingsPage(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("pluginsSettingsPage"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* actions = new QHBoxLayout;
    mode_ = new QLabel(this);
    mode_->setObjectName(QStringLiteral("pluginsSafeMode"));
    actions->addWidget(mode_);
    actions->addStretch();
    auto* openFolder = new QPushButton(tr("打开用户插件目录"), this);
    openFolder->setObjectName(QStringLiteral("pluginsOpenUserFolder"));
    auto* refresh = new QPushButton(tr("刷新"), this);
    refresh->setObjectName(QStringLiteral("pluginsRefresh"));
    toggle_ = new QPushButton(tr("停用"), this);
    toggle_->setObjectName(QStringLiteral("pluginsToggle"));
    actions->addWidget(toggle_);
    actions->addWidget(openFolder);
    actions->addWidget(refresh);
    layout->addLayout(actions);
    table_ = new QTableWidget(0, 6, this);
    table_->setObjectName(QStringLiteral("pluginsTable"));
    table_->setHorizontalHeaderLabels({tr("名称"), tr("ID"), tr("版本"), tr("来源"), tr("状态"), tr("原因")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->setVisible(false);
    table_->verticalHeader()->setDefaultSectionSize(32);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    layout->addWidget(table_, 1);
    connect(refresh, &QPushButton::clicked, this, [this] { Refresh(); });
    connect(toggle_, &QPushButton::clicked, this, [this] { ToggleSelected(); });
    connect(table_, &QTableWidget::itemSelectionChanged, this, [this] { UpdateToggle(); });
    connect(openFolder, &QPushButton::clicked, this, [] {
        const auto directory = UserPluginsDirectory();
        if (directory.isEmpty() || !QDir().mkpath(directory)) return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
    });
    Refresh();
}

void PluginsSettingsPage::Refresh() {
    const auto selected = table_->currentRow() >= 0 && table_->item(table_->currentRow(), 1)
        ? table_->item(table_->currentRow(), 1)->text() : QString{};
    const auto records = ScanEditorPlugins();
    mode_->setText(PluginSafeMode() ? tr("安全模式：只加载内置插件。") : QString{});
    mode_->setVisible(PluginSafeMode());
    table_->setRowCount(static_cast<int>(records.size()));
    for (int row = 0; row < table_->rowCount(); ++row) {
        const auto& record = records[static_cast<std::size_t>(row)];
        const QStringList cells{QString::fromStdString(record.name.empty() ? record.id : record.name),
            QString::fromStdString(record.id), QString::fromStdString(record.version), PluginLocationLabel(record.location),
            PluginStateLabel(record.state), PluginReason(record)};
        for (int column = 0; column < cells.size(); ++column) {
            auto* item = new QTableWidgetItem(cells[column]);
            if (!record.root.empty()) item->setToolTip(QString::fromStdString(IO::PathUtf8(record.root)));
            table_->setItem(row, column, item);
        }
        table_->item(row, 1)->setData(Qt::UserRole, CanDisablePluginEntries(record));
        if (cells[1] == selected) table_->setCurrentCell(row, 0);
    }
    UpdateToggle();
}

void PluginsSettingsPage::UpdateToggle() {
    const auto* id = table_->currentRow() >= 0 ? table_->item(table_->currentRow(), 1) : nullptr;
    const bool togglable = id && id->data(Qt::UserRole).toBool();
    toggle_->setEnabled(togglable);
    toggle_->setText(togglable && PluginEntriesDisabledSetting(id->text()) ? tr("启用") : tr("停用"));
}

void PluginsSettingsPage::ToggleSelected() {
    const auto* id = table_->currentRow() >= 0 ? table_->item(table_->currentRow(), 1) : nullptr;
    if (!id || !id->data(Qt::UserRole).toBool()) return;
    SetPluginEntriesDisabledSetting(id->text(), !PluginEntriesDisabledSetting(id->text()));
    Refresh();
}

} // namespace War3Map::QtApp
