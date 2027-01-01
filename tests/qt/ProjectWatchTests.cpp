#include "MainWindow.h"
#include "AgentHub.h"
#include "AgentTestFixtures.h"
#include "CampaignModule.h"
#include "LiveEditorTools.h"
#include "ObjectModels.h"
#include "ObjectModule.h"
#include "MapFileWatch.h"
#include "MapSaveJob.h"
#include "ProjectSaveJob.h"
#include "RecoveryPoints.h"
#include "SyntheticObjectCatalogFixture.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDataStream>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QToolBar>
#include <QTimer>

#include <algorithm>
#include <utility>

#include <windows.h>

const char* kWar3MapBuildStamp = "project-watch-integration-test";

namespace {
std::filesystem::path NativePath(const QString& value) {
    return std::filesystem::path(value.toStdWString());
}

bool Write(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate)
        && file.write(bytes) == bytes.size() && file.flush();
}

QByteArray Read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

constexpr auto kUnit = "[hfoo]\n_parent=\"hfoo\"\nuhpm=420\n";

// 只有一张单位表的小地图，步兵的生命值认得出是谁存的。
std::vector<std::byte> UnitTable(qint32 health) {
    QByteArray table;
    QDataStream out(&table, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out << qint32{2} << qint32{1}; out.writeRawData("hfoo", 4);
    out << qint32{0} << qint32{1}; out.writeRawData("uhpm", 4);
    out << qint32{0} << health << qint32{0} << qint32{0};
    const auto* first = reinterpret_cast<const std::byte*>(table.constData());
    return {first, first + table.size()};
}

bool WriteMap(const std::filesystem::path& path, qint32 health) {
    std::error_code error;
    std::filesystem::remove(path, error);
    const std::vector<War3Map::Mpq::MpqBuildFile> files{{"war3map.w3u", UnitTable(health), false}};
    return War3Map::Mpq::WriteMpqArchive(path, files).Succeeded();
}

bool HoldsHealth(const std::filesystem::path& path, qint32 health) {
    const auto opened = War3Map::Mpq::MpqArchive::OpenReadOnly(path);
    return opened.Succeeded() && opened.value->ReadFile("war3map.w3u").value == std::optional(UnitTable(health));
}

// 别的编辑器存图：先写在旁边，再整个换上去。
bool SaveOutside(const std::filesystem::path& map, qint32 health) {
    const auto other = std::filesystem::path(map).replace_extension(".other");
    return WriteMap(other, health) && MoveFileExW(other.c_str(), map.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// 接下来弹出的询问点哪个按钮；没有这个按钮就关掉。文件选择框填 file。
class Answer final {
public:
    explicit Answer(QString button, QString file = {}) : button_(std::move(button)), file_(std::move(file)) {
        QObject::connect(&timer_, &QTimer::timeout, &timer_, [this] { Look(); });
        timer_.start(20);
    }
    QString asked; // 问的是什么，空着是没有问

private:
    void Look() {
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (!widget->isVisible()) continue;
            if (auto* files = qobject_cast<QFileDialog*>(widget)) {
                if (!file_.isEmpty()) files->selectFile(file_);
                QDialog* dialog = files;
                file_.isEmpty() ? dialog->reject() : dialog->accept();
                return;
            }
            auto* box = qobject_cast<QMessageBox*>(widget);
            if (!box) continue;
            const auto buttons = box->buttons();
            const auto found = std::ranges::find(buttons, button_, &QAbstractButton::text);
            if (found == buttons.end()) { box->reject(); return; }
            asked = box->windowTitle();
            (*found)->click();
            return;
        }
    }
    QTimer timer_;
    QString button_, file_;
};
}

class ProjectWatchTests final : public QObject {
    Q_OBJECT

private slots:
    void DirectoryEventsDoNotDiscardEdits();
    void ProjectReplacementIsCheckedAndWatcherRearmed();
    void RecoveryNoticeRespectsStartupModeAndPreservesSnapshot();
    void RecoveryNoticeStaysWhenAMapIsOpened();
    void InvalidRecoveryPreservesOpenSession();
    void WatchBudgetIsVisibleAndResetClearsObservation();
    void PendingTerrainCommitProtectsSaveCloseAndSwitch();
    void PendingTerrainCommitTokensDoNotChangeRevision();
    void SavingAskedForWhileDrawingRunsAfterwards();
    void SavingAfterDrawingIgnoresTheCampaignPage();
    void OutsideSaveIsReloadedByItself();
    void OutsideSaveWaitsForHalfWrittenText();
    void OutsideSaveKeepsUnsavedEdits();
    void SaveAsRenamesTheTopBar();
    void SavingDoesNotStopTheAssistant();
    void OutsideSaveDoesNotStopTheAssistant();
    void MapWhoseFileWentAwayIsWrittenAgain();
    void MapHeldByAnotherProgramIsNamedBeforeSaving();
private:
    static bool ChangeHealth(MainWindow& window, std::int32_t health);
    static qint32 Health(const MainWindow& window);
    static bool HasCode(const MainWindow& window, const QString& code);
    static War3Map::Agent::AgentHub* StartAssistant(MainWindow& window, const QString& folder);
};

qint32 ProjectWatchTests::Health(const MainWindow& window) {
    const auto* document = window.project_->objectDocuments_[0].get();
    if (!document || document->Objects().size() != 1 || document->Objects().front().modifications.size() != 1) return -1;
    const auto* value = std::get_if<std::int32_t>(&document->Objects().front().modifications.front().value);
    return value ? *value : -1;
}

bool ProjectWatchTests::HasCode(const MainWindow& window, const QString& code) {
    const auto& model = *window.project_->diagnosticsModel_;
    for (int row = 0; row < model.rowCount(); ++row) if (model.item(row, 2)->text() == code) return true;
    return false;
}

bool ProjectWatchTests::ChangeHealth(MainWindow& window, std::int32_t health) {
    auto* document = window.project_->objectDocuments_[0].get();
    if (!document || document->Objects().size() != 1) return false;
    const auto& object = document->Objects().front();
    if (!document->SetModification(object.key, object.modifications.front().key, health).Succeeded()) return false;
    window.objectsModule_->MarkCurrentObjectDocumentDirty();
    return true;
}

void ProjectWatchTests::PendingTerrainCommitTokensDoNotChangeRevision() {
    auto project = std::make_unique<War3Map::QtProject::EditorProject>();
    const auto generation = project->editRevision_.Generation();
    const auto revision = project->editRevision_.Revision();
    QSignalSpy changed(project.get(), &War3Map::QtProject::EditorProject::PendingTerrainCommitStateChanged);
    auto first = project->BeginPendingTerrainCommit();
    auto second = project->BeginPendingTerrainCommit();
    QVERIFY(project->HasPendingTerrainCommit());
    QCOMPARE(changed.count(), 1); QCOMPARE(changed.front().front().toBool(), true);
    first.reset(); QVERIFY(project->HasPendingTerrainCommit()); QCOMPARE(changed.count(), 1);
    second.reset(); QVERIFY(!project->HasPendingTerrainCommit());
    QCOMPARE(changed.count(), 2); QCOMPARE(changed.back().front().toBool(), false);
    QCOMPARE(project->editRevision_.Generation(), generation);
    QCOMPARE(project->editRevision_.Revision(), revision);
    // 窗口/工程先析构时，独立token也不得回调已销毁的工程。
    first = project->BeginPendingTerrainCommit(); project.reset(); first.reset();
}

void ProjectWatchTests::PendingTerrainCommitProtectsSaveCloseAndSwitch() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto root = fixture.filePath("workspace"), other = fixture.filePath("other");
    QVERIFY(Write(root + "/table/unit.ini", kUnit)); QVERIFY(Write(other + "/table/unit.ini", kUnit));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenWorkspacePath(NativePath(root)));
    const auto source = window.project_->projectRoot_;
    const auto generation = window.project_->editRevision_.Generation();
    const auto revision = window.project_->editRevision_.Revision();
    const auto target = NativePath(fixture.filePath("pending.forge"));
    auto pending = window.project_->BeginPendingTerrainCommit();
    QVERIFY(window.project_->HasUnsavedMapChanges());
    QVERIFY(!window.project_->PrepareMapSave(NativePath(fixture.filePath("pending.w3x")), false));
    const auto prepared = window.project_->PrepareProjectSave(target, false);
    QVERIFY(!prepared.Succeeded() && !prepared.value);
    QVERIFY(std::any_of(prepared.diagnostics.begin(), prepared.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code == "TERRAIN_COMMIT_PENDING";
    }));
    QVERIFY(!window.SaveEditorProjectToPath(target));
    QVERIFY(!window.SaveMapArchiveToPath(NativePath(fixture.filePath("pending.w3x"))));
    window.SaveMapInPlace();
    QVERIFY(window.statusBar()->currentMessage().contains(QString::fromUtf8("画完就接着保存"))); QVERIFY(window.afterTerrain_);
    // 若入口回归，及时关闭多余对话框并明确失败，避免把本测试变成等待用户输入。
    bool openedDialog = false;
    QTimer dialogCloser;
    connect(&dialogCloser, &QTimer::timeout, &window, [&] {
        for (auto* widget : QApplication::topLevelWidgets()) if (auto* dialog = qobject_cast<QFileDialog*>(widget)) {
            if (dialog->isVisible()) { openedDialog = true; dialog->reject(); }
        }
    });
    dialogCloser.start(1);
    window.SaveEditorProjectAs();
    QVERIFY(!window.SaveAsMapArchive());
    dialogCloser.stop(); QVERIFY(!openedDialog);
    window.WriteRecovery();
    QVERIFY(!window.writingRecovery_);
    QVERIFY(window.project_->recoveryTimer_->isActive());
    window.project_->recoveryTimer_->stop();
    QVERIFY(!window.ConfirmDiscardPendingEdits(QString::fromUtf8("关闭")));
    QVERIFY(!window.close());
    QVERIFY(!window.OpenWorkspacePath(NativePath(other)));
    QCOMPARE(window.project_->projectRoot_, source);
    QCOMPARE(window.project_->editRevision_.Generation(), generation);
    QCOMPARE(window.project_->editRevision_.Revision(), revision);
    QVERIFY(!QFileInfo::exists(QString::fromStdWString(target.wstring())));
    QVERIFY(!QFileInfo::exists(fixture.filePath("pending.w3x")));
    pending.reset();
    QVERIFY(!window.project_->HasPendingTerrainCommit());
    QVERIFY(window.SaveEditorProjectToPath(target));
    QVERIFY(QFileInfo::exists(QString::fromStdWString(target.wstring())));
    QVERIFY(window.ConfirmDiscardPendingEdits(QString::fromUtf8("关闭")));
    QVERIFY(window.OpenWorkspacePath(NativePath(other)));
    QCOMPARE(window.project_->projectRoot_, NativePath(other));
    QTRY_VERIFY(!window.afterTerrain_); // 等着的那一次是给上一张图的，换了图就不存
    QVERIFY(window.project_->projectFilePath_.empty());
}

