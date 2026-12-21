#include "MainWindow.h"
#include "AbsentPlugins.h"
#include "EditorPluginReliability.h"
#include "Widgets/ProblemList.h"

#include "War3MapCore/Script/ScriptSections.h"
#include "../QtCommon/DiagnosticTimings.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHash>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QSet>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStandardItemModel>
#include <QVBoxLayout>

namespace {
// 开图提示所在的“来源”列文字；行内“查看…”按这一列和代码认行，插件 id 存在第一列。
constexpr int kPluginIdRole = Qt::UserRole + 17;
}

QString MainWindow::PluginDataNoticeSubsystem() {
    return tr("插件数据");
}

// 开图提示（P3 设计 B）：每个不在的插件一条，写插件、状态和重建脚本时会插入几行；行内“查看…”。
// 打开地图、保存提交和资源变化（移除插件数据、撤销）后重算；文字没变就不动问题列表。
void MainWindow::RefreshPluginDataNotices() {
    War3Map::QtCommon::DiagnosticTimingScope refreshTiming("refresh-plugin-data-notices");
    auto* model = project_->diagnosticsModel_;
    const auto subsystem = PluginDataNoticeSubsystem();
    const auto summaries = War3Map::QtApp::AbsentPluginSummaries(*project_);
    QStringList wanted, current;
    for (const auto& summary : summaries) wanted << War3Map::QtApp::AbsentPluginNotice(summary);
    for (int row = 0; row < model->rowCount(); ++row)
        if (model->index(row, 1).data().toString() == subsystem) current << model->index(row, 3).data().toString();
    if (wanted == current) return;
    std::vector<War3Map::Diagnostic> diagnostics;
    for (std::size_t index = 0; index < summaries.size(); ++index) {
        const bool broken = summaries[index].hasCache && !summaries[index].lines;
        diagnostics.push_back({broken ? War3Map::DiagnosticSeverity::Warning : War3Map::DiagnosticSeverity::Info, {},
            "PLUGIN_DATA_ABSENT", wanted[static_cast<qsizetype>(index)].toStdString(), std::nullopt});
    }
    project_->ReplaceDiagnostics(subsystem, std::move(diagnostics));
    std::size_t next = 0;
    for (int row = 0; row < model->rowCount() && next < summaries.size(); ++row) {
        if (model->index(row, 1).data().toString() != subsystem) continue;
        model->item(row, 0)->setData(summaries[next++].pluginId, kPluginIdRole);
        model->item(row, 3)->setData(tr("查看…"), War3Map::UiKit::ProblemList::ActionRole);
    }
}

void MainWindow::RefreshPluginStartupNotices() {
    auto* model = project_->diagnosticsModel_;
    const auto subsystem = tr("插件状态");
    const auto notices = War3Map::QtApp::PluginStartupNotices();
    QStringList wanted, current;
    for (const auto& notice : notices) wanted << notice.text;
    for (int row = 0; row < model->rowCount(); ++row)
        if (model->index(row, 1).data().toString() == subsystem) current << model->index(row, 3).data().toString();
    if (wanted == current) return;
    std::vector<War3Map::Diagnostic> diagnostics;
    for (const auto& notice : notices)
        diagnostics.push_back({War3Map::DiagnosticSeverity::Warning, {}, notice.code.toStdString(), notice.text.toStdString(), std::nullopt});
    project_->ReplaceDiagnostics(subsystem, std::move(diagnostics));
    for (int row = 0; row < model->rowCount(); ++row)
        if (model->index(row, 1).data().toString() == subsystem)
            model->item(row, 3)->setData(tr("设置…"), War3Map::UiKit::ProblemList::ActionRole);
    // 官方插件包装坏了：问题列表之外，状态栏也说一句，免得作者只看到功能突然没了。
    for (const auto& notice : notices)
        if (notice.code == QStringLiteral("PLUGIN_PACKAGE_INCOMPLETE") && !current.contains(notice.text)) {
            ShowStatusMessage(notice.text);
            break;
        }
}

QString MainWindow::PluginDataNoticePlugin(const QModelIndex& index) const {
    if (index.siblingAtColumn(1).data().toString() != PluginDataNoticeSubsystem()) return {};
    return index.siblingAtColumn(0).data(kPluginIdRole).toString();
}

