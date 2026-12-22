#pragma once

#include "ApplicationPaths.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryFile>

namespace War3Map::QtCommon {

// 编辑器自己的 Map 文件夹：联机下载的地图、聊天记录和保存备份都放这里，不占系统盘。
// 在安装目录里；装在不能写的地方（例如 Program Files）时退回用户数据目录。只判断位置，不创建文件夹。
[[nodiscard]] inline QString MapLibraryRoot() {
    static const QString root = [] {
        const QDir install(InstallationRoot());
        const auto folder = install.filePath(QStringLiteral("Map"));
        QTemporaryFile probe(QDir(QFileInfo(folder).isDir() ? folder : install.path()).filePath(QStringLiteral(".write-test-XXXXXX")));
        return probe.open() ? folder
            : QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath(QStringLiteral("Audastra/Map"));
    }();
    return root;
}

// 0.7 及以前的默认备份位置；用默认设置的作者升级后，里面的备份搬到 Map/backups。
[[nodiscard]] inline QString FormerMapBackupDirectory() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath(QStringLiteral("Audastra/backups"));
}

} // namespace War3Map::QtCommon