// 还没画完就按 Ctrl+S：记下来，画完、窗口也回答完以后存一次。
void ProjectWatchTests::SavingAskedForWhileDrawingRunsAfterwards() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto root = fixture.filePath("workspace"); QVERIFY(Write(root + "/table/unit.ini", kUnit));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenWorkspacePath(NativePath(root)));
    const auto target = fixture.filePath("drawing.forge"); QVERIFY(window.SaveEditorProjectToPath(NativePath(target)));
    QVERIFY(ChangeHealth(window, 888));
    const auto before = Read(target);
    auto pending = window.project_->BeginPendingTerrainCommit();
    window.SaveMapInPlace(); window.SaveMapInPlace();
    QTest::qWait(150); QCOMPARE(Read(target), before);
    QDialog question; question.setModal(true); question.show();
    pending.reset();
    QTest::qWait(250); QCOMPARE(Read(target), before); QVERIFY(window.afterTerrain_); // 有窗口在等回答
    question.close();
    QTRY_VERIFY(!window.afterTerrain_); QTRY_VERIFY(Read(target) != before);
    QVERIFY(!window.project_->editRevision_.IsDirty(War3Map::EditSaveTarget::Project));
    const auto saved = Read(target);
    pending = window.project_->BeginPendingTerrainCommit(); pending.reset(); // 没再按过：不会自己存
    QTest::qWait(150); QCOMPARE(Read(target), saved); QVERIFY(!window.afterTerrain_);
    // 测试地图也一样：画完接着走测试的入口（这里没有打开地图，走到那一步为止）。
    pending = window.project_->BeginPendingTerrainCommit(); window.TestMap();
    QVERIFY(window.statusBar()->currentMessage().contains(QString::fromUtf8("画完就接着测试")));
    pending.reset();
    QTRY_VERIFY(window.statusBar()->currentMessage().contains(QString::fromUtf8("请先打开一张地图"))); QVERIFY(!window.afterTerrain_);
    // 两样都按过：先存，存好了再测试。
    QVERIFY(ChangeHealth(window, 777)); pending = window.project_->BeginPendingTerrainCommit();
    window.SaveMapInPlace(); window.TestMap();
    QVERIFY(window.statusBar()->currentMessage().contains(QString::fromUtf8("画完就接着保存，再测试")));
    pending.reset();
    QTRY_VERIFY(window.statusBar()->currentMessage().contains(QString::fromUtf8("请先打开一张地图"))); QVERIFY(!window.afterTerrain_);
    QVERIFY(Read(target) != saved && !window.project_->editRevision_.IsDirty(War3Map::EditSaveTarget::Project));
    // 没存成：停在原因上，不接着测试。
    QVERIFY(ChangeHealth(window, 666)); QVERIFY(Write(target, "written by something else"));
    pending = window.project_->BeginPendingTerrainCommit(); window.TestMap(); window.SaveMapInPlace(); pending.reset();
    QTRY_VERIFY(!window.afterTerrain_); QTest::qWait(150);
    QVERIFY2(window.statusBar()->currentMessage().contains(QString::fromUtf8("工程没有保存")), qPrintable(window.statusBar()->currentMessage()));
    QCOMPARE(Read(target), QByteArray("written by something else"));
}

