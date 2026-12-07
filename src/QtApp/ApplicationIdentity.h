#pragma once

#include <QCoreApplication>
#include <QGuiApplication>
#include "Brand/ApplicationBrand.h"
#include "AudastraVersion.generated.h"
#include "War3MapCore/ApplicationPaths.h"

namespace War3Map::QtApp {

// 产品身份决定 Qt 的设置与数据目录；本地开发版改名不迁移或删除旧目录。
// 设置档同时登记到核心，进程里 QSettings()、OpenEditorSettings() 和核心直接读注册表的地方都用同一个档。
// 档名须已校验（IsValidEditorSettingsProfile）。
inline void ConfigureApplicationIdentity(const QString& settingsProfile = {}) {
    [[maybe_unused]] const bool accepted = SetEditorSettingsProfile(settingsProfile.toStdString());
    QCoreApplication::setApplicationName(QString::fromStdString(EditorSettingsApplicationName()));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("Audastra"));
    QGuiApplication::setWindowIcon(UiKit::ApplicationIcon());
    QCoreApplication::setOrganizationName(QStringLiteral("CallDisaster"));
    QCoreApplication::setApplicationVersion(QString::fromUtf8(War3Map::BuildInfo::Version.data(),
        static_cast<qsizetype>(War3Map::BuildInfo::Version.size())));
}

} // namespace War3Map::QtApp
