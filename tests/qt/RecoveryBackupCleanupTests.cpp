#include "RecoveryBackupCleanup.h"
#include "RecoveryPoints.h"
#include "War3MapCore/Hash.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <Windows.h>

namespace {
std::filesystem::path Path(const QString& value) { return value.toStdWString(); }
bool Write(const QString& name, const QByteArray& bytes) {
    QFile file(name);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
std::string Sha(const QString& name) {
    const auto sha = War3Map::Sha256File(Path(name));
    return sha.Succeeded() ? *sha.value : std::string{};
}
} // namespace

class RecoveryBackupCleanupTests : public QObject {
    Q_OBJECT
private slots:
    void ConfirmedOldCopyIsDeletedWhileCurrentStays();
    void ChangedCurrentOrOldCopyIsKept();
    void MissingCurrentAndForeignBackupAreKept();
    void HardLinkedBackupIsKept();
    void PointsAreNamedAfterTheMap();
    void OffersWhatAnAbnormalExitLeft();
    void OnlyOwnOldPointsAreCleared();
};

void RecoveryBackupCleanupTests::ConfirmedOldCopyIsDeletedWhileCurrentStays() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto target = directory.filePath("recovery.forge");
    const auto backup = directory.filePath("recovery.forge.backup-1-2-3.forge");
    QVERIFY(Write(target, "new recovery")); QVERIFY(Write(backup, "old recovery"));
    const auto currentSha = Sha(target); const auto previousSha = Sha(backup);
    War3Map::ProjectSaveResult result{Path(target), currentSha, 1, Path(backup)};
    const auto cleanup = War3Map::QtProject::CleanupConfirmedRecoveryBackup(result, previousSha);
    QVERIFY(cleanup.diagnostics.empty()); QVERIFY(!QFile::exists(backup)); QCOMPARE(Sha(target), currentSha);
}

void RecoveryBackupCleanupTests::ChangedCurrentOrOldCopyIsKept() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto target = directory.filePath("recovery.forge");
    const auto backup = directory.filePath("recovery.forge.backup-1-2-3.forge");
    QVERIFY(Write(target, "new recovery")); QVERIFY(Write(backup, "old recovery"));
    const auto currentSha = Sha(target); const auto previousSha = Sha(backup);
    War3Map::ProjectSaveResult result{Path(target), currentSha, 1, Path(backup)};
    QVERIFY(Write(target, "external changed current"));
    QVERIFY(!War3Map::QtProject::CleanupConfirmedRecoveryBackup(result, previousSha).diagnostics.empty());
    QVERIFY(QFile::exists(backup)); QCOMPARE(Sha(backup), previousSha);
    QVERIFY(Write(target, "new recovery")); QVERIFY(Write(backup, "external changed old"));
    const auto changedSha = Sha(backup);
    QVERIFY(!War3Map::QtProject::CleanupConfirmedRecoveryBackup(result, previousSha).diagnostics.empty());
    QCOMPARE(Sha(backup), changedSha); QCOMPARE(Sha(target), currentSha);
}

void RecoveryBackupCleanupTests::MissingCurrentAndForeignBackupAreKept() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto target = directory.filePath("recovery.forge");
    const auto backup = directory.filePath("recovery.forge.backup-1-2-3.forge");
    QVERIFY(Write(backup, "old recovery")); const auto previousSha = Sha(backup);
    War3Map::ProjectSaveResult result{Path(target), previousSha, 1, Path(backup)};
    QVERIFY(!War3Map::QtProject::CleanupConfirmedRecoveryBackup(result, previousSha).diagnostics.empty());
    QCOMPARE(Sha(backup), previousSha);
    QVERIFY(Write(target, "new recovery")); result.sha256 = Sha(target);
    const auto foreign = directory.filePath("manual.forge.backup-1-2-3.forge");
    QVERIFY(Write(foreign, "old recovery")); result.backupPath = Path(foreign);
    QVERIFY(!War3Map::QtProject::CleanupConfirmedRecoveryBackup(result, previousSha).diagnostics.empty());
    QCOMPARE(Sha(foreign), previousSha); QCOMPARE(Sha(backup), previousSha);
}

void RecoveryBackupCleanupTests::HardLinkedBackupIsKept() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto target = directory.filePath("recovery.forge");
    const auto backup = directory.filePath("recovery.forge.backup-1-2-3.forge");
    const auto alias = directory.filePath("author-copy.forge");
    QVERIFY(Write(target, "new recovery")); QVERIFY(Write(backup, "old recovery"));
    QVERIFY(CreateHardLinkW(Path(alias).c_str(), Path(backup).c_str(), nullptr));
    const auto previousSha = Sha(backup);
    War3Map::ProjectSaveResult result{Path(target), Sha(target), 1, Path(backup)};
    QVERIFY(!War3Map::QtProject::CleanupConfirmedRecoveryBackup(result, previousSha).diagnostics.empty());
    QCOMPARE(Sha(backup), previousSha); QCOMPARE(Sha(alias), previousSha);
}