// 按下以后切到了战役页：存的还是等着的那张图，战役不动；以后再画完一笔也不会自己又存。
void ProjectWatchTests::SavingAfterDrawingIgnoresTheCampaignPage() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto root = fixture.filePath("workspace"); QVERIFY(Write(root + "/table/unit.ini", kUnit));
    const auto campaign = NativePath(fixture.filePath("story.w3n"));
    const auto made = War3Map::Services::CampaignSession::Create();
    War3Map::Services::CampaignCommand rename; rename.operation = War3Map::Services::CampaignOperation::SetInfo;
    rename.info = made->Info(); rename.info.name = "Story";
    QVERIFY(made->Apply(made->Revision(), rename).Succeeded() && made->Save(made->Revision(), campaign, false).Succeeded());
    // 战役保存会留备份：放在这里，不进真的备份目录
    const auto key = QStringLiteral("mapSave/backupDirectory"); const auto backups = QSettings{}.value(key);
    const auto restore = qScopeGuard([&] { if (backups.isValid()) QSettings{}.setValue(key, backups); else QSettings{}.remove(key); });
    QSettings{}.setValue(key, fixture.filePath("backups"));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenWorkspacePath(NativePath(root)));
    const auto target = fixture.filePath("drawing.forge"); QVERIFY(window.SaveEditorProjectToPath(NativePath(target)));
    QVERIFY(window.OpenCampaignPath(campaign));
    rename.info = window.campaignModule_->Session()->Info(); rename.info.name = "Changed";
    QVERIFY(window.campaignModule_->ApplyCommand(rename) && window.campaignModule_->Dirty());
    window.ActivateModule("objects"); QVERIFY(window.CurrentModule() == "objects");
    QVERIFY(ChangeHealth(window, 888));
    const auto before = Read(target);
    auto pending = window.project_->BeginPendingTerrainCommit(); window.SaveMapInPlace(); QVERIFY(window.afterTerrain_);
    window.ActivateModule("campaign"); QVERIFY(window.CurrentModule() == "campaign");
    pending.reset();
    QTRY_VERIFY(!window.afterTerrain_); QTRY_VERIFY(Read(target) != before);
    QVERIFY(window.campaignModule_->Dirty() && !window.project_->editRevision_.IsDirty(War3Map::EditSaveTarget::Project));
    const auto saved = Read(target); QVERIFY(ChangeHealth(window, 777));
    pending = window.project_->BeginPendingTerrainCommit(); pending.reset(); QTest::qWait(150); QCOMPARE(Read(target), saved);
    // 停在战役页上按的保存，还是战役的：不用等地形
    pending = window.project_->BeginPendingTerrainCommit(); window.SaveMapInPlace();
    QVERIFY(!window.campaignModule_->Dirty() && !window.afterTerrain_); QCOMPARE(Read(target), saved);
}

// 别的编辑器存了打开着的图：拦不住它。这边没有没存的修改就自己换成新的，停在原来那一页。
void ProjectWatchTests::OutsideSaveIsReloadedByItself() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto map = NativePath(fixture.filePath("open.w3x"));
    QVERIFY(WriteMap(map, 420));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(!window.reloadMapByItself_); // 没有界面的时候由调用的一方决定
    window.reloadMapByItself_ = true;
    QVERIFY(window.OpenMapArchivePath(map));
    window.ActivateModule("assets");
    QCOMPARE(Health(window), 420);
    QVERIFY(SaveOutside(map, 731));
    QTRY_COMPARE_WITH_TIMEOUT(Health(window), 731, 8000);
    QVERIFY(window.CurrentModule() == "assets" && window.projectNoticeBar_->isHidden() && window.EditsSaved());
    QVERIFY(window.project_->archiveSession_->SourceLooksUntouched());

    // 存坏了：这边照旧，写明原因，可以再试；又存了一张好的（这回直接往里写），接着自己换上。
    QVERIFY(Write(fixture.filePath("open.w3x"), "not a map"));
    QTRY_VERIFY_WITH_TIMEOUT(!window.projectNoticeBar_->isHidden(), 8000);
    QCOMPARE(window.projectNoticeAction_->text(), QStringLiteral("再试一次"));
    QVERIFY2(window.projectNoticeText_->text().contains(QStringLiteral("重新载入没有成功：")), qPrintable(window.projectNoticeText_->text()));
    QCOMPARE(Health(window), 731);
    window.projectNoticeAction_->click();
    QVERIFY(!window.projectNoticeBar_->isHidden() && Health(window) == 731);
    QVERIFY(WriteMap(NativePath(fixture.filePath("good.w3x")), 555));
    QVERIFY(Write(fixture.filePath("open.w3x"), Read(fixture.filePath("good.w3x"))));
    QTRY_COMPARE_WITH_TIMEOUT(Health(window), 555, 8000);
    QVERIFY(window.projectNoticeBar_->isHidden());

    // 手上正做着一件事：先说一声，做完再换。
    QDialog question; question.setModal(true); question.show();
    QVERIFY(SaveOutside(map, 640));
    QTRY_VERIFY_WITH_TIMEOUT(!window.projectNoticeBar_->isHidden(), 8000);
    QCOMPARE(window.projectNoticeText_->text(), QStringLiteral("地图被别的程序改过"));
    QTest::qWait(700); QCOMPARE(Health(window), 555);
    question.close();
    QTRY_COMPARE_WITH_TIMEOUT(Health(window), 640, 8000);
    QVERIFY(window.projectNoticeBar_->isHidden());

    // 存成了和打开时一样的内容：没有什么要换的，也不用说。
    const auto* session = window.project_->archiveSession_.get();
    const auto same = Read(fixture.filePath("open.w3x"));
    QSignalSpy told(window.project_->mapFileWatch_, &War3Map::QtProject::MapFileWatch::Changed);
    QVERIFY(Write(fixture.filePath("open.w3x"), same));
    QTest::qWait(3200);
    QVERIFY(told.isEmpty() && window.project_->archiveSession_.get() == session && window.projectNoticeBar_->isHidden());
}

