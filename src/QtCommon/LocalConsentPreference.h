#pragma once

#include <QSettings>

namespace War3Map::QtCommon {

// 同意必须来自明确的本机勾选值；未知类型或非空字符串不能推断成同意。
inline bool ReadExplicitLocalConsent(QSettings& settings, const QString& key) {
    if (!settings.group().isEmpty()) return false;
    const auto value = settings.value(key);
    if (value.metaType().id() == QMetaType::Bool) return value.toBool();
    return value.metaType().id() == QMetaType::QString && value.toString() == QStringLiteral("true");
}

// 默认开启的本机开关（作者 12-04 决定错误日志上传默认开启）：没有写过时为开；明确写过 true/false 照写的值；
// 未知类型或其他字符串一律按关闭，不能从异常值推断成同意。
inline bool ReadDefaultOnLocalConsent(QSettings& settings, const QString& key) {
    if (!settings.group().isEmpty()) return false;
    if (!settings.contains(key)) return true;
    const auto value = settings.value(key);
    if (value.metaType().id() == QMetaType::Bool) return value.toBool();
    return value.metaType().id() == QMetaType::QString && value.toString() == QStringLiteral("true");
}

} // namespace War3Map::QtCommon
