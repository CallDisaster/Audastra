#include "RecoveryPoints.h"
#include "../QtCommon/MapLibrary.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/Services/MapTestCopyRegistry.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>

namespace War3Map::QtProject {
namespace {
constexpr int kKeepDays = 30;
constexpr int kTitleLength = 60;
// 地图名.recovery-进程号-1a2b.forge；0.8.2 及以前是一串编号。
constexpr char kPointName[] = "(?:(.+)\\.recovery-([0-9]+)-[0-9a-f]{4}|[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12})\\.forge";

QRegularExpressionMatch MatchPoint(const QString& name) {
    static const QRegularExpression point(QRegularExpression::anchoredPattern(QLatin1String(kPointName)));
    return point.match(name);
}

QString Text(const std::filesystem::path& path) { return QString::fromStdWString(path.wstring()); }

bool SamePath(const QString& left, const QString& right) {
    return QDir::cleanPath(left).compare(QDir::cleanPath(right), Qt::CaseInsensitive) == 0;
}

// 大小写、短文件名、链接过来的文件夹：写法不同，也可能是同一个文件。
std::filesystem::path Actual(const std::filesystem::path& file) {
    std::error_code error;
    auto actual = std::filesystem::weakly_canonical(file, error);
    return error ? file : actual;
}

// 以前的版本能把工程存到恢复点那个文件上。清单里写着不是恢复点的，是作者的东西；读不出清单的是没写完的恢复点。
bool HoldsAuthorProject(const QString& file) {
    const auto archive = Mpq::MpqArchive::OpenReadOnly(file.toStdWString());
    if (!archive.Succeeded() || !archive.value) return false;
    const auto json = archive.value->ReadFileBounded("project.json", 64u * 1024 * 1024);
    if (!json.Succeeded() || !json.value) return false;
    const auto recovery = QJsonDocument::fromJson(QByteArray(reinterpret_cast<const char*>(json.value->data()),
        static_cast<qsizetype>(json.value->size()))).object().value(QStringLiteral("recovery"));
    return recovery.isBool() && !recovery.toBool();
}

// 每个恢复点接着哪几个，按文件名记在设置里
QString ContinuesKey(const QString& point) { return QStringLiteral("project/recoveryContinues/") + QFileInfo(point).fileName(); }

// 进程号会被后来的程序重新用上：比文件还晚启动的不是写它的那个。
bool WriterRunning(const QFileInfo& point) {
    const auto process = MatchPoint(point.fileName()).captured(2).toUInt();
    const auto started = process ? Services::DescribeMapTestProcess(process).created : 0;
    constexpr qint64 kFileTimeEpochMs = 11644473600000; // 1601 到 1970
    return started && started <= static_cast<quint64>(point.lastModified().toMSecsSinceEpoch() + kFileTimeEpochMs) * 10000;
}
} // namespace

QString RecoveryFolder() { return QDir(QtCommon::MapLibraryRoot()).filePath(QStringLiteral("recovery")); }

QString FormerRecoveryFolder() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("recovery"));
}

std::filesystem::path NewRecoveryPoint(const std::filesystem::path& map) {
    auto title = QString::fromStdWString(map.stem().wstring()).left(kTitleLength);
    if (!title.isEmpty() && title.back().isHighSurrogate()) title.chop(1);
    const auto start = QDir(RecoveryFolder()).filePath((title.isEmpty() ? QStringLiteral("map") : title) + QStringLiteral(".recovery-")
        + QString::number(QCoreApplication::applicationPid()) + QLatin1Char('-'));
    QString path;
    do path = start + QStringLiteral("%1.forge").arg(QRandomGenerator::global()->bounded(0x10000), 4, 16, QLatin1Char('0'));
    while (QFileInfo::exists(path));
    return path.toStdWString();
}

QString RecoveryPointTitle(const QString& point) {
    const auto name = QFileInfo(point).fileName();
    const auto title = MatchPoint(name).captured(1);
    return title.isEmpty() ? name : title;
}

bool HoldsUnsavedEdits(const QString& point) { return !MatchPoint(QFileInfo(point).fileName()).captured(2).isEmpty(); }

bool IsRecoveryPointFile(const std::filesystem::path& file) {
    const auto actual = Actual(file);
    const auto in = [&actual](const QString& folder) {
        std::error_code missing;
        return SamePath(Text(actual.parent_path()), folder)
            || std::filesystem::equivalent(actual.parent_path(), std::filesystem::path(folder.toStdWString()), missing);
    };
    return MatchPoint(Text(actual.filename())).hasMatch() && (in(RecoveryFolder()) || in(FormerRecoveryFolder()));
}

bool IsLeftRecoveryPoint(const QString& point) {
    const auto actual = Actual(point.toStdWString());
    return IsRecoveryPointFile(actual) && !WriterRunning(QFileInfo(Text(actual)));
}

QString RecoveryPointToOffer(const QString& folder, const QString& latest, const QStringList& forgotten) {
    const auto wanted = [&](const QFileInfo& file) { return !WriterRunning(file) && !forgotten.contains(file.absoluteFilePath(), Qt::CaseInsensitive); };
    const QFileInfo last(latest);
    if (!latest.isEmpty() && last.isFile() && last.suffix().compare(QLatin1String("forge"), Qt::CaseInsensitive) == 0
        && wanted(last)) return last.absoluteFilePath();
    for (const auto& file : QDir(folder).entryInfoList(QDir::Files, QDir::Time)) // 新的在前
        if (MatchPoint(file.fileName()).hasMatch() && wanted(file)) return file.absoluteFilePath();
    return {};
}

void NoteContinuedPoint(const QString& point, const QString& restored) {
    QSettings settings;
    settings.setValue(ContinuesKey(point), QStringList(restored) + settings.value(ContinuesKey(restored)).toStringList());
}

void RemoveRecoveryPoint(const QString& point, bool saved) {
    QSettings settings;
    QStringList points(point);
    if (saved) points += settings.value(ContinuesKey(point)).toStringList();
    for (const auto& file : std::as_const(points)) {
        if (file != point && (!IsLeftRecoveryPoint(file) || HoldsAuthorProject(file))) continue;
        QFile::remove(file);
        settings.remove(ContinuesKey(file));
    }
}

int RemoveOldRecoveryPoints(const QString& folder, const QStringList& keep, const QDateTime& now) {
    // 写到一半断电会留下没写完的新恢复点，和还没来得及删的上一个。
    static const QRegularExpression ours(QRegularExpression::anchoredPattern(QLatin1String(kPointName)
        + QStringLiteral("(?:\\.backup-[0-9-]+\\.forge)?|\\.forge-project-stage-[0-9-]+\\.forge|\\.forge-candidate-[0-9-]+\\.tmp")));
    int removed = 0;
    if (folder.isEmpty()) return removed;
    for (const auto& file : QDir(folder).entryInfoList(QDir::Files | QDir::Hidden | QDir::NoSymLinks))
        if (ours.match(file.fileName()).hasMatch() && file.lastModified() < now.addDays(-kKeepDays) && !WriterRunning(file)
            && std::none_of(keep.begin(), keep.end(), [&](const QString& path) { return SamePath(file.filePath(), path); })
            && !HoldsAuthorProject(file.filePath()) && QFile::remove(file.filePath())) {
            QSettings().remove(ContinuesKey(file.filePath())); ++removed;
        }
    return removed;
}

} // namespace War3Map::QtProject