// 物编里开着写说明的小窗口，字还没应用：地图里看不出有没存的修改，也不能把它换掉。关了小窗口再换。
void ProjectWatchTests::OutsideSaveWaitsForHalfWrittenText() {
    using namespace War3Map::ObjectData;
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto map = NativePath(fixture.filePath("open.w3x"));
    QVERIFY(WriteMap(map, 420));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    window.reloadMapByItself_ = true;
    window.resize(1280, 800); window.show(); // 小窗口贴着字段表，表没显示出来它就自己关掉
    QVERIFY(window.OpenMapArchivePath(map));
    QVERIFY(War3Map::Tests::InstallOwnedGameBase(*window.project_, ObjectType::Unit, "hfoo"));
    ObjectFieldSchemaOptions options;
    options.sources = {{ObjectType::Unit, "fields.slk"}};
    options.stringFiles.clear(); options.worldEditDataFile.clear(); options.unitEditorDataFile.clear();
    auto schema = ObjectFieldSchema::Load([](const std::string&) {
        return War3Map::Result<std::vector<std::byte>>::Success(War3Map::Tests::ObjectBytes(War3Map::Tests::ObjectTable({
            {{"ID", "utub"}, {"field", "Ubertip"}, {"slk", "Profile"}, {"type", "string"}, {"index", "0"}, {"displayName", "说明"}}})));
    }, options);
    QVERIFY(schema.Succeeded());
    window.project_->objectFieldSchema_ = std::make_unique<ObjectFieldSchema>(std::move(*schema.value));
    window.ActivateModule("objects");
    auto& objects = *window.objectsModule_;
    auto& model = *objects.objectFieldModel_;
    model.SetContext(window.project_->standardCatalog_.get(), window.project_->objectFieldSchema_.get());
    objects.SelectMapObject(0, "hfoo");
    auto* fields = objects.FieldTable();
    int row = 0;
    while (row < model.rowCount() && (!model.DefinitionAt(row) || model.DefinitionAt(row)->fieldId != "utub")) ++row;
    QVERIFY(row < model.rowCount() && fields->model() == &model);
    fields->setCurrentIndex(model.index(row, 3));
    QTest::keyClick(fields, Qt::Key_F2);
    const QPointer<QWidget> writing = window.findChild<QWidget*>(QStringLiteral("objectMultilineEditor"));
    QVERIFY(writing && writing->isVisible());
    auto* text = writing->findChild<QPlainTextEdit*>(QStringLiteral("objectMultilineText")); QVERIFY(text);
    text->setPlainText(QStringLiteral("写了一半的说明"));
    QVERIFY(window.EditsSaved());

    QVERIFY(SaveOutside(map, 731));
    QTRY_VERIFY_WITH_TIMEOUT(!writing || !window.projectNoticeBar_->isHidden(), 8000);
    QVERIFY2(writing, "the half written text was thrown away");
    QCOMPARE(window.projectNoticeText_->text(), QStringLiteral("地图被别的程序改过"));
    QTest::qWait(1200);
    QVERIFY(writing && writing->isVisible());
    QCOMPARE(text->toPlainText(), QStringLiteral("写了一半的说明"));
    QCOMPARE(Health(window), 420);
    writing->close();
    QTRY_COMPARE_WITH_TIMEOUT(Health(window), 731, 8000);
    QVERIFY(window.projectNoticeBar_->isHidden() && window.CurrentModule() == "objects");
}

// 让助手开始一轮。拿一个只等着输入的系统程序当辅助进程：不联网，也不需要 Node，十五秒内一直算在干活。
War3Map::Agent::AgentHub* ProjectWatchTests::StartAssistant(MainWindow& window, const QString& folder) {
    window.SetupAgentWorkspace(false);
    auto* hub = window.findChild<War3Map::Agent::AgentHub*>();
    const auto waiting = QDir(folder).filePath("waiting.txt");
    if (!hub || !Write(waiting, "x")) return nullptr;
    hub->SetHistoryDirectory(QDir(folder).filePath("history"));
    hub->SetRuntimePaths(QDir(qEnvironmentVariable("SystemRoot")).filePath("System32/findstr.exe"), waiting);
    auto settings = AgentTestFixtures::Settings(QStringLiteral("http://127.0.0.1:9/v1"));
    settings.providers.front().credentialRef.clear();
    hub->SetSettings(settings);
    hub->StartPrompt(QStringLiteral("接着干"), settings.providers.front().id, settings.providers.front().models.front().id);
    return hub->IsForegroundBusy() ? hub : nullptr;
}

// 另存为以后接着编辑的是新文件：窗口标题和顶栏上的名字都换成它，鼠标停在上面看到的也是新路径。
void ProjectWatchTests::SaveAsRenamesTheTopBar() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto map = NativePath(fixture.filePath("open.w3x")), copy = NativePath(fixture.filePath("copy.w3x"));
    QVERIFY(WriteMap(map, 420));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenMapArchivePath(map));
    const auto* name = window.findChild<QLabel*>(QStringLiteral("projectIdentity")); QVERIFY(name);
    QVERIFY(name->toolTip().endsWith("open.w3x") && window.windowTitle().startsWith("open.w3x"));
    QVERIFY(window.RunMapSave(copy, false, false));
    QVERIFY2(name->toolTip().endsWith("copy.w3x") && window.windowTitle().startsWith("copy.w3x"), qPrintable(name->toolTip()));
}

