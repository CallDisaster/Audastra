#pragma once

#include <QCoreApplication>
#include <QSettings>

namespace War3Map::QtCommon {

// 设置现在存不存得下来：写一项再删掉，看系统收不收。
inline bool CanStoreSettings() {
    if (QCoreApplication::organizationName().isEmpty()) return true; // 没有起名字的程序（测试）没有自己的设置
    QSettings settings;
    const auto key = QStringLiteral("app/writeCheck");
    settings.setValue(key, true);
    settings.sync();
    const bool stored = settings.status() == QSettings::NoError;
    settings.remove(key);
    return stored;
}

} // namespace War3Map::QtCommon
