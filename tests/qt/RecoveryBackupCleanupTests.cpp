#include "RecoveryBackupCleanup.h"
#include "RecoveryPoints.h"
#include "TemporaryLeftovers.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/MapArchiveSession.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <Windows.h>

#include <algorithm>
#include <span>
#include <string_view>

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
    void ProjectsSavedAsPointsAreKept();
    void PointFilesAreKnownHoweverTheyAreWritten();
    void EarlierPointsGoWithTheOneThatContinuesThem();
    void OldTemporaryFoldersAreCleared();
    void AnotherCopyOfTheProgramIsNoticed();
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

// 0.8.2 及以前能把工程存到恢复点那个文件上：那是作者的东西，放多久都不清。
void RecoveryBackupCleanupTests::ProjectsSavedAsPointsAreKept() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto make = [&](const QString& name, std::string_view manifest) {
        const auto bytes = std::as_bytes(std::span(manifest));
        const std::vector<War3Map::MapArchiveMember> members{{"project.json", {bytes.begin(), bytes.end()}}};
        QFile file(directory.filePath(name));
        return War3Map::WriteVerifiedArchive(Path(file.fileName()), members).Succeeded() && file.open(QIODevice::ReadWrite)
            && file.setFileTime(QDateTime::currentDateTime().addDays(-40), QFileDevice::FileModificationTime);
    };
    const auto point = QStringLiteral("a.recovery-%1-").arg(kGone);
    QVERIFY(make("8604a91a-cc68-42e7-9e76-cd5d1a28ebdc.forge", R"({"format":"forge-project","recovery":false})"));
    QVERIFY(make(point + "0001.forge", R"({"format":"forge-project","recovery":true})"));
    QVERIFY(make(point + "0002.forge", R"({"format":"forge-project"})")); // 没写明的按名字算
    QCOMPARE(War3Map::QtProject::RemoveOldRecoveryPoints(directory.path(), {}, QDateTime::currentDateTime()), 2);
    QCOMPARE(QDir(directory.path()).entryList(QDir::Files | QDir::Hidden), QStringList{"8604a91a-cc68-42e7-9e76-cd5d1a28ebdc.forge"});
}

void RecoveryBackupCleanupTests::PointFilesAreKnownHoweverTheyAreWritten() {
    using namespace War3Map::QtProject;
    const auto known = [](const QString& file) { return IsRecoveryPointFile(Path(file)); };
    const auto name = QStringLiteral("样例.recovery-%1-00aa.forge").arg(kGone), uuid = QStringLiteral("8604a91a-cc68-42e7-9e76-cd5d1a28ebdc.forge");
    QVERIFY(QDir().mkpath(RecoveryFolder()));
    for (const auto& folder : {RecoveryFolder(), FormerRecoveryFolder()}) {
        QVERIFY(known(folder + '/' + name) && known(folder + '/' + uuid) && known(QDir::toNativeSeparators(folder + '/' + name)));
        QVERIFY(!known(folder + "/mine.forge") && !known(folder + "/more/" + name)); // 作者起的名字、别的文件夹里的不算
    }
    QVERIFY(known(RecoveryFolder().toUpper() + '/' + name) && known(RecoveryFolder() + "/../recovery/" + name));
    // 从链接过来的文件夹存进去，落到的还是那个文件夹
    QTemporaryDir directory; QVERIFY(directory.isValid() && !known(directory.filePath(name)));
    const auto link = directory.filePath("link");
    QProcess junction; junction.start("cmd", {"/c", "mklink", "/J", QDir::toNativeSeparators(link), QDir::toNativeSeparators(RecoveryFolder())});
    QVERIFY(junction.waitForFinished() && junction.exitCode() == 0);
    const auto unlink = qScopeGuard([&] { QDir().rmdir(link); });
    QVERIFY(known(link + '/' + name));
    // 大小写写得不一样的，是已经在的那一个
    const auto existing = RecoveryFolder() + '/' + name; QVERIFY(Write(existing, "x"));
    const auto remove = qScopeGuard([&] { QFile::remove(existing); });
    QVERIFY(known(existing.toUpper()) && IsLeftRecoveryPoint(existing.toUpper()) && IsLeftRecoveryPoint(link + '/' + name));
}