// 助手干着活的时候存图、另存：还是这份地图，这一轮不停，会话也不换。真换了一张才停，并写明为什么。
void ProjectWatchTests::SavingDoesNotStopTheAssistant() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto key = QStringLiteral("mapSave/backupDirectory"); const auto backups = QSettings{}.value(key);
    const auto restore = qScopeGuard([&] { if (backups.isValid()) QSettings{}.setValue(key, backups); else QSettings{}.remove(key); });
    QSettings{}.setValue(key, fixture.filePath("backups"));
    const auto map = NativePath(fixture.filePath("open.w3x")), copy = NativePath(fixture.filePath("copy.w3x")), other = NativePath(fixture.filePath("other.w3x"));
    QVERIFY(map.wstring().find(L'/') != std::wstring::npos); // “打开”窗口和最近打开给的路径就是这种写法
    QVERIFY(WriteMap(map, 420) && WriteMap(other, 333));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenMapArchivePath(map));
    auto* hub = StartAssistant(window, fixture.path()); QVERIFY(hub);
    const auto session = hub->ForegroundSessionId(); QVERIFY(!session.isEmpty());
    QSignalSpy events(hub, &War3Map::Agent::AgentHub::Event);
    const auto working = [&] {
        window.RefreshAgentMapContext(); // 平时每半秒核对一次
        return hub->IsForegroundBusy() && hub->ForegroundSessionId() == session && !AgentTestFixtures::HasEvent(events, "error");
    };
    QVERIFY(window.RunMapSave({}, true, false) && working());
    QCOMPARE(QString::fromStdWString(window.project_->sourceArchivePath_.wstring()), QString::fromStdWString(map.wstring())); // 还是打开时的写法
    QVERIFY(window.RunMapSave(copy, false, false) && working());
    QVERIFY(std::filesystem::equivalent(window.project_->sourceArchivePath_, copy));
    QVERIFY(window.OpenMapArchivePath(other));
    QVERIFY(!hub->IsForegroundBusy());
    QCOMPARE(AgentTestFixtures::LastEvent(events, "error").value("text").toString(), QStringLiteral("换了一张地图，这一轮停在这里。"));
}

// 别的编辑器存了这张图，这边自己重新载入：助手接着干。作者自己再打开一次，才算重新开始。
void ProjectWatchTests::OutsideSaveDoesNotStopTheAssistant() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto map = NativePath(fixture.filePath("open.w3x"));
    QVERIFY(WriteMap(map, 420));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    window.reloadMapByItself_ = true;
    QVERIFY(window.OpenMapArchivePath(map));
    auto* hub = StartAssistant(window, fixture.path()); QVERIFY(hub);
    const auto session = hub->ForegroundSessionId(); QVERIFY(!session.isEmpty());
    QSignalSpy events(hub, &War3Map::Agent::AgentHub::Event);
    QVERIFY(SaveOutside(map, 731));
    QTRY_COMPARE_WITH_TIMEOUT(Health(window), 731, 8000);
    window.RefreshAgentMapContext();
    QVERIFY(hub->IsForegroundBusy() && hub->ForegroundSessionId() == session && !AgentTestFixtures::HasEvent(events, "error"));
    QVERIFY(window.OpenMapArchivePath(map));
    QVERIFY(!hub->IsForegroundBusy());
    QCOMPARE(AgentTestFixtures::LastEvent(events, "error").value("text").toString(), QStringLiteral("地图重新打开了，这一轮停在这里。"));
    QCOMPARE(hub->ForegroundSessionId(), session); // 会话还是那一个，说“继续”就接着来
}

// 这边有没存的修改：什么都不丢，由作者决定留哪一份。
void ProjectWatchTests::OutsideSaveKeepsUnsavedEdits() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto key = QStringLiteral("mapSave/backupDirectory"); const auto backups = QSettings{}.value(key);
    const auto restore = qScopeGuard([&] { if (backups.isValid()) QSettings{}.setValue(key, backups); else QSettings{}.remove(key); });
    QSettings{}.setValue(key, fixture.filePath("backups"));
    const auto name = fixture.filePath("open.w3x");
    const auto map = NativePath(name);
    QVERIFY(WriteMap(map, 420));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    window.reloadMapByItself_ = true;
    QVERIFY(window.OpenMapArchivePath(map));
    QVERIFY(War3Map::Tests::InstallOwnedGameBase(*window.project_, War3Map::ObjectData::ObjectType::Unit, "hfoo"));
    QVERIFY(ChangeHealth(window, 555));
    QVERIFY(SaveOutside(map, 731));
    QTRY_VERIFY_WITH_TIMEOUT(!window.projectNoticeBar_->isHidden(), 8000);
    QCOMPARE(window.projectNoticeText_->text(), QStringLiteral("地图被别的程序改过 · 编辑器里还有没保存的修改"));
    QCOMPARE(window.projectNoticeAction_->text(), QStringLiteral("重新载入"));
    QCOMPARE(Health(window), 555);
    window.projectNoticeDismiss_->click();
    QVERIFY(window.projectNoticeBar_->isHidden());
    QVERIFY(SaveOutside(map, 640)); // 又存了一次：再说一遍
    QTRY_VERIFY_WITH_TIMEOUT(!window.projectNoticeBar_->isHidden(), 8000);

    const auto theirs = Read(name);
    QVERIFY(!window.RunMapSave({}, true, false)); // 没有人能回答：不保存，写明原因
    QVERIFY(HasCode(window, "MAP_FILE_CHANGED_OUTSIDE"));
    QCOMPARE(Read(name), theirs);
    {
        const Answer answer(QStringLiteral("取消"));
        QVERIFY(!window.RunMapSave({}, true, true));
        QCOMPARE(answer.asked, QStringLiteral("地图被别的程序改过"));
        QVERIFY(window.saveCancelledByUser_);
    }
    QCOMPARE(Read(name), theirs);
    QVERIFY(Health(window) == 555 && !window.EditsSaved() && !window.project_->savingMap_);
    {
        const Answer answer(QStringLiteral("换掉它，保存"));
        QVERIFY(window.RunMapSave({}, true, true));
        QVERIFY(!answer.asked.isEmpty());
    }
    QVERIFY(HoldsHealth(map, 555) && window.EditsSaved() && window.projectNoticeBar_->isHidden());
    const auto kept = QDir(fixture.filePath("backups")).entryInfoList({"*.w3x"}, QDir::Files);
    QCOMPARE(kept.size(), 1);
    QCOMPARE(Read(kept.front().filePath()), theirs); // 那边的内容在备份里
    {
        const Answer answer(QStringLiteral("取消"));
        QVERIFY(ChangeHealth(window, 666) && window.RunMapSave({}, true, true)); // 接着保存不再问
        QVERIFY(answer.asked.isEmpty());
    }

    // 助手存图：没有得到作者同意就不存，并告诉它先去问；同意了的这一次照存。
    QVERIFY(ChangeHealth(window, 700) && SaveOutside(map, 701));
    QTRY_VERIFY_WITH_TIMEOUT(!window.projectNoticeBar_->isHidden(), 8000);
    {
        const Answer answer(QStringLiteral("取消"));
        War3Map::QtApp::LiveEditorTools tools(*window.project_);
        tools.SetSaveHandler([&](const std::filesystem::path& path, bool inPlace, bool, bool) { return window.RunMapSave(path, inPlace, true); });
        const auto state = tools.Invoke("editor_state", {});
        QCOMPARE(state.value("map_file").toString(), QStringLiteral("changed_outside"));
        QJsonObject save{{"project_identity", state.value("project_identity")}, {"expected_revision", state.value("revision")}, {"in_place", true}};
        const auto refused = QString::fromUtf8(QJsonDocument(tools.Invoke("editor_save_map", save)).toJson(QJsonDocument::Compact));
        QVERIFY2(refused.contains("MAP_FILE_CHANGED_OUTSIDE") && refused.contains("MAP_FILE_CHANGED_NEXT_STEP"), qPrintable(refused));
        QVERIFY(HoldsHealth(map, 701));
        save.insert("replace_changed_file", true);
        const auto saved = tools.Invoke("editor_save_map", save);
        QVERIFY2(saved.value("saved").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(saved).toJson())));
        QVERIFY(HoldsHealth(map, 700) && answer.asked.isEmpty());
        QCOMPARE(tools.Invoke("editor_state", {}).value("map_file").toString(), QStringLiteral("as_opened"));
    }

    // 另存为：两份都留着，以后编辑的是新的这一份。
    const auto mine = fixture.filePath("mine.w3x");
    QVERIFY(ChangeHealth(window, 777) && SaveOutside(map, 808));
    {
        const Answer answer(QStringLiteral("另存为…"), mine);
        QVERIFY(window.RunMapSave({}, true, true));
        QVERIFY(!answer.asked.isEmpty());
    }
    QVERIFY(HoldsHealth(map, 808) && HoldsHealth(NativePath(mine), 777));
    QVERIFY(window.project_->sourceArchivePath_ == NativePath(mine));

    // 重新载入会丢掉没存的修改，先问。
    QVERIFY(ChangeHealth(window, 321) && SaveOutside(NativePath(mine), 909));
    QTRY_VERIFY_WITH_TIMEOUT(!window.projectNoticeBar_->isHidden(), 8000);
    {
        const Answer answer(QStringLiteral("继续编辑"));
        window.projectNoticeAction_->click();
        QVERIFY(!answer.asked.isEmpty() && Health(window) == 321 && !window.projectNoticeBar_->isHidden());
    }
    {
        const Answer answer(QStringLiteral("放弃修改并重新载入"));
        window.projectNoticeAction_->click();
        QVERIFY(!answer.asked.isEmpty() && Health(window) == 909 && window.projectNoticeBar_->isHidden());
    }
}

