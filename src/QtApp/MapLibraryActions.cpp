#include "MainWindow.h"

#include "../QtCommon/MapLibrary.h"
#include "AgentController.h"
#include "AgentSessionStore.h"
#include "MapBackupMigrationService.h"
#include "RecoveryPoints.h"
#include "TemporaryLeftovers.h"
#include "War3MapCore/ApplicationPaths.h"
#include "War3MapCore/Feedback/RunLog.h"

#include <QSettings>
#include <QThread>

using namespace War3Map;

// 编辑器目录里的 Map：联机的地图、聊天记录和保存备份。以前的版本把备份放在系统盘的用户数据里，
// 没有另外指定备份目录的作者升级后，旧备份在后台搬过来；一次搬不完的下次启动接着搬。
void MainWindow::PrepareMapLibrary() {
    (void)QDir().mkpath(QtCommon::MapLibraryRoot());
    // 测试用的设置档和没有发布清单的开发构建不动作者的旧备份。
    if (!EditorSettingsProfile().empty() || !QFileInfo::exists(QDir(QtCommon::InstallationRoot()).filePath(QStringLiteral("update-manifest.json")))) return;
    const QSettings settings;
    if (!settings.value(QStringLiteral("mapSave/backupDirectory")).toString().trimmed().isEmpty()) return;
    const auto former = QtCommon::FormerMapBackupDirectory();
    if (!QFileInfo(former).isDir() || QDir(former).isEmpty(QDir::Files | QDir::NoDotAndDotDot)) return;
    bool valid = false;
    const auto limit = settings.value(QStringLiteral("mapSave/backupLimit"), 10).toInt(&valid);
    if (auto* migration = Agent::MapBackupMigrationService::Application())
        migration->Submit({former, QDir(QtCommon::MapLibraryRoot()).filePath(QStringLiteral("backups")),
            static_cast<std::size_t>(valid && limit >= 0 && limit <= 1000 ? limit : 10), {}});
}

// 以前留下、没人用了的：一直没人恢复的恢复点，异常退出时临时文件夹里解出来的地图数据，助手每一轮的任务记录。
// 测试用的设置档不知道作者那边正提示着哪一个恢复点，不清。
void MainWindow::SweepOldLeftovers() {
    QtProject::MarkEditorRunning();
    if (!EditorSettingsProfile().empty()) return;
    auto* worker = QThread::create([folders = QStringList{QtProject::RecoveryFolder(), QtProject::FormerRecoveryFolder()},
        // 下次还会提示的那一个，放多久都不清
        keep = QStringList{RecoveryToOffer(), QString::fromStdWString(project_->recoveryNoticePath_.wstring()),
            QString::fromStdWString(project_->restoredRecoveryPath_.wstring())},
        history = Agent::AgentController::DefaultHistoryDirectory()] {
        int removed = 0;
        for (const auto& folder : folders) removed += QtProject::RemoveOldRecoveryPoints(folder, keep, QDateTime::currentDateTime());
        if (removed) RunLog::Info("恢复", "清掉 " + std::to_string(removed) + " 个放了三十天的恢复工程");
        // 别的窗口开着时，临时文件夹里的可能是它正在用的，等下次
        removed = QtProject::AnotherEditorRunning() ? 0 : QtProject::RemoveTemporaryLeftovers(QDir::tempPath(), QDateTime::currentDateTime());
        if (removed) RunLog::Info("恢复", "清掉临时文件夹里 " + std::to_string(removed) + " 个以前留下的文件夹");
        removed = Agent::AgentSessionStore(history).RemoveOldRunRecords(QDateTime::currentDateTime());
        if (removed) RunLog::Info("助手", "清掉 " + std::to_string(removed) + " 份放了三十天的任务记录");
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowestPriority);
}