// 一个接着一个崩下来的：最后那个存好以后，前面的一起删；没存就关掉的只删它自己。
void RecoveryBackupCleanupTests::EarlierPointsGoWithTheOneThatContinuesThem() {
    using namespace War3Map::QtProject;
    // 谁接着谁记在设置里，没有单位名时设置存不下来。
    const auto organisation = QCoreApplication::organizationName();
    QCoreApplication::setOrganizationName(QStringLiteral("AudastraTests"));
    const auto restore = qScopeGuard([&] { QCoreApplication::setOrganizationName(organisation); });
    QVERIFY(QDir().mkpath(RecoveryFolder()));
    const auto at = [](const QString& process, const char* tail) {
        return RecoveryFolder() + QStringLiteral("/chain.recovery-%1-%2.forge").arg(process, QLatin1String(tail));
    };
    const QString gone(kGone);
    const auto project = at(gone, "0001"), running = at(QString::number(QCoreApplication::applicationPid()), "0002");
    const auto first = at(gone, "0003"), second = at(gone, "0004"), third = at(gone, "0005");
    const QStringList all{project, running, first, second, third};
    const auto clear = [&] { for (const auto& file : all) RemoveRecoveryPoint(file, false); };
    clear(); const auto clean = qScopeGuard(clear);
    const std::string_view manifest = R"({"format":"forge-project","recovery":false})"; // 作者自己存进来的
    const auto bytes = std::as_bytes(std::span(manifest));
    const std::vector<War3Map::MapArchiveMember> members{{"project.json", {bytes.begin(), bytes.end()}}};
    QVERIFY(War3Map::WriteVerifiedArchive(Path(project), members).Succeeded());
    for (int i = 1; i < all.size(); ++i) { QVERIFY(Write(all[i], "x")); NoteContinuedPoint(all[i], all[i - 1]); }
    const auto left = [&] { QStringList files; for (const auto& file : all) if (QFile::exists(file)) files << file; return files; };
    RemoveRecoveryPoint(third, false);
    QCOMPARE(left(), (QStringList{project, running, first, second}));
    QVERIFY(Write(third, "x")); NoteContinuedPoint(third, second);
    RemoveRecoveryPoint(third, true);
    QCOMPARE(left(), (QStringList{project, running})); // 写它的窗口还开着的、作者的工程都不动
    // 这个文件夹别的测试也在用，可能正放着它们的恢复点；要看的是上面这几份一份都不提。
    QVERIFY(!QFileInfo(RecoveryPointToOffer(RecoveryFolder(), third, {project})).fileName().startsWith(QStringLiteral("chain.")));
}