// 文件被移走、删掉了：内容都在内存里，存档和恢复点照样写得出，保存时在原处重新写一份。
void ProjectWatchTests::MapWhoseFileWentAwayIsWrittenAgain() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto key = QStringLiteral("mapSave/backupDirectory"); const auto backups = QSettings{}.value(key);
    const auto restore = qScopeGuard([&] { if (backups.isValid()) QSettings{}.setValue(key, backups); else QSettings{}.remove(key); });
    QSettings{}.setValue(key, fixture.filePath("backups"));
    const auto map = NativePath(fixture.filePath("open.w3x"));
    QVERIFY(WriteMap(map, 420));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    window.reloadMapByItself_ = true;
    QVERIFY(window.OpenMapArchivePath(map));
    QVERIFY(War3Map::Tests::InstallOwnedGameBase(*window.project_, War3Map::ObjectData::ObjectType::Unit, "hfoo"));
    QVERIFY(std::filesystem::remove(map));
    QTRY_VERIFY_WITH_TIMEOUT(!window.projectNoticeBar_->isHidden(), 10000);
    QVERIFY(window.projectNoticeText_->text().startsWith(QStringLiteral("地图文件不在原来的地方了")));
    QVERIFY(window.projectNoticeAction_->isHidden() && window.projectNoticeDismiss_->text() == QStringLiteral("知道了"));
    QVERIFY(ChangeHealth(window, 555));
    const auto kept = NativePath(fixture.filePath("kept.forge"));
    QVERIFY2(window.SaveEditorProjectToPath(kept, true), qPrintable(window.statusBar()->currentMessage()));
    {
        const Answer answer(QStringLiteral("取消"));
        QVERIFY(window.RunMapSave({}, true, true));
        QVERIFY(answer.asked.isEmpty());
    }
    QVERIFY(HoldsHealth(map, 555) && window.EditsSaved() && window.projectNoticeBar_->isHidden());
    QVERIFY(QDir(fixture.filePath("backups")).entryList({"*.w3x"}, QDir::Files).isEmpty());
    MainWindow second(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(second.OpenEditorProjectPath(kept));
    QCOMPARE(Health(second), 555);
}