// “查看”：只读显示插件留在图里的文件和缓存里的段原文（重建脚本时原样插回的就是这些行），可以从这里移除。
void MainWindow::ShowPluginData(const QString& pluginId) {
    const auto summaries = War3Map::QtApp::AbsentPluginSummaries(*project_);
    const auto found = std::find_if(summaries.begin(), summaries.end(),
        [&](const auto& summary) { return summary.pluginId == pluginId; });
    if (found == summaries.end()) {
        ShowStatusMessage(tr("这张图里没有不在的%1的数据。").arg(War3Map::QtApp::PluginMentionText(pluginId)));
        return;
    }
    QString text;
    for (const auto& data : project_->PluginDataInMap()) {
        if (data.pluginId != pluginId) continue;
        text += tr("文件") + QLatin1Char('\n');
        for (const auto& member : data.members) text += QStringLiteral("  ") + member + QLatin1Char('\n');
    }
    if (const auto cache = project_->ReadPluginCache(pluginId); cache.Succeeded() && cache.value && *cache.value) {
        const auto& value = **cache.value;
        text += QLatin1Char('\n') + tr("脚本段缓存（插件版本 %1）").arg(QString::fromStdString(value.pluginVersion)) + QLatin1Char('\n');
        for (const auto& section : value.sections) {
            text += QLatin1Char('\n') + tr("段 %1（%2）").arg(QString::fromStdString(section.id), QString::fromStdString(section.language))
                + QLatin1Char('\n');
            for (std::size_t anchor = 0; anchor < section.anchors.size(); ++anchor) {
                if (section.anchors[anchor].empty()) continue;
                const auto name = War3Map::Script::ScriptAnchorName(static_cast<War3Map::Script::ScriptAnchor>(anchor));
                text += QStringLiteral("[") + QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())) + QStringLiteral("]\n")
                    + QString::fromStdString(section.anchors[anchor]);
            }
        }
    } else if (found->hasCache) {
        text += QLatin1Char('\n') + tr("脚本段缓存不能用：%1").arg(found->cacheProblem) + QLatin1Char('\n');
    }
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("pluginDataDialog"));
    dialog.setWindowTitle(tr("插件数据：%1").arg(pluginId));
    auto* layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(War3Map::QtApp::AbsentPluginNotice(*found), &dialog));
    auto* view = new QPlainTextEdit(text, &dialog);
    view->setObjectName(QStringLiteral("pluginDataText"));
    view->setReadOnly(true);
    view->setLineWrapMode(QPlainTextEdit::NoWrap);
    view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(view, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* remove = buttons->addButton(tr("移除插件数据…"), QDialogButtonBox::ActionRole);
    remove->setObjectName(QStringLiteral("pluginDataRemove"));
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    bool removeRequested = false;
    connect(remove, &QPushButton::clicked, &dialog, [&dialog, &removeRequested] { removeRequested = true; dialog.accept(); });
    layout->addWidget(buttons);
    dialog.resize(720, 480);
    dialog.exec();
    if (removeRequested) RemovePluginDataInteractive(pluginId);
}

// “移除插件数据”：命令面板、开图提示和插件页共用。选插件、确认后交给工程层（一次资源修改，进撤销栈，保存时生效）。
void MainWindow::RemovePluginDataInteractive(const QString& requested) {
    QStringList candidates;
    QHash<QString, qsizetype> counts;
    QSet<QString> cached;
    for (const auto& data : project_->PluginDataInMap()) {
        if (data.present) continue;
        candidates << data.pluginId;
        counts.insert(data.pluginId, data.members.size());
        if (data.hasCache) cached.insert(data.pluginId);
    }
    if (candidates.isEmpty()) {
        ShowStatusMessage(tr("这张图里没有不在的插件留下的数据。"));
        return;
    }
    QString plugin = requested;
    if (plugin.isEmpty()) {
        if (candidates.size() == 1) {
            plugin = candidates.front();
        } else {
            bool chosen = false;
            plugin = QInputDialog::getItem(this, tr("移除插件数据"), tr("插件"), candidates, 0, false, &chosen);
            if (!chosen) return;
        }
    }
    if (!candidates.contains(plugin)) {
        ShowStatusMessage(tr("这张图里没有不在的%1的数据。").arg(War3Map::QtApp::PluginMentionText(plugin)));
        return;
    }
    // 没有脚本段缓存时编辑器认不出它以前写进脚本的代码：如实说这次不会改脚本。
    const auto mention = War3Map::QtApp::PluginMentionText(plugin);
    const auto answer = QMessageBox::question(this, tr("移除插件数据"), cached.contains(plugin)
        ? tr("删除%1留在这张图里的 %2 个文件（含它的脚本段缓存）。可以撤销；保存时脚本按没有这个插件重新生成。")
            .arg(mention).arg(counts.value(plugin))
        : tr("删除%1留在这张图里的 %2 个文件。可以撤销。它没有脚本段缓存，这次移除不会改脚本；"
             "如果它以前往脚本里写过代码，编辑器认不出，会留在脚本里。").arg(mention).arg(counts.value(plugin)));
    if (answer != QMessageBox::Yes) return;
    if (const auto problem = project_->RemovePluginData(plugin); !problem.isEmpty()) {
        QMessageBox::warning(this, tr("移除插件数据"), problem);
        return;
    }
    ShowStatusMessage(tr("已移除%1的数据，保存地图时生效。").arg(War3Map::QtApp::PluginMentionText(plugin)));
}