void RecoveryBackupCleanupTests::OldTemporaryFoldersAreCleared() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto make = [&](const QString& folder, const QStringList& files) {
        const auto path = directory.filePath(folder);
        return QDir().mkpath(path) && std::all_of(files.begin(), files.end(), [&](const QString& file) {
            return QDir().mkpath(QFileInfo(path + '/' + file).path()) && Write(path + '/' + file, "x");
        });
    };
    const QString uuid("0a1b2c3d-0011-2233-4455-66778899aabb");
    const QStringList soon{"War3MapEditor64-map-Ab12Cd", "ForgeProject-Ab12Cd", "Audastra-CampaignObjects-Ab12Cd", "War3MapEditor-create-" + uuid,
        "audastra-样例-1-2-3-12-3456-7"};
    for (const auto& name : soon) QVERIFY(make(name, name.startsWith("audastra-") ? QStringList{"candidate.w3x", ".forge-candidate-12-3456-7.tmp"}
        : QStringList{"map/war3map.w3i", "table/unit.ini", ".hidden"}));
    const QString scripts("War3MapEditor/script-build/");
    const QStringList later{scripts + "save-123-0", scripts + "save-456-1"};
    QVERIFY(make(later[0], {".forge-success", "war3map.j"}) && make(later[1], {"logs/check.log"}));
    // 取出来编辑的章节、名字对不上的、里面多了东西的，都不是能随手删的
    const QStringList kept{"Audastra-CampaignChapters-Ab12Cd", "War3MapEditor64-map-Ab12Cd-mine", "War3MapEditor64-map-", "ForgeProject-Ab12C",
        "War3MapEditor-create-mine", "audastra-owner-12-3456", "audastra-样例-12-3456-8", scripts + "save-mine", scripts + "mine"};
    for (const auto& name : kept) QVERIFY(make(name, {"candidate.w3x", "mine.txt"}));
    const auto outside = directory.filePath("outside"); QVERIFY(make("outside", {"kept.txt"}));
    const auto linked = directory.filePath("ForgeProject-Lnk123"); QVERIFY(make("ForgeProject-Lnk123", {"project.json"}));
    const auto link = linked + "/outside", linkedFolder = directory.filePath("ForgeProject-Lnk456");
    for (const auto& name : {link, linkedFolder}) {
        QProcess junction; junction.start("cmd", {"/c", "mklink", "/J", QDir::toNativeSeparators(name), QDir::toNativeSeparators(outside)});
        QVERIFY(junction.waitForFinished() && junction.exitCode() == 0);
    }
    const auto unlink = qScopeGuard([&] { QDir().rmdir(link); QDir().rmdir(linkedFolder); });

    const auto clear = [&](int hours) { return War3Map::QtProject::RemoveTemporaryLeftovers(directory.path(), QDateTime::currentDateTime().addSecs(hours * 3600)); };
    const auto left = [&](const QStringList& names) { return std::count_if(names.begin(), names.end(), [&](const QString& name) { return QFileInfo::exists(directory.filePath(name)); }); };
    QCOMPARE(clear(23), 0);
    {
        QFile open(directory.filePath(soon[0] + "/map/war3map.w3i")); QVERIFY(open.open(QIODevice::ReadOnly)); // 有程序开着
        QCOMPARE(clear(25), 4); QCOMPARE(left(soon), 1); QVERIFY(open.isOpen() && QFile::exists(open.fileName()));
    }
    QCOMPARE(clear(25), 1); QCOMPARE(left(soon), 0); QCOMPARE(left(later), 2);
    QCOMPARE(clear(24 * 15), 2); QCOMPARE(left(later), 0);
    QCOMPARE(left(kept), kept.size()); QVERIFY(QFile::exists(linked + "/project.json") && QFile::exists(outside + "/kept.txt") && QFileInfo::exists(linkedFolder));
    QCOMPARE(War3Map::QtProject::RemoveTemporaryLeftovers({}, QDateTime::currentDateTime().addDays(99)), 0);
    QCOMPARE(War3Map::QtProject::RemoveTemporaryLeftovers(directory.filePath("没有这个文件夹"), QDateTime::currentDateTime().addDays(99)), 0);
}

void RecoveryBackupCleanupTests::AnotherCopyOfTheProgramIsNoticed() {
    QVERIFY(!War3Map::QtProject::AnotherEditorRunning());
    QTemporaryDir directory; QVERIFY(directory.isValid());
    // 随便一个会等着的程序，换成和自己一样的名字
    const auto copy = directory.filePath(QFileInfo(QCoreApplication::applicationFilePath()).fileName().toUpper());
    QVERIFY(QFile::copy(qEnvironmentVariable("SystemRoot") + "/System32/PING.EXE", copy));
    QProcess other; other.start(copy, {"-n", "60", "127.0.0.1"}); QVERIFY(other.waitForStarted());
    QVERIFY(War3Map::QtProject::AnotherEditorRunning());
    other.kill(); QVERIFY(other.waitForFinished());
    QTRY_VERIFY(!War3Map::QtProject::AnotherEditorRunning());
    // 改过名字的，靠它自己留的记号认出来；自己的不算别人
    War3Map::QtProject::MarkEditorRunning();
    QVERIFY(!War3Map::QtProject::AnotherEditorRunning());
    const auto renamed = directory.filePath("renamed.exe");
    QVERIFY(QFile::copy(qEnvironmentVariable("SystemRoot") + "/System32/PING.EXE", renamed));
    other.start(renamed, {"-n", "60", "127.0.0.1"}); QVERIFY(other.waitForStarted());
    QVERIFY(!War3Map::QtProject::AnotherEditorRunning());
    const HANDLE mark = CreateEventW(nullptr, TRUE, FALSE, (War3Map::QtProject::kEditorMark + std::to_wstring(other.processId())).c_str());
    QVERIFY(mark);
    QVERIFY(War3Map::QtProject::AnotherEditorRunning());
    CloseHandle(mark);
    QVERIFY(!War3Map::QtProject::AnotherEditorRunning());
    other.kill(); QVERIFY(other.waitForFinished());
}

QTEST_GUILESS_MAIN(RecoveryBackupCleanupTests)
#include "RecoveryBackupCleanupTests.moc"