// 原版编辑器开着图的时候不让别人换掉它：一按保存就说是谁占着，那边关掉以后接着存。
void ProjectWatchTests::MapHeldByAnotherProgramIsNamedBeforeSaving() {
    QTemporaryDir fixture; QVERIFY(fixture.isValid());
    const auto key = QStringLiteral("mapSave/backupDirectory"); const auto backups = QSettings{}.value(key);
    const auto restore = qScopeGuard([&] { if (backups.isValid()) QSettings{}.setValue(key, backups); else QSettings{}.remove(key); });
    QSettings{}.setValue(key, fixture.filePath("backups"));
    const auto map = NativePath(fixture.filePath("open.w3x"));
    QVERIFY(WriteMap(map, 420));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenMapArchivePath(map));
    QVERIFY(War3Map::Tests::InstallOwnedGameBase(*window.project_, War3Map::ObjectData::ObjectType::Unit, "hfoo"));
    QVERIFY(ChangeHealth(window, 555));
    HANDLE other = CreateFileW(map.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY(other != INVALID_HANDLE_VALUE);
    const auto letGo = qScopeGuard([&] { if (other) CloseHandle(other); });
    QVERIFY(!window.RunMapSave({}, true, false)); // 没有人能回答
    QVERIFY(HasCode(window, "MAP_FILE_HELD") && !HasCode(window, "REPLACE_FAILED"));
    {
        const Answer answer(QStringLiteral("取消"));
        QVERIFY(!window.RunMapSave({}, true, true));
        QCOMPARE(answer.asked, QStringLiteral("地图正被别的程序开着"));
        QVERIFY(window.saveCancelledByUser_);
    }
    const auto mine = fixture.filePath("mine.w3x");
    {
        const Answer answer(QStringLiteral("再试一次"));
        QTimer::singleShot(1800, &window, [&] { CloseHandle(std::exchange(other, nullptr)); });
        QVERIFY(window.RunMapSave({}, true, true));
        QCOMPARE(answer.asked, QStringLiteral("地图正被别的程序开着"));
    }
    QVERIFY(HoldsHealth(map, 555) && window.EditsSaved());
    other = CreateFileW(map.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY(other != INVALID_HANDLE_VALUE && ChangeHealth(window, 600));
    {
        const Answer answer(QStringLiteral("另存为…"), mine);
        QVERIFY(window.RunMapSave({}, true, true));
    }
    QVERIFY(HoldsHealth(map, 555) && HoldsHealth(NativePath(mine), 600));
}

void ProjectWatchTests::DirectoryEventsDoNotDiscardEdits() {
    QTemporaryDir fixture;
    QVERIFY(fixture.isValid());
    const auto root = fixture.filePath("workspace");
    const auto source = root + "/table/unit.ini";
    QVERIFY(Write(source, kUnit));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenWorkspacePath(NativePath(root)));
    auto* document = window.project_->objectDocuments_[0].get();
    QVERIFY(document && document->Objects().size() == 1);
    const auto& object = document->Objects().front();
    QVERIFY(!object.modifications.empty());
    QVERIFY(document->SetModification(object.key, object.modifications.front().key, std::int32_t{888}).Succeeded());
    window.objectsModule_->MarkCurrentObjectDocumentDirty();
    const auto edited = document->DocumentFingerprint();
    QVERIFY(window.CheckProjectSources());
    QVERIFY(!window.project_->sourceChangeSuspected_);
    QVERIFY(Write(source, "[hfoo]\n_parent=\"hfoo\"\nuhpm=999\n"));
    QTRY_VERIFY_WITH_TIMEOUT(window.project_->sourceChangeSuspected_, 4000);
    QVERIFY(!window.project_->sourceChangeConfirmed_);
    QVERIFY(!window.projectNoticeBar_->isHidden());
    QCOMPARE(window.projectNoticeAction_->text(), QString::fromUtf8("检查来源"));
    QCOMPARE(document->DocumentFingerprint(), edited);
    QVERIFY(window.project_->objectDirty_[0]);

    window.projectNoticeAction_->click();
    QVERIFY(window.project_->sourceChangeConfirmed_);
    QCOMPARE(window.project_->objectDocuments_[0].get(), document);
    QCOMPARE(document->DocumentFingerprint(), edited);
    QVERIFY(!window.SaveEditorProjectToPath(NativePath(fixture.filePath("rejected.forge"))));
    QVERIFY(!QFileInfo::exists(fixture.filePath("rejected.forge")));
    window.projectNoticeDismiss_->click();
    QVERIFY(window.projectNoticeBar_->isHidden());
    QVERIFY(window.project_->sourceChangeSuspected_);
    QCOMPARE(document->DocumentFingerprint(), edited);

    // 恢复为相同内容后可消除疑似事件，不更改已编辑的内存文档。
    QVERIFY(Write(source, kUnit));
    QVERIFY(window.CheckProjectSources());
    QVERIFY(!window.project_->sourceChangeSuspected_);
    QVERIFY(!window.project_->sourceChangeConfirmed_);
    QCOMPARE(document->DocumentFingerprint(), edited);
}

void ProjectWatchTests::ProjectReplacementIsCheckedAndWatcherRearmed() {
    QTemporaryDir fixture;
    QVERIFY(fixture.isValid());
    const auto project = fixture.filePath("opened.forge");
    const auto replacement = fixture.filePath("replacement.forge");
    QVERIFY(Write(project, "first project snapshot"));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    window.project_->projectFilePath_ = NativePath(project);
    const auto sha = War3Map::Sha256File(window.project_->projectFilePath_);
    QVERIFY(sha.Succeeded());
    window.project_->projectFileSha256_ = *sha.value;
    window.RefreshProjectWatch();
    QVERIFY(window.CheckProjectSources());
    QVERIFY(Write(replacement, "concurrently replaced snapshot"));
    QVERIFY(QFile::remove(project));
    QVERIFY(QFile::rename(replacement, project));
    QTRY_VERIFY_WITH_TIMEOUT(window.project_->sourceChangeSuspected_, 4000);
    QVERIFY(!window.project_->sourceChangeConfirmed_);
    QVERIFY(!window.CheckProjectSources());
    QCOMPARE(window.project_->projectFileSha256_, *sha.value);
    QVERIFY(window.project_->sourceChangeConfirmed_);
    QVERIFY(window.project_->projectWatch_->files().contains(QDir::cleanPath(project)));
    QVERIFY(Write(project, "first project snapshot"));
    QVERIFY(window.CheckProjectSources());
    QVERIFY(!window.project_->sourceChangeConfirmed_);
}

