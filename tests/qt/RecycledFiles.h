#pragma once

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QStorageInfo>
#include <QString>

#include <cstring>

// 测试里放进系统回收站的文件：按原来所在的文件夹找回来，读出内容，再从回收站里拿掉，不留在机器上。
namespace RecycledFiles {

// $I 开头的条目记着原来的路径：Windows 10 起先写长度，再写 UTF-16 文字；更早的是定长。
inline QString OriginalPath(const QByteArray& entry) {
    if (entry.size() < 28) return {};
    qint64 version = 0;
    std::memcpy(&version, entry.constData(), sizeof(version));
    const auto* text = reinterpret_cast<const char16_t*>(entry.constData() + (version >= 2 ? 28 : 24));
    const auto units = (entry.size() - (version >= 2 ? 28 : 24)) / 2;
    const auto path = QString::fromUtf16(text, units);
    return QDir::fromNativeSeparators(path.left(path.indexOf(QChar(0))));
}

// 原来的文件名 → 内容。
inline QMap<QString, QByteArray> Take(const QString& folder) {
    QMap<QString, QByteArray> found;
    const QDir bin(QStorageInfo(folder).rootPath() + QStringLiteral("/$Recycle.Bin"));
    const auto prefix = QDir::fromNativeSeparators(QFileInfo(folder).absoluteFilePath()) + QLatin1Char('/');
    for (const auto& owner : bin.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        const QDir entries(owner.absoluteFilePath());
        for (const auto& name : entries.entryList({QStringLiteral("$I*")}, QDir::Files | QDir::Hidden | QDir::System)) {
            QFile note(entries.filePath(name));
            if (!note.open(QIODevice::ReadOnly)) continue;
            const auto original = OriginalPath(note.readAll());
            note.close();
            if (!original.startsWith(prefix, Qt::CaseInsensitive)) continue;
            QFile content(entries.filePath(QStringLiteral("$R") + name.mid(2)));
            if (content.open(QIODevice::ReadOnly)) found.insert(QFileInfo(original).fileName(), content.readAll());
            content.close();
            content.remove();
            note.remove();
        }
    }
    return found;
}

} // namespace RecycledFiles
