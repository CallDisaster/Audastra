#include "MainWindow.h"

#include <QHash>
#include <QInputDialog>
#include <QMessageBox>

// “移除插件数据”：命令面板、开图提示和插件页共用。选插件、确认后交给工程层（一次资源修改，进撤销栈，保存时生效）。
void MainWindow::RemovePluginDataInteractive(const QString& requested) {
    QStringList candidates;
    QHash<QString, qsizetype> counts;
    for (const auto& data : project_->PluginDataInMap()) {
        if (data.present) continue;
        candidates << data.pluginId;
        counts.insert(data.pluginId, data.members.size());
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
        ShowStatusMessage(tr("这张图里没有不在的插件“%1”的数据。").arg(plugin));
        return;
    }
    const auto answer = QMessageBox::question(this, tr("移除插件数据"),
        tr("删除插件“%1”留在这张图里的 %2 个文件（含它的脚本段缓存）。可以撤销；保存时脚本按没有这个插件重新生成。")
            .arg(plugin).arg(counts.value(plugin)));
    if (answer != QMessageBox::Yes) return;
    if (const auto problem = project_->RemovePluginData(plugin); !problem.isEmpty()) {
        QMessageBox::warning(this, tr("移除插件数据"), problem);
        return;
    }
    ShowStatusMessage(tr("已移除插件“%1”的数据，保存地图时生效。").arg(plugin));
}
