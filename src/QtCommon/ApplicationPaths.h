#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include "War3MapCore/ApplicationPaths.h"

namespace War3Map::QtCommon {

// 本进程设置档（War3MapCore/ApplicationPaths.h）里的编辑器设置；编辑器与独立 MCP 读同一份。
inline QSettings OpenEditorSettings() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope,
        QString::fromLatin1(kEditorSettingsOrganization), QString::fromStdString(EditorSettingsApplicationName()));
}

// 便携包的可写产品目录是 root/bin 的父目录；开发构建只使用 EXE 自己的目录。
inline QString InstallationRoot() {
    return QString::fromStdWString(InstallationRootFromExecutableDirectory(
        std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString())).wstring());
}

} // namespace War3Map::QtCommon
