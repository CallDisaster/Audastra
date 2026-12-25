#include "UpdateLeftovers.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>

namespace War3Map::QtUpdate {
namespace {
constexpr int kDownloadDays = 1;
constexpr int kInstallerDays = 30;

int RemoveFolders(const QString& root, const QRegularExpression& folder, const QRegularExpression& file, const QDateTime& before) {
    int removed = 0;
    if (root.isEmpty()) return removed;
    for (const auto& candidate : QDir(root).entryInfoList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot)) {
        if (!folder.match(candidate.fileName()).hasMatch() || candidate.isSymLink() || candidate.isJunction()
            || candidate.lastModified() >= before) continue;
        const auto entries = QDir(candidate.filePath()).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        const bool known = std::all_of(entries.begin(), entries.end(), [&](const QFileInfo& entry) {
            return entry.isFile() && !entry.isSymLink() && entry.lastModified() < before && file.match(entry.fileName()).hasMatch();
        });
        // 有程序开着的文件删不掉：这次留下，下次启动再清
        if (known && std::all_of(entries.begin(), entries.end(), [](const QFileInfo& entry) { return QFile::remove(entry.filePath()); })
            && QDir().rmdir(candidate.filePath())) ++removed;
    }
    return removed;
}
} // namespace

int RemoveUpdateLeftovers(const QString& downloadRoot, const QString& installerRoot, const QDateTime& now) {
    static const QRegularExpression download(QStringLiteral("^download-[A-Za-z0-9]{6}$"));
    static const QRegularExpression downloaded(QStringLiteral("^(?:package\\.zip|update-manifest\\.json)(?:\\.[A-Za-z0-9]{3,6})?$"));
    static const QRegularExpression installer(QStringLiteral("^%1[A-Za-z0-9]{6}$").arg(QLatin1String(kInstallerFolderPrefix)));
    static const QRegularExpression installed(QStringLiteral(
        "^(?:audastra-updater\\.exe|baseline\\.(?:json|sig)|updater-(?:result\\.json|error\\.log)|(?:msvcp|vcruntime|concrt)140[a-z0-9_]*\\.dll)$"),
        QRegularExpression::CaseInsensitiveOption);
    return RemoveFolders(downloadRoot, download, downloaded, now.addDays(-kDownloadDays))
        + RemoveFolders(installerRoot, installer, installed, now.addDays(-kInstallerDays));
}

} // namespace War3Map::QtUpdate
