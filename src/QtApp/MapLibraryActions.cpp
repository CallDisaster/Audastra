#include "MainWindow.h"

#include "../QtCommon/MapLibrary.h"
#include "MapBackupMigrationService.h"
#include "War3MapCore/ApplicationPaths.h"

#include <QSettings>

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