void ProjectWatchTests::RecoveryNoticeRespectsStartupModeAndPreservesSnapshot() {
    QTemporaryDir fixture;
    QVERIFY(fixture.isValid());
    const auto root = fixture.filePath("workspace");
    const auto recovery = fixture.filePath("recover.forge");
    QVERIFY(Write(root + "/table/unit.ini", kUnit));
    MainWindow writer(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(writer.OpenWorkspacePath(NativePath(root)));
    QVERIFY(writer.SaveEditorProjectToPath(NativePath(recovery), true));
    const auto bytes = Read(recovery);
    QVERIFY(!bytes.isEmpty());
    QSettings{}.setValue("project/latestRecovery", recovery);
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    window.ShowRecoveryNotice();
    QVERIFY(window.project_->recoveryNoticePath_.empty());
    QVERIFY(window.projectNoticeBar_->isHidden());

    // 只切换该通知方法的模式；不载入机器上的游戏、UI 或目录设置。
    window.startupMode_ = MainWindow::StartupMode::Normal;
    window.ShowRecoveryNotice();
    QCOMPARE(window.project_->recoveryNoticePath_, NativePath(recovery));
    QCOMPARE(window.projectNoticeAction_->text(), QString::fromUtf8("恢复编辑"));
    QVERIFY(!window.projectNoticeBar_->isHidden());
    window.projectNoticeDismiss_->click();
    QVERIFY(window.projectNoticeBar_->isHidden());
    QCOMPARE(Read(recovery), bytes);
    QCOMPARE(QSettings{}.value("project/latestRecovery").toString(), recovery);

    window.ShowRecoveryNotice();
    window.projectNoticeAction_->click();
    QVERIFY(!window.project_->projectRoot_.empty());
    QVERIFY(window.project_->objectDocuments_[0]);
    QVERIFY(window.project_->recoveryNoticePath_.empty());
    QCOMPARE(Read(recovery), bytes);

    // “不用了”：以后不再提示这一个，文件不动。
    window.ShowRecoveryNotice();
    QVERIFY(!window.projectNoticeForget_->isHidden() && window.projectNoticeText_->text().contains(QStringLiteral("recover.forge · ")));
    window.projectNoticeForget_->click(); QVERIFY(window.project_->recoveryNoticePath_ != NativePath(recovery));
    window.ShowRecoveryNotice(); QVERIFY(window.project_->recoveryNoticePath_ != NativePath(recovery));
    QCOMPARE(Read(recovery), bytes);
    QSettings{}.remove("project/forgottenRecovery");
}

// 异常退出后多半是双击地图重开：开了图，提示还得在。旧版本留下的多半早就存好了，开了图就收起来。
void ProjectWatchTests::RecoveryNoticeStaysWhenAMapIsOpened() {
    QTemporaryDir fixture;
    QVERIFY(fixture.isValid());
    const auto root = fixture.filePath("workspace"), older = fixture.filePath("8604a91a-cc68-42e7-9e76-cd5d1a28ebdc.forge");
    const auto point = War3Map::QtProject::RecoveryFolder() + QStringLiteral("/样例.recovery-1-00ff.forge"); // 没有 1 号进程
    const auto cleanup = qScopeGuard([&] { QFile::remove(point); });
    QVERIFY(QDir().mkpath(War3Map::QtProject::RecoveryFolder()) && Write(root + "/table/unit.ini", kUnit));
    MainWindow writer(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(writer.OpenWorkspacePath(NativePath(root)));
    QVERIFY(writer.SaveEditorProjectToPath(NativePath(point), true) && QFile::copy(point, older));
    for (const auto& [latest, stays] : {std::pair{point, true}, std::pair{older, false}}) {
        QSettings{}.setValue("project/latestRecovery", latest);
        MainWindow window(MainWindow::StartupMode::HeadlessProbe);
        window.startupMode_ = MainWindow::StartupMode::Normal;
        window.ShowRecoveryNotice();
        window.startupMode_ = MainWindow::StartupMode::HeadlessProbe;
        QCOMPARE(window.project_->recoveryNoticePath_, NativePath(latest));
        QVERIFY(window.OpenWorkspacePath(NativePath(root)));
        QCOMPARE(window.project_->recoveryNoticePath_, stays ? NativePath(latest) : std::filesystem::path{});
        QCOMPARE(window.projectNoticeForget_->isHidden(), !stays);
        if (!stays) continue;
        QVERIFY(window.projectNoticeText_->text().contains(QStringLiteral("样例 · ")));
        // 从菜单里打开的也是它，不用再问
        QVERIFY(window.OpenEditorProjectPath(NativePath(latest)));
        QVERIFY(window.project_->recoveryNoticePath_.empty() && window.projectNoticeForget_->isHidden());
        QCOMPARE(window.project_->restoredRecoveryPath_, NativePath(latest));
        QVERIFY(QFile::exists(latest));
    }
    QSettings{}.remove("project/latestRecovery");
}

void ProjectWatchTests::InvalidRecoveryPreservesOpenSession() {
    QTemporaryDir fixture;
    QVERIFY(fixture.isValid());
    const auto root = fixture.filePath("workspace");
    const auto invalid = fixture.filePath("invalid.forge");
    QVERIFY(Write(root + "/table/unit.ini", kUnit));
    QVERIFY(Write(invalid, "not a project archive"));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenWorkspacePath(NativePath(root)));
    const auto* document = window.project_->objectDocuments_[0].get();
    QVERIFY(document);
    const auto fingerprint = document->DocumentFingerprint();
    QSettings{}.setValue("project/latestRecovery", invalid);
    window.startupMode_ = MainWindow::StartupMode::Normal;
    window.ShowRecoveryNotice();
    window.projectNoticeAction_->click();
    QCOMPARE(window.project_->objectDocuments_[0].get(), document);
    QCOMPARE(document->DocumentFingerprint(), fingerprint);
    QCOMPARE(window.project_->projectRoot_, NativePath(root));
    QVERIFY(!window.project_->recoveryNoticePath_.empty());
    QCOMPARE(Read(invalid), QByteArray("not a project archive"));
    // 失败不能像没反应：提示条换成失败原因，按钮留着可以再试，状态栏也有一句。
    QVERIFY(!window.projectNoticeBar_->isHidden());
    QCOMPARE(window.projectNoticeText_->text(), QString::fromUtf8("恢复失败 · 工程文件不完整"));
    QCOMPARE(window.projectNoticeAction_->text(), QString::fromUtf8("恢复编辑"));
    QVERIFY(window.statusBar()->currentMessage().contains(QString::fromUtf8("工程文件不完整")));
    window.ShowRecoveryNotice();
    QVERIFY(window.projectNoticeText_->text().startsWith(QString::fromUtf8("可恢复工程 · ")));
}

void ProjectWatchTests::WatchBudgetIsVisibleAndResetClearsObservation() {
    QTemporaryDir fixture;
    QVERIFY(fixture.isValid());
    const auto root = fixture.filePath("workspace");
    QVERIFY(Write(root + "/table/unit.ini", kUnit));
    for (int i = 0; i < 2050; ++i)
        QVERIFY(Write(root + "/assets/" + QString::number(i) + ".bin", "x"));
    MainWindow window(MainWindow::StartupMode::HeadlessProbe);
    QVERIFY(window.OpenWorkspacePath(NativePath(root)));
    QVERIFY(window.project_->projectWatchLimited_);
    QVERIFY(window.project_->projectWatch_->files().size() + window.project_->projectWatch_->directories().size() <= 2048);
    QVERIFY(window.projectNoticeText_->text().contains(QString::fromUtf8("部分路径未实时监测")));
    QVERIFY(window.CheckProjectSources());
    const auto unobserved = root + "/assets/new-unobserved.bin";
    QVERIFY(Write(unobserved, "new source member"));
    // 无论该路径是否被实时观察，显式检查仍会枚举全部来源。
    QVERIFY(!window.CheckProjectSources());
    window.ResetProjectState();
    QVERIFY(window.project_->projectWatch_->files().isEmpty());
    QVERIFY(window.project_->projectWatch_->directories().isEmpty());
    QVERIFY(!window.project_->sourceChangeSuspected_);
    QVERIFY(!window.project_->projectWatchLimited_);
    QVERIFY(window.projectNoticeBar_->isHidden());
}

int main(int argc, char** argv) {
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName("War3MapEditor64Tests");
    QCoreApplication::setApplicationName("ProjectWatchTests");
    QTemporaryDir fixture;
    if (!fixture.isValid()) return 1;
    // 设置和恢复提取都留在测试临时目录，不能污染作者的启动状态。
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, fixture.filePath("settings"));
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, fixture.filePath("system-settings"));
    const auto previousTmp = qgetenv("TMP");
    const auto previousTemp = qgetenv("TEMP");
    qputenv("TMP", QFile::encodeName(fixture.path()));
    qputenv("TEMP", QFile::encodeName(fixture.path()));
    ProjectWatchTests tests;
    const int result = QTest::qExec(&tests, argc, argv);
    qputenv("TMP", previousTmp);
    qputenv("TEMP", previousTemp);
    return result;
}

#include "ProjectWatchTests.moc"