namespace {
bool WriteAged(const QString& name, int days) {
    QFile file(name);
    return file.open(QIODevice::WriteOnly) && file.write("x") == 1 && file.flush()
        && file.setFileTime(QDateTime::currentDateTime().addDays(-days).addSecs(-60), QFileDevice::FileModificationTime);
}
constexpr char kGone[] = "4294967292"; // 不会有这个进程
} // namespace

void RecoveryBackupCleanupTests::PointsAreNamedAfterTheMap() {
    using namespace War3Map::QtProject;
    const auto text = [](const std::filesystem::path& path) { return QString::fromStdWString(path.wstring()); };
    const auto point = text(NewRecoveryPoint(Path(QStringLiteral("D:/maps/样例 100%2.w3x"))));
    QCOMPARE(RecoveryPointTitle(point), QStringLiteral("样例 100%2")); QCOMPARE(QFileInfo(point).path(), RecoveryFolder()); QVERIFY(HoldsUnsavedEdits(point));
    QVERIFY(NewRecoveryPoint(Path(QStringLiteral("a.w3x"))).filename() != NewRecoveryPoint(Path(QStringLiteral("a.w3x"))).filename());
    // 太长的截短，也不把一个字切成两半
    const auto longTitle = RecoveryPointTitle(text(NewRecoveryPoint(Path(QString(59, QLatin1Char('a')) + QStringLiteral("😀b.w3x")))));
    QCOMPARE(longTitle, QString(59, QLatin1Char('a')));
    // 旧版本的一串编号、作者自己的文件：照原名显示
    for (const auto* name : {"8604a91a-cc68-42e7-9e76-cd5d1a28ebdc.forge", "mine.forge", ""}) {
        QCOMPARE(RecoveryPointTitle(QLatin1String(name)), QLatin1String(name)); QVERIFY(!HoldsUnsavedEdits(QLatin1String(name)));
    }
}

void RecoveryBackupCleanupTests::OffersWhatAnAbnormalExitLeft() {
    using War3Map::QtProject::RecoveryPointToOffer;
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto at = [&](const QString& name) { return directory.filePath(name); };
    const auto mine = QString::number(QCoreApplication::applicationPid());
    const auto open = at("open.recovery-" + mine + "-0001.forge"); QVERIFY(Write(open, "x"));
    QCOMPARE(RecoveryPointToOffer(directory.path(), open, {}), QString()); // 写它的窗口还开着
    const auto older = at(QStringLiteral("older.recovery-%1-0002.forge").arg(kGone)), newer = at(QStringLiteral("newer.recovery-%1-0003.forge").arg(kGone));
    QVERIFY(WriteAged(older, 2)); QVERIFY(WriteAged(newer, 1)); QVERIFY(WriteAged(at("mine.forge"), 0));
    QCOMPARE(RecoveryPointToOffer(directory.path(), open, {}), newer);
    QCOMPARE(RecoveryPointToOffer(directory.path(), older, {}), older); // 最近写的那个还在，就是它
    QCOMPARE(RecoveryPointToOffer(directory.path(), older, {older}), newer);
    QCOMPARE(RecoveryPointToOffer(directory.path(), older, {older, newer}), QString());
    QCOMPARE(RecoveryPointToOffer(directory.path(), at("gone.forge"), {}), newer);
    // 进程号被后来的程序用上了：文件比那个程序还早，不是它写的
    const auto reused = at("reused.recovery-" + mine + "-0004.forge"); QVERIFY(WriteAged(reused, 3));
    QCOMPARE(RecoveryPointToOffer(directory.path(), reused, {}), reused);
}

void RecoveryBackupCleanupTests::OnlyOwnOldPointsAreCleared() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto point = QStringLiteral("a.recovery-%1-").arg(kGone);
    const QStringList cleared{point + "0001.forge", point + "0001.forge.backup-1-2-3.forge", "8604a91a-cc68-42e7-9e76-cd5d1a28ebdc.forge",
        ".forge-project-stage-1-2-3.forge", ".forge-candidate-1-2-3.tmp"};
    const QStringList kept{"mine.forge", "map-20251226.forge", point + "0001.w3x", point + "0002.forge.bak", "8604a91a.forge"};
    for (const auto& name : cleared + kept) QVERIFY(WriteAged(directory.filePath(name), 40));
    const auto recent = point + "0003.forge", offered = point + "0004.forge";
    QVERIFY(WriteAged(directory.filePath(recent), 29)); QVERIFY(WriteAged(directory.filePath(offered), 40));
    using War3Map::QtProject::RemoveOldRecoveryPoints;
    const auto now = QDateTime::currentDateTime();
    QCOMPARE(RemoveOldRecoveryPoints(directory.path(), {QString(), QDir::toNativeSeparators(directory.filePath(offered)).toUpper()}, now), cleared.size());
    auto left = kept + QStringList{recent, offered}; left.sort();
    auto found = QDir(directory.path()).entryList(QDir::Files | QDir::Hidden); found.sort(); QCOMPARE(found, left);
    QCOMPARE(RemoveOldRecoveryPoints(QString(), {}, now), 0); QCOMPARE(RemoveOldRecoveryPoints(directory.filePath("none"), {}, now), 0);
}

QTEST_GUILESS_MAIN(RecoveryBackupCleanupTests)
#include "RecoveryBackupCleanupTests.moc"
