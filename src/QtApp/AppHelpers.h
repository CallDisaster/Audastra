#pragma once

// QtApp 组装层内部的小工具（旧主窗口拆分后多个文件共用）。
#include "EditorProject.h"

#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <QStandardItemModel>
#include <QFile>
#include <QLabel>
#include <QObject>
#include <QString>
#include <QStringList>

#include <array>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace AppDetail {

inline bool HasUiCatalogConfig(const std::filesystem::path& candidate) {
    return War3Map::QtProject::EditorProject::HasUiCatalogConfig(candidate);
}

// 诊断表从 first 行起某一级别（“错误”“警告”）的“代码 · 说明”，最多 24 条；说明保留编译器给出的来源与行号。
inline QStringList DiagnosticLines(const War3Map::QtProject::EditorProject& project, int first, const QString& severity) {
    QStringList lines;
    const auto* model = project.diagnosticsModel_;
    for (int row = first; row < model->rowCount() && lines.size() < 24; ++row) {
        if (model->index(row, 0).data().toString() != severity) continue;
        lines << (model->index(row, 2).data().toString() + " · " + model->index(row, 3).data().toString()).left(4096);
    }
    return lines;
}

// 消息框放得下的说明：每条只写第一行，按行数收住，768 高的屏幕上点开“显示详情”以后，“确定”也还在屏幕里。
// 写不下的、编译器的整段日志和警告在 more 里，由“显示详情”显示：那里能滚动，也能选中复制。
struct NoticeText { QString title, body, more; };
inline NoticeText FitNotice(const QString& summary, const QStringList& details, const QStringList& warnings) {
    constexpr qsizetype kRows = 20, kRowLetters = 34, kLineLetters = 200;
    bool cut = false;
    const auto head = [&cut](const QString& line) {
        if (line.size() <= kLineLetters) return line;
        cut = true;
        return line.left(line.at(kLineLetters - 1).isHighSurrogate() ? kLineLetters - 1 : kLineLetters) + QStringLiteral("…");
    };
    NoticeText text{head(summary), {}, {}};
    QStringList lines, more;
    qsizetype rows = 0, left = 0;
    for (const auto& detail : details) {
        if (detail.contains(QLatin1Char('\n')) && !more.contains(detail)) more << detail;
        const auto first = detail.section(QLatin1Char('\n'), 0, 0);
        if (summary.contains(first)) continue; // 标题里有的不再写
        const auto line = head(first);
        if (lines.contains(line)) continue;
        const auto needs = 1 + line.size() / kRowLetters;
        if (left || rows + needs > kRows) { ++left; continue; }
        rows += needs;
        lines << line;
    }
    if (left) lines << QObject::tr("还有 %1 条，点“显示详情”看").arg(left);
    if (left || cut) more = details;
    if (!warnings.isEmpty()) more << QObject::tr("警告（%1 条）").arg(warnings.size()) + QLatin1Char('\n') + warnings.join(QLatin1Char('\n'));
    text.body = lines.join(QLatin1Char('\n'));
    text.more = more.join(QStringLiteral("\n\n"));
    return text;
}

inline std::filesystem::path NormalizeUiDataRoot(const std::filesystem::path& candidate) {
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(candidate, error);
    return (error ? candidate : absolute).lexically_normal();
}

inline constexpr std::array kObjectTypes{
    War3Map::ObjectData::ObjectType::Unit,
    War3Map::ObjectData::ObjectType::Ability,
    War3Map::ObjectData::ObjectType::Item,
    War3Map::ObjectData::ObjectType::Buff,
    War3Map::ObjectData::ObjectType::Upgrade,
    War3Map::ObjectData::ObjectType::Doodad,
    War3Map::ObjectData::ObjectType::Destructable,
};

inline std::vector<std::byte> ReadBytes(const std::filesystem::path& path) {
    QFile file(QString::fromStdWString(path.wstring()));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray bytes = file.readAll();
    const auto* begin = reinterpret_cast<const std::byte*>(bytes.constData());
    return {begin, begin + bytes.size()};
}

inline QString Utf8(const std::string& value) {
    return QString::fromUtf8(value);
}

inline QString DiagnosticLevel(War3Map::DiagnosticSeverity severity) {
    return War3Map::QtProject::EditorProject::DiagnosticLevel(severity);
}

} // namespace AppDetail
