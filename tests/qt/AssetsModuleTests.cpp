#include "AssetsModule.h"
#include "EditorProject.h"
#include "MapSaveJob.h"
#include "Fonts/FontLoader.h"
#include "Icons/SvgIcons.h"
#include "Theme/ThemeManager.h"
#include "Modules/ModuleRegistry.h"
#include "Shell/ShellWindow.h"

#include "War3MapCore/Image/BlpImage.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QApplication>
#include <QAbstractItemModel>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QUrl>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QUndoStack>

#include <algorithm>
#include <functional>
#include <memory>
#include <span>

using namespace War3Map;

namespace {

QString WriteFile(const QTemporaryDir& dir, const QString& name, const QByteArray& bytes) {
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return {};
    return path;
}

std::vector<std::byte> Bytes(std::string_view text) {
    std::vector<std::byte> bytes;
    for (const char c : text) bytes.push_back(static_cast<std::byte>(c));
    return bytes;
}

std::vector<std::byte> MemberBytes(const MapArchiveSession& archive, std::string_view name) {
    const auto member = archive.ReadMember(name);
    return member.value.value_or(std::vector<std::byte>{});
}

// 模型里写着图标两次，也写着它自己。
using namespace std::string_view_literals;
constexpr std::string_view kFooModel = "MDLX TEXS war3mapImported\\BTNHero.blp\0 units\\foo.mdl war3mapimported/btnhero.BLP"sv;

// 原创合成归档：地图数据 + 两个按钮图标（一个有暂停图标）+ 一个模型。
bool OpenSyntheticMap(const QTemporaryDir& dir, QtProject::EditorProject& project) {
    Image::DecodedImage icon;
    icon.width = 2;
    icon.height = 2;
    icon.rgba.assign(16, std::byte{200});
    const auto blp = Image::EncodeBlpPaletted(icon);
    if (!blp.Succeeded()) return false;
    const std::filesystem::path path = dir.filePath(QStringLiteral("assets.w3x")).toStdWString();
    const std::vector<Mpq::MpqBuildFile> files{
        {"war3map.w3i", Bytes("synthetic"), false},
        {"war3mapImported\\BTNHero.blp", *blp.value, false},
        {"ReplaceableTextures\\CommandButtons\\BTNOk.blp", *blp.value, false},
        {"ReplaceableTextures\\CommandButtonsDisabled\\DISBTNOk.blp", *blp.value, false},
        {"Units\\Foo.mdx", Bytes(kFooModel), false},
    };
    if (!Mpq::WriteMpqArchive(path, files).Succeeded()) return false;
    auto session = MapArchiveSession::Open(path);
    if (!session.Succeeded()) return false;
    project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*session.value));
    project.sourceArchivePath_ = path; project.projectRoot_ = path.parent_path(); project.ResetEditTracking();
    return project.editTrackingReady_ && !project.editTrackingFailed_;
}


QByteArray ReadDiskFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

struct AssetDropResult {
    Qt::DropAction enterProposed = Qt::IgnoreAction;
    Qt::DropAction dropProposed = Qt::IgnoreAction;
    Qt::DropAction enterAction = Qt::IgnoreAction;
    Qt::DropAction dropAction = Qt::IgnoreAction;
    bool enterAccepted = false;
    bool dropAccepted = false;
};

// 只记下模块报上来的选中和要去的地方。
class SelectionHost final : public Shell::ModuleHost {
public:
    std::vector<Plugins::SelectionRecord> selections;
    std::vector<Shell::NavigationTarget> targets;
    QString status;
    void Navigate(const Shell::NavigationTarget& target) override { targets.push_back(target); }
    void ActivateModule(const Shell::ModuleId&) override {}
    void ShowStatusMessage(const QString& text, int) override { status = text; }
    void UndoStackChanged(const Shell::ModuleId&) override {}
    void ReportSelection(const Plugins::SelectionRecord& selection) override { selections.push_back(selection); }
};

QString SelectionText(const Plugins::SelectionRecord& record) {
    QStringList ids;
    for (const auto& id : record.ids) ids << QString::fromStdString(id);
    return QStringLiteral("%1/%2/%3/%4#%5").arg(QString::fromStdString(record.module), QString::fromStdString(record.kind),
        QString::fromStdString(record.container), ids.join(QLatin1Char(',')), QString::number(record.count));
}

AssetDropResult SendAssetDrop(QTreeView& view, const QPoint& position, const QMimeData& mime,
    Qt::DropActions possible, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QDragEnterEvent enter(position, possible, &mime, Qt::LeftButton, modifiers);
    const auto enterProposed = enter.proposedAction();
    QApplication::sendEvent(view.viewport(), &enter);
    QDropEvent drop(QPointF(position), possible, &mime, Qt::LeftButton, modifiers);
    const auto dropProposed = drop.proposedAction();
    QApplication::sendEvent(view.viewport(), &drop);
    return {enterProposed, dropProposed, enter.dropAction(), drop.dropAction(),
        enter.isAccepted(), drop.isAccepted()};
}

// 用到图标的地方：触发器 Setup 的一条动作，单位 h000 的图标。
bool AddUsages(const QTemporaryDir& dir, QtProject::EditorProject& project) {
    QDir(dir.path()).mkpath(QStringLiteral("ui/base"));
    if (WriteFile(dir, QStringLiteral("ui/config"), "base\n").isEmpty()
        || WriteFile(dir, QStringLiteral("ui/base/define.txt"), "[TriggerTypes]\nstring=0,1,1,string\n").isEmpty()
        || WriteFile(dir, QStringLiteral("ui/base/action.txt"), "[ShowIcon]\ndescription=\"显示图标 ${图标}\"\n[[.args]]\ntype=string\n").isEmpty()) return false;
    auto catalog = Trigger::UiCatalog::Load(dir.path().toStdWString());
    if (!catalog.Succeeded()) return false;
    project.uiCatalog_ = std::make_unique<Trigger::UiCatalog>(std::move(*catalog.value));
    auto triggers = std::make_unique<Trigger::TriggerDocument>();
    Trigger::ArgumentNode icon;
    icon.id = 100; icon.type = 3; icon.value.text = "war3mapImported\\BTNHero.blp";
    triggers->argumentNodes = {icon};
    Trigger::EcaNode show;
    show.id = 200; show.type = 2; show.name.text = "ShowIcon"; show.arguments = {0};
    triggers->ecaNodes = {show};
    Trigger::TriggerRecord setup;
    setup.id = 1; setup.name.text = "Setup"; setup.ecas = {0};
    triggers->triggers = {setup};
    project.triggerDocument_ = std::move(triggers);
    constexpr std::string_view units = "[h000]\n_parent=\"hfoo\"\nuico=\"war3mapImported\\\\BTNHero.blp\"\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(units.data(), units.size())));
    project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    return project.objectDocuments_[0] != nullptr;
}

QStringList UsageRows(const QTreeWidget& list) {
    QStringList rows;
    for (int row = 0; row < list.topLevelItemCount(); ++row) {
        const auto* item = list.topLevelItem(row);
        rows << item->text(0) + QLatin1Char('|') + item->text(1);
        for (int child = 0; child < item->childCount(); ++child) rows << QStringLiteral("> ") + item->child(child)->text(0) + QLatin1Char('|') + item->child(child)->text(1);
    }
    return rows;
}

// 打开属性窗口，等图里的文件都看完再交给 look；之后窗口还开着就按取消关掉。
QStringList LookAtUsages(Modules::AssetsModule& module, const QString& path, const std::function<void(QDialog&, QTreeWidget&)>& look = {}) {
    QStringList rows;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        auto* list = dialog ? dialog->findChild<QTreeWidget*>(QStringLiteral("assetUsages")) : nullptr;
        if (!list) return;
        const auto searching = [&] { return UsageRows(*list).join(QLatin1Char('\n')).contains(QStringLiteral("正在查找")); };
        (void)QTest::qWaitFor([&] { return !searching(); });
        rows = UsageRows(*list);
        rows.prepend(dialog->findChild<QLabel*>(QStringLiteral("assetUsagesTitle"))->text());
        if (look) look(*dialog, *list);
        if (dialog->isVisible()) dialog->reject();
    });
    module.EditProperties(path);
    return rows;
}

} // namespace

class AssetsModuleTests final : public QObject {
    Q_OBJECT
private slots:
    void QueueDeduplicatesAndSuggestsPaths();
    void ExternalResourceDropUsesCopyQueueAndJointUndo();
    void InternalResourceDropKeepsMoveContract();
    void ExplorerFoldersMoveRenameDeleteWithUndo();
    void PropertiesDialogValidatesCustomPath();
    void PropertiesListEveryPlaceThatUsesTheFile();
    void UsagesOpenTheirPlace();
    void MovesInShellKeepingWidget();
    void PendingReplacementHasOneEffectiveIdentityAndJointUndo();
    void ReplacementMoveAndReturnUseExistingSavePreparation();
    void SharedStackRejectsPartialAndStaleAssetEdits();
    void DuplicatePendingSourcesStayAmbiguous();
    void MovedSourceThenReimportedOriginalPathPreservesBothLayers();
    void ReplaceFileKeepsPathAndNameWithUndo();
    void ReplaceRenamedAssetWritesNewContentOnce();
    void NavigationRestoresExactPathAndFilterWithoutEditing();
    void NavigationRefusesMissingPathAndFolderWithoutFallback();
    void SelectionIsReportedToHost();
};

// 选中资源报资源（所属是所在文件夹），没选资源时报当前文件夹。
void AssetsModuleTests::SelectionIsReportedToHost() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    SelectionHost host; Modules::AssetsModule module(project); module.AttachHost(&host); (void)module.Widget();
    const auto last = [&host] { return host.selections.empty() ? QString() : SelectionText(host.selections.back()); };
    QVERIFY(module.Reveal({"assets", "file", "Units\\Foo.mdx", {}}));
    QCOMPARE(module.FileList()->selectionModel()->selectedRows().size(), 1);
    QTRY_VERIFY(last().startsWith(QStringLiteral("assets/asset/Units/")));
    QVERIFY2(last().endsWith(QStringLiteral("Foo.mdx#1")), qPrintable(last()));
    module.OpenFolder(QStringLiteral("ReplaceableTextures\\CommandButtons"));
    QTRY_COMPARE(last(), QStringLiteral("assets/folder//%1#1").arg(module.CurrentFolder()));
    QVERIFY(!module.CurrentFolder().isEmpty());
}

void AssetsModuleTests::NavigationRestoresExactPathAndFilterWithoutEditing() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    Modules::AssetsModule module(project); auto* page = module.Widget();
    auto* search = page->findChild<QLineEdit*>("assetSearch"); QVERIFY(search);
    QVERIFY(module.Reveal({"assets", "file", "Units\\Foo.mdx", {}}));
    search->setText("Foo");
    const auto bookmark = module.CaptureNavigationBookmark(); QVERIFY(bookmark.has_value());
    const auto assets = project.CaptureAssets(); const auto undoCount = module.UndoStack()->count();
    QVERIFY(module.Reveal({"assets", "file", "ReplaceableTextures\\CommandButtons\\BTNOk.blp", {}}));
    search->setText("BTN");
    QCOMPARE(module.RestoreNavigationBookmark(*bookmark), Shell::NavigationRestoreResult::Restored);
    QCOMPARE(module.CurrentFolder(), QStringLiteral("Units")); QCOMPARE(search->text(), QStringLiteral("Foo"));
    QCOMPARE(module.FileList()->currentIndex().data(Qt::UserRole + 1).toString(), QStringLiteral("Units\\Foo.mdx"));
    QCOMPARE(module.FileList()->selectionModel()->selectedRows().size(), 1);
    QCOMPARE(project.CaptureAssets(), assets); QCOMPARE(module.UndoStack()->count(), undoCount);
}

void AssetsModuleTests::NavigationRefusesMissingPathAndFolderWithoutFallback() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    Modules::AssetsModule module(project); module.Widget();
    QVERIFY(module.Reveal({"assets", "file", "Units\\Foo.mdx", {}}));
    const auto bookmark = module.CaptureNavigationBookmark(); QVERIFY(bookmark.has_value());
    QVERIFY(module.DeleteAssets({"Units\\Foo.mdx"}).isEmpty());
    module.OpenFolder("ReplaceableTextures\\CommandButtons");
    const auto view = module.SaveViewState(); const auto assets = project.CaptureAssets();
    QCOMPARE(module.RestoreNavigationBookmark(*bookmark), Shell::NavigationRestoreResult::Invalid);
    QCOMPARE(module.SaveViewState(), view); QCOMPARE(project.CaptureAssets(), assets);
    auto malformed = *bookmark; malformed["folder"] = "MissingFolder";
    QCOMPARE(module.RestoreNavigationBookmark(malformed), Shell::NavigationRestoreResult::Invalid);
    QCOMPARE(module.CurrentFolder(), QStringLiteral("ReplaceableTextures\\CommandButtons"));
    malformed = *bookmark; malformed["filter"] = 7;
    QCOMPARE(module.RestoreNavigationBookmark(malformed), Shell::NavigationRestoreResult::Invalid);
    QCOMPARE(module.SaveViewState(), view);
}

void AssetsModuleTests::PendingReplacementHasOneEffectiveIdentityAndJointUndo() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    const auto sourceSha = Sha256File(project.archiveSession_->SourcePath()); QVERIFY(sourceSha.Succeeded());
    const auto newFile = WriteFile(dir, "Foo.mdx", "replacement-model"); QVERIFY(!newFile.isEmpty());
    Modules::AssetsModule module(project); module.Widget();
    module.AddFiles({newFile}, "Units");
    QCOMPARE(module.UndoStack(), project.AssetUndoStack());
    const auto before = project.CaptureAssets();
    const auto entries = project.AssetEntries(); QCOMPARE(entries.size(), std::size_t{4});
    const auto replacement = std::find_if(entries.begin(), entries.end(), [](const auto& entry) { return entry.path == "Units\\Foo.mdx"; });
    QVERIFY(replacement != entries.end()); QVERIFY(replacement->Pending() && replacement->Replacement());
    QCOMPARE(replacement->originalPath, QStringLiteral("Units\\Foo.mdx")); QCOMPARE(replacement->size, qint64{17});
    module.OpenFolder("Units"); QCOMPARE(module.ListedRows().size(), 1);
    QVERIFY(module.ListedRows().front().contains(QStringLiteral("待替换")));
    QSignalSpy changed(&project, &QtProject::EditorProject::ImportsChanged);
    QVERIFY(module.DeleteAssets({"units/Foo.mdx"}).isEmpty());
    QCOMPARE(changed.count(), 1); QVERIFY(project.pendingImports_.empty()); QCOMPARE(project.AssetEntries().size(), std::size_t{3});
    QCOMPARE(project.assetEdits_.size(), std::size_t{1}); QVERIFY(project.assetEdits_.front().to.isEmpty());
    module.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == before);
    module.UndoStack()->redo(); QVERIFY(project.pendingImports_.empty()); QCOMPARE(project.AssetEntries().size(), std::size_t{3});
    module.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == before);
    QCOMPARE(MemberBytes(*project.archiveSession_, "Units\\Foo.mdx"), Bytes(kFooModel));
    QCOMPARE(Sha256File(project.archiveSession_->SourcePath()).value.value_or(""), *sourceSha.value);
    QFile pending(newFile); QVERIFY(pending.open(QIODevice::ReadOnly)); QCOMPARE(pending.readAll(), QByteArray("replacement-model"));
}

void AssetsModuleTests::ReplacementMoveAndReturnUseExistingSavePreparation() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    project.sourceArchivePath_ = project.archiveSession_->SourcePath(); project.projectRoot_ = dir.path().toStdWString(); project.ResetEditTracking();
    const auto sourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(sourceSha.Succeeded());
    const auto newFile = WriteFile(dir, "Foo.mdx", "replacement-model"); QVERIFY(!newFile.isEmpty());
    Modules::AssetsModule module(project); module.Widget(); module.AddFiles({newFile}, "Units");
    const auto beforeMove = project.CaptureAssets();
    QVERIFY(module.RenameAsset("Units\\Foo.mdx", "Models\\New.mdx").isEmpty());
    QCOMPARE(project.pendingImports_.front().archivePath, QStringLiteral("Models\\New.mdx"));
    QCOMPARE(project.assetEdits_.size(), std::size_t{1}); QVERIFY(project.assetEdits_.front().to.isEmpty());
    const auto savedState = project.CaptureAssets();
    const auto output = std::filesystem::path(dir.filePath("replacement-candidate.w3x").toStdWString());
    auto job = project.PrepareMapSave(output, false); QVERIFY(job);
    QVERIFY(job->archive->PreflightSave(job->replacements, job->removals, output).Succeeded());
    for (const auto& removed : job->removals) for (const auto& replacement : job->replacements)
        QVERIFY(QtProject::EditorProject::AssetKey(QString::fromStdString(removed)) != QtProject::EditorProject::AssetKey(QString::fromStdString(replacement.name)));
    const auto written = job->archive->SaveCandidate(output, job->replacements, job->removals); QVERIFY(written.Succeeded());
    const auto reopened = MapArchiveSession::Open(output); QVERIFY(reopened.Succeeded());
    QVERIFY(!reopened.value->HasMember("Units\\Foo.mdx"));
    QCOMPARE(MemberBytes(*reopened.value, "Models\\New.mdx"), Bytes("replacement-model"));
    const auto imp = Resources::ImportTable::Parse(MemberBytes(*reopened.value, "war3map.imp")); QVERIFY(imp.Succeeded());
    QVERIFY(std::any_of(imp.value->Entries().begin(), imp.value->Entries().end(), [](const auto& entry) { return entry.path == "Models\\New.mdx"; }));
    QVERIFY(project.CaptureAssets() == savedState);
    module.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == beforeMove);
    module.UndoStack()->redo(); QVERIFY(project.CaptureAssets() == savedState);
    QVERIFY(module.RenameAsset("Models\\New.mdx", "units/Foo.mdx").isEmpty());
    QVERIFY(project.assetEdits_.empty());
    const auto returnedOutput = std::filesystem::path(dir.filePath("returned-candidate.w3x").toStdWString());
    auto returned = project.PrepareMapSave(returnedOutput, false); QVERIFY(returned);
    QVERIFY(returned->archive->PreflightSave(returned->replacements, returned->removals, returnedOutput).Succeeded());
    QVERIFY(returned->archive->SaveCandidate(returnedOutput, returned->replacements, returned->removals).Succeeded());
    const auto back = MapArchiveSession::Open(returnedOutput); QVERIFY(back.Succeeded());
    QCOMPARE(MemberBytes(*back.value, "Units\\Foo.mdx"), Bytes("replacement-model"));
    QCOMPARE(Sha256File(project.sourceArchivePath_).value.value_or(""), *sourceSha.value);
}

void AssetsModuleTests::SharedStackRejectsPartialAndStaleAssetEdits() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    Modules::AssetsModule first(project), second(project); first.Widget(); second.Widget();
    QCOMPARE(first.UndoStack(), second.UndoStack());
    const auto before = project.CaptureAssets(); const auto index = first.UndoStack()->index();
    QSignalSpy changed(&project, &QtProject::EditorProject::ImportsChanged);
    QVERIFY(!first.DeleteAssets({"Units\\Foo.mdx", "Missing.mdx"}).isEmpty());
    QVERIFY(project.CaptureAssets() == before); QCOMPARE(first.UndoStack()->index(), index); QCOMPARE(changed.count(), 0);
    QVERIFY(first.RenameAsset("Units\\Foo.mdx", "Models\\Foo.mdx").isEmpty());
    QVERIFY(second.RenameAsset("Models\\Foo.mdx", "Models\\Bar.mdx").isEmpty());
    QCOMPARE(first.UndoStack()->count(), 2);
    first.UndoStack()->undo(); QCOMPARE(project.assetEdits_.front().to, QStringLiteral("Models\\Foo.mdx"));
    second.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == before);
    first.UndoStack()->redo();
    QVERIFY(project.MoveAsset("Models\\Foo.mdx", "Models\\External.mdx").isEmpty());
    const auto external = project.CaptureAssets(); const int signalCount = changed.count();
    first.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == external); QCOMPARE(changed.count(), signalCount);
    project.NotifyImportsChanged(); QCOMPARE(first.UndoStack()->count(), 0);
}

void AssetsModuleTests::DuplicatePendingSourcesStayAmbiguous() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    const auto a = WriteFile(dir, "a.mdx", "first"); const auto b = WriteFile(dir, "b.mdx", "second");
    project.pendingImports_ = {{"Units\\Foo.mdx", a, 5}, {"units/foo.mdx", b, 6}};
    const auto before = project.CaptureAssets();
    const auto entries = project.AssetEntries(); QCOMPARE(entries.size(), std::size_t{4});
    QVERIFY(std::any_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.ambiguous; }));
    Modules::AssetsModule module(project); module.Widget();
    QVERIFY(!module.DeleteAssets({"Units\\Foo.mdx"}).isEmpty());
    QVERIFY(!module.RenameAsset("Units\\Foo.mdx", "Models\\Foo.mdx").isEmpty());
    QVERIFY(project.CaptureAssets() == before); QCOMPARE(module.UndoStack()->count(), 0);
}

void AssetsModuleTests::MovedSourceThenReimportedOriginalPathPreservesBothLayers() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    project.sourceArchivePath_ = project.archiveSession_->SourcePath(); project.projectRoot_ = dir.path().toStdWString(); project.ResetEditTracking();
    const auto sourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(sourceSha.Succeeded());
    Modules::AssetsModule module(project); module.Widget();
    QVERIFY(module.RenameAsset("Units\\Foo.mdx", "Models\\Old.mdx").isEmpty());
    const auto movedOnly = project.CaptureAssets();
    const auto newFile = WriteFile(dir, "Foo.mdx", "replacement-model"); QVERIFY(!newFile.isEmpty()); module.AddFiles({newFile}, "Units");
    QCOMPARE(project.assetEdits_.front().to, QStringLiteral("Models\\Old.mdx"));
    const auto bothLayers = project.CaptureAssets();
    const auto output = std::filesystem::path(dir.filePath("moved-and-reimported.w3x").toStdWString());
    auto job = project.PrepareMapSave(output, false); QVERIFY(job);
    QVERIFY(job->archive->PreflightSave(job->replacements, job->removals, output).Succeeded());
    QVERIFY(job->archive->SaveCandidate(output, job->replacements, job->removals).Succeeded());
    const auto two = MapArchiveSession::Open(output); QVERIFY(two.Succeeded());
    QCOMPARE(MemberBytes(*two.value, "Models\\Old.mdx"), Bytes(kFooModel));
    QCOMPARE(MemberBytes(*two.value, "Units\\Foo.mdx"), Bytes("replacement-model"));
    const auto imports = Resources::ImportTable::Parse(MemberBytes(*two.value, "war3map.imp")); QVERIFY(imports.Succeeded());
    for (const auto path : {"Models\\Old.mdx", "Units\\Foo.mdx"})
        QVERIFY(std::any_of(imports.value->Entries().begin(), imports.value->Entries().end(), [&](const auto& entry) { return entry.path == path; }));
    QVERIFY(module.DeleteAssets({"Models\\Old.mdx"}).isEmpty());
    const auto deletedOld = project.CaptureAssets();
    const auto deletedOutput = std::filesystem::path(dir.filePath("reimported-only.w3x").toStdWString());
    auto deleted = project.PrepareMapSave(deletedOutput, false); QVERIFY(deleted);
    QVERIFY(deleted->archive->PreflightSave(deleted->replacements, deleted->removals, deletedOutput).Succeeded());
    QVERIFY(deleted->archive->SaveCandidate(deletedOutput, deleted->replacements, deleted->removals).Succeeded());
    const auto one = MapArchiveSession::Open(deletedOutput); QVERIFY(one.Succeeded());
    QVERIFY(!one.value->HasMember("Models\\Old.mdx"));
    QCOMPARE(MemberBytes(*one.value, "Units\\Foo.mdx"), Bytes("replacement-model"));
    module.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == bothLayers);
    module.UndoStack()->redo(); QVERIFY(project.CaptureAssets() == deletedOld);
    module.UndoStack()->undo(); module.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == movedOnly);
    module.UndoStack()->redo(); QVERIFY(project.CaptureAssets() == bothLayers);
    QCOMPARE(Sha256File(project.sourceArchivePath_).value.value_or(""), *sourceSha.value);
    QFile pending(newFile); QVERIFY(pending.open(QIODevice::ReadOnly)); QCOMPARE(pending.readAll(), QByteArray("replacement-model"));
}


void AssetsModuleTests::ReplaceFileKeepsPathAndNameWithUndo() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    project.sourceArchivePath_ = project.archiveSession_->SourcePath(); project.projectRoot_ = dir.path().toStdWString(); project.ResetEditTracking();
    const auto sourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(sourceSha.Succeeded());
    QVERIFY(!UiKit::SvgIcon(QStringLiteral("lucide/refresh-cw")).isNull());
    // 新文件的名字与原资源不同：替换后归档路径与名字都保持原样。
    const auto newFile = WriteFile(dir, "Foo_v2.mdx", "replacement-model"); QVERIFY(!newFile.isEmpty());
    Modules::AssetsModule module(project); module.Widget();
    const auto before = project.CaptureAssets();
    QVERIFY(module.ReplaceAssetFile("units/foo.mdx", newFile).isEmpty());
    const auto entries = project.AssetEntries(); QCOMPARE(entries.size(), std::size_t{4});
    const auto replaced = std::find_if(entries.begin(), entries.end(), [](const auto& entry) { return entry.path == "Units\\Foo.mdx"; });
    QVERIFY(replaced != entries.end()); QVERIFY(replaced->Replacement());
    QCOMPARE(replaced->originalPath, QStringLiteral("Units\\Foo.mdx")); QCOMPARE(replaced->size, qint64{17});
    QCOMPARE(project.pendingImports_.size(), std::size_t{1});
    QCOMPARE(project.pendingImports_.front().archivePath, QStringLiteral("Units\\Foo.mdx"));
    QVERIFY(project.assetEdits_.empty());
    module.OpenFolder("Units"); QCOMPARE(module.ListedRows().size(), 1);
    QVERIFY(module.ListedRows().front().contains(QStringLiteral("待替换")));
    // 缺少磁盘文件或资源时不改任何状态。
    const auto replacedState = project.CaptureAssets(); const auto index = module.UndoStack()->index();
    QVERIFY(!module.ReplaceAssetFile("Units\\Foo.mdx", dir.filePath("missing.mdx")).isEmpty());
    QVERIFY(!module.ReplaceAssetFile("Units\\Missing.mdx", newFile).isEmpty());
    QVERIFY(project.CaptureAssets() == replacedState); QCOMPARE(module.UndoStack()->index(), index);
    const auto output = std::filesystem::path(dir.filePath("replaced-in-place.w3x").toStdWString());
    auto job = project.PrepareMapSave(output, false); QVERIFY(job);
    QVERIFY(job->archive->PreflightSave(job->replacements, job->removals, output).Succeeded());
    QVERIFY(job->archive->SaveCandidate(output, job->replacements, job->removals).Succeeded());
    const auto reopened = MapArchiveSession::Open(output); QVERIFY(reopened.Succeeded());
    QCOMPARE(MemberBytes(*reopened.value, "Units\\Foo.mdx"), Bytes("replacement-model"));
    QVERIFY(!reopened.value->HasMember("Units\\Foo_v2.mdx"));
    QVERIFY(!reopened.value->HasMember("Foo_v2.mdx"));
    module.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == before);
    module.UndoStack()->redo(); QVERIFY(project.CaptureAssets() == replacedState);
    QCOMPARE(Sha256File(project.sourceArchivePath_).value.value_or(""), *sourceSha.value);
}

void AssetsModuleTests::ReplaceRenamedAssetWritesNewContentOnce() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    project.sourceArchivePath_ = project.archiveSession_->SourcePath(); project.projectRoot_ = dir.path().toStdWString(); project.ResetEditTracking();
    const auto newFile = WriteFile(dir, "Other.mdx", "replacement-model"); QVERIFY(!newFile.isEmpty());
    Modules::AssetsModule module(project); module.Widget();
    QVERIFY(module.RenameAsset("Units\\Foo.mdx", "Models\\Foo.mdx").isEmpty());
    const auto renamed = project.CaptureAssets();
    // 改名后的资源再替换：旧内容不再写到新路径，原路径删除，保存不会重复提供同一成员。
    QVERIFY(module.ReplaceAssetFile("Models\\Foo.mdx", newFile).isEmpty());
    QCOMPARE(project.pendingImports_.size(), std::size_t{1});
    QCOMPARE(project.pendingImports_.front().archivePath, QStringLiteral("Models\\Foo.mdx"));
    QCOMPARE(project.assetEdits_.size(), std::size_t{1}); QVERIFY(project.assetEdits_.front().to.isEmpty());
    QCOMPARE(project.AssetEntries().size(), std::size_t{4});
    const auto output = std::filesystem::path(dir.filePath("renamed-then-replaced.w3x").toStdWString());
    auto job = project.PrepareMapSave(output, false); QVERIFY(job);
    QVERIFY(job->archive->PreflightSave(job->replacements, job->removals, output).Succeeded());
    QVERIFY(job->archive->SaveCandidate(output, job->replacements, job->removals).Succeeded());
    const auto reopened = MapArchiveSession::Open(output); QVERIFY(reopened.Succeeded());
    QVERIFY(!reopened.value->HasMember("Units\\Foo.mdx"));
    QCOMPARE(MemberBytes(*reopened.value, "Models\\Foo.mdx"), Bytes("replacement-model"));
    const auto imp = Resources::ImportTable::Parse(MemberBytes(*reopened.value, "war3map.imp")); QVERIFY(imp.Succeeded());
    QVERIFY(std::any_of(imp.value->Entries().begin(), imp.value->Entries().end(), [](const auto& entry) { return entry.path == "Models\\Foo.mdx"; }));
    QVERIFY(std::none_of(imp.value->Entries().begin(), imp.value->Entries().end(), [](const auto& entry) { return entry.path == "Units\\Foo.mdx"; }));
    module.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == renamed);
    // 同名文件直接导入到改名目标同样按替换处理（此前保存会因重复成员失败）。
    const auto sameName = WriteFile(dir, "Foo.mdx", "dropped-model"); QVERIFY(!sameName.isEmpty());
    module.AddFiles({sameName}, "Models");
    QCOMPARE(project.assetEdits_.size(), std::size_t{1}); QVERIFY(project.assetEdits_.front().to.isEmpty());
    const auto droppedOutput = std::filesystem::path(dir.filePath("renamed-then-imported.w3x").toStdWString());
    auto dropped = project.PrepareMapSave(droppedOutput, false); QVERIFY(dropped);
    QVERIFY(dropped->archive->PreflightSave(dropped->replacements, dropped->removals, droppedOutput).Succeeded());
    QVERIFY(dropped->archive->SaveCandidate(droppedOutput, dropped->replacements, dropped->removals).Succeeded());
    const auto second = MapArchiveSession::Open(droppedOutput); QVERIFY(second.Succeeded());
    QCOMPARE(MemberBytes(*second.value, "Models\\Foo.mdx"), Bytes("dropped-model"));
    QVERIFY(!second.value->HasMember("Units\\Foo.mdx"));
}

void AssetsModuleTests::ExternalResourceDropUsesCopyQueueAndJointUndo() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    Modules::AssetsModule module(project);
    auto* page = module.Widget(); page->resize(1100, 600); page->show();
    module.OpenFolder(QStringLiteral("Units"));
    QApplication::processEvents();
    auto* files = page->findChild<QTreeView*>("assetFileList"); QVERIFY(files);
    auto* folders = page->findChild<QTreeView*>("assetFolderTree"); QVERIFY(folders);
    const auto sourceArchive = dir.filePath("assets.w3x");
    const auto sourceArchiveBytes = ReadDiskFile(sourceArchive); QVERIFY(!sourceArchiveBytes.isEmpty());
    const auto disk = WriteFile(dir, "Drop.wav", QByteArray("original-resource-bytes\r\n")); QVERIFY(!disk.isEmpty());
    const auto diskBytes = ReadDiskFile(disk); QVERIFY(!diskBytes.isEmpty());
    const auto before = project.CaptureAssets();
    auto* undo = module.UndoStack(); QVERIFY(undo); QCOMPARE(undo, project.AssetUndoStack());
    const auto initialCount = undo->count();
    QMimeData external; external.setUrls({QUrl::fromLocalFile(disk)});
    const QPoint blank(8, files->viewport()->height() - 8);
    QVERIFY(!files->indexAt(blank).isValid());
    const auto copied = SendAssetDrop(*files, blank, external, Qt::CopyAction | Qt::MoveAction, Qt::ShiftModifier);
    // 先证明构造的反例确实建议Move，再核入口主动改成Copy，避免仅测试默认Copy。
    QCOMPARE(copied.enterProposed, Qt::MoveAction); QCOMPARE(copied.dropProposed, Qt::MoveAction);
    QVERIFY(copied.enterAccepted && copied.dropAccepted);
    QCOMPARE(copied.enterAction, Qt::CopyAction); QCOMPARE(copied.dropAction, Qt::CopyAction);
    QCOMPARE(project.pendingImports_.size(), std::size_t{1});
    QCOMPARE(project.pendingImports_.front().archivePath, QStringLiteral("Units\\Drop.wav"));
    QCOMPARE(undo->count(), initialCount + 1);
    const auto first = project.CaptureAssets();
    undo->undo(); QVERIFY(project.CaptureAssets() == before);
    undo->redo(); QVERIFY(project.CaptureAssets() == first);
    QCOMPARE(ReadDiskFile(disk), diskBytes); QCOMPARE(ReadDiskFile(sourceArchive), sourceArchiveBytes);

    const auto second = WriteFile(dir, "Second.txt", QByteArray("second-resource\n")); QVERIFY(!second.isEmpty());
    const auto secondBytes = ReadDiskFile(second);
    folders->expandAll(); QApplication::processEvents();
    const auto matches = folders->model()->match(folders->model()->index(0, 0), Qt::DisplayRole,
        QStringLiteral("war3mapImported"), 1, Qt::MatchExactly | Qt::MatchRecursive);
    QVERIFY(!matches.isEmpty()); folders->scrollTo(matches.front()); QApplication::processEvents();
    const auto targetRect = folders->visualRect(matches.front()); QVERIFY(!targetRect.isEmpty());
    QMimeData toFolder; toFolder.setUrls({QUrl::fromLocalFile(second)});
    const auto inFolder = SendAssetDrop(*folders, targetRect.center(), toFolder, Qt::CopyAction);
    QVERIFY(inFolder.enterAccepted && inFolder.dropAccepted); QCOMPARE(inFolder.dropAction, Qt::CopyAction);
    QCOMPARE(project.pendingImports_.size(), std::size_t{2});
    QCOMPARE(project.pendingImports_.back().archivePath, QStringLiteral("war3mapImported\\Second.txt"));
    const auto both = project.CaptureAssets();
    undo->undo(); QVERIFY(project.CaptureAssets() == first);
    undo->redo(); QVERIFY(project.CaptureAssets() == both);

    const auto moveOnly = WriteFile(dir, "MoveOnly.txt", QByteArray("do-not-move\n")); QVERIFY(!moveOnly.isEmpty());
    const auto moveBytes = ReadDiskFile(moveOnly);
    QMimeData move; move.setUrls({QUrl::fromLocalFile(moveOnly)});
    const auto beforeRefusal = project.CaptureAssets();
    const auto countBeforeRefusal = undo->count(); const auto indexBeforeRefusal = undo->index();
    const auto rejected = SendAssetDrop(*files, blank, move, Qt::MoveAction, Qt::ShiftModifier);
    QCOMPARE(rejected.enterProposed, Qt::MoveAction); QCOMPARE(rejected.dropProposed, Qt::MoveAction);
    QVERIFY(!rejected.enterAccepted && !rejected.dropAccepted);
    QVERIFY(project.CaptureAssets() == beforeRefusal);
    QCOMPARE(undo->count(), countBeforeRefusal); QCOMPARE(undo->index(), indexBeforeRefusal);
    QCOMPARE(ReadDiskFile(moveOnly), moveBytes);
    QMimeData remote; remote.setUrls({QUrl(QStringLiteral("https://example.invalid/asset.wav"))});
    const auto remoteRejected = SendAssetDrop(*files, blank, remote, Qt::CopyAction);
    QVERIFY(!remoteRejected.enterAccepted && !remoteRejected.dropAccepted);
    QVERIFY(project.CaptureAssets() == beforeRefusal);
    QCOMPARE(undo->count(), countBeforeRefusal); QCOMPARE(undo->index(), indexBeforeRefusal);
    QCOMPARE(ReadDiskFile(disk), diskBytes); QCOMPARE(ReadDiskFile(second), secondBytes);
    QCOMPARE(ReadDiskFile(moveOnly), moveBytes); QCOMPARE(ReadDiskFile(sourceArchive), sourceArchiveBytes);
}

void AssetsModuleTests::InternalResourceDropKeepsMoveContract() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project));
    Modules::AssetsModule module(project);
    auto* page = module.Widget(); page->resize(1100, 600); page->show();
    module.OpenFolder(QStringLiteral("Units")); QApplication::processEvents();
    auto* files = page->findChild<QTreeView*>("assetFileList"); QVERIFY(files);
    auto* folders = page->findChild<QTreeView*>("assetFolderTree"); QVERIFY(folders);
    const auto entry = files->model()->index(0, 0); QVERIFY(entry.isValid());
    QCOMPARE(entry.data(Qt::DisplayRole).toString(), QStringLiteral("Foo.mdx"));
    // 使用实际列表模型生成的MIME，避免手写内部路径替代真实拖出合同。
    std::unique_ptr<QMimeData> internal(files->model()->mimeData({entry})); QVERIFY(internal);
    folders->expandAll(); QApplication::processEvents();
    const auto matches = folders->model()->match(folders->model()->index(0, 0), Qt::DisplayRole,
        QStringLiteral("war3mapImported"), 1, Qt::MatchExactly | Qt::MatchRecursive);
    QVERIFY(!matches.isEmpty()); folders->scrollTo(matches.front()); QApplication::processEvents();
    const auto targetRect = folders->visualRect(matches.front()); QVERIFY(!targetRect.isEmpty());
    const auto before = project.CaptureAssets();
    const auto source = dir.filePath("assets.w3x"); const auto sourceBytes = ReadDiskFile(source);
    const auto moved = SendAssetDrop(*folders, targetRect.center(), *internal, Qt::MoveAction, Qt::ShiftModifier);
    QCOMPARE(moved.enterProposed, Qt::MoveAction); QCOMPARE(moved.dropProposed, Qt::MoveAction);
    QVERIFY(moved.enterAccepted && moved.dropAccepted); QCOMPARE(moved.dropAction, Qt::MoveAction);
    QVERIFY(project.pendingImports_.empty()); QCOMPARE(project.assetEdits_.size(), std::size_t{1});
    QCOMPARE(project.assetEdits_.front().from, QStringLiteral("Units\\Foo.mdx"));
    QCOMPARE(project.assetEdits_.front().to, QStringLiteral("war3mapImported\\Foo.mdx"));
    const auto after = project.CaptureAssets();
    module.UndoStack()->undo(); QVERIFY(project.CaptureAssets() == before);
    module.UndoStack()->redo(); QVERIFY(project.CaptureAssets() == after);
    QCOMPARE(ReadDiskFile(source), sourceBytes);
}

void AssetsModuleTests::QueueDeduplicatesAndSuggestsPaths() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString wave = WriteFile(dir, "hit.wav", "RIFF");
    const QString texture = WriteFile(dir, "Icon.BLP", "BLP1");
    QVERIFY(!wave.isEmpty() && !texture.isEmpty());
    QtProject::EditorProject project;
    QSignalSpy edited(&project, &QtProject::EditorProject::ImportsEdited);
    QSignalSpy changed(&project, &QtProject::EditorProject::ImportsChanged);

    QCOMPARE(project.AddImportFiles({wave, wave, texture, dir.filePath("missing.mdx")}), 3);
    QCOMPARE(project.pendingImports_.size(), std::size_t{2});
    QCOMPARE(project.pendingImports_[0].archivePath, QStringLiteral("Sounds\\hit.wav"));
    QCOMPARE(project.pendingImports_[1].archivePath, QStringLiteral("Textures\\Icon.BLP"));
    QCOMPARE(project.pendingImports_[0].size, qint64{4});
    QCOMPARE(edited.count(), 1);
    QCOMPARE(changed.count(), 1);
    project.NotifyImportsChanged();
    QCOMPARE(edited.count(), 1);
    QCOMPARE(changed.count(), 2);
    QCOMPARE(QtProject::EditorProject::SuggestImportPath("a/b/Unit.mdx"), QStringLiteral("Unit.mdx"));
    QCOMPARE(QtProject::EditorProject::SuggestImportPath("x.j"), QStringLiteral("Scripts\\x.j"));
    // 按钮图标进暴雪标准文件夹（游戏按 CommandButtonsDisabled\DIS + 文件名 找暂停图标）。
    QCOMPARE(QtProject::EditorProject::SuggestImportPath("d:/icons/BTNHero.blp"), QStringLiteral("ReplaceableTextures\\CommandButtons\\BTNHero.blp"));
    QCOMPARE(QtProject::EditorProject::SuggestImportPath("DISBTNHero.blp"), QStringLiteral("ReplaceableTextures\\CommandButtonsDisabled\\DISBTNHero.blp"));
    QCOMPARE(QtProject::EditorProject::SuggestImportPath("PASAura.tga"), QStringLiteral("ReplaceableTextures\\PassiveButtons\\PASAura.tga"));
    QCOMPARE(QtProject::EditorProject::SuggestImportPath("DISPASAura.blp"), QStringLiteral("ReplaceableTextures\\CommandButtonsDisabled\\DISPASAura.blp"));
    QCOMPARE(QtProject::EditorProject::DisabledIconPath("war3mapImported\\PASAura.blp"),
        QStringLiteral("ReplaceableTextures\\CommandButtonsDisabled\\DISPASAura.blp"));
    QVERIFY(QtProject::EditorProject::DisabledIconPath("Units\\Foo.mdx").isEmpty());
}

void AssetsModuleTests::ExplorerFoldersMoveRenameDeleteWithUndo() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QtProject::EditorProject project;
    QVERIFY(OpenSyntheticMap(dir, project));
    Modules::AssetsModule module(project);
    QWidget* page = module.Widget();
    page->resize(1100, 600);
    page->show();

    // 虚拟文件夹树：按归档路径组成；地图自身的数据文件不列出。
    const QStringList folders = module.FolderPaths();
    for (const char* folder : {"", "Units", "war3mapImported", "ReplaceableTextures", "ReplaceableTextures\\CommandButtons"}) {
        QVERIFY2(folders.contains(QString::fromLatin1(folder)), qPrintable(folders.join('|')));
    }
    QCOMPARE(module.AssetCount(), 4);
    // 根目录：只有文件夹（在前）。
    QVERIFY(module.ListedRows().front().startsWith(QStringLiteral("ReplaceableTextures|文件夹")));

    // 缺少 DISBTN 的按钮图标显示感叹号说明；已有暂停图标的不提示。
    module.OpenFolder(QStringLiteral("war3mapImported"));
    QCOMPARE(module.ListedRows().size(), 1);
    QVERIFY2(module.ListedRows().front().contains(QStringLiteral("缺少暂停图标")), qPrintable(module.ListedRows().front()));
    module.OpenFolder(QStringLiteral("ReplaceableTextures\\CommandButtons"));
    QVERIFY(!module.ListedRows().join('\n').contains(QStringLiteral("缺少暂停图标")));

    // 移动到标准文件夹（与拖到文件夹相同的操作）；撤销 / 重做。
    QUndoStack* undo = module.UndoStack();
    QVERIFY(module.MoveAssets({QStringLiteral("war3mapImported\\BTNHero.blp")}, QStringLiteral("ReplaceableTextures\\CommandButtons")).isEmpty());
    QCOMPARE(project.assetEdits_.size(), std::size_t{1});
    QCOMPARE(project.assetEdits_.front().to, QStringLiteral("ReplaceableTextures\\CommandButtons\\BTNHero.blp"));
    QVERIFY(!module.FolderPaths().contains(QStringLiteral("war3mapImported")));
    QVERIFY(module.ListedRows().join('\n').contains(QStringLiteral("已移动")));
    undo->undo();
    QVERIFY(project.assetEdits_.empty());
    QVERIFY(module.FolderPaths().contains(QStringLiteral("war3mapImported")));
    undo->redo();
    QCOMPARE(project.assetEdits_.size(), std::size_t{1});

    // 非法名称被拒绝，不入撤销栈；中文名字可以用。
    const int before = undo->count();
    QVERIFY(!module.RenameAsset(QStringLiteral("Units\\Foo.mdx"), QStringLiteral("Units\\Foo?.mdx")).isEmpty());
    QCOMPARE(undo->count(), before);
    QVERIFY(module.RenameAsset(QStringLiteral("Units\\Foo.mdx"), QStringLiteral("Units\\英雄.mdx")).isEmpty());
    QCOMPARE(project.assetEdits_.back().to, QStringLiteral("Units\\英雄.mdx"));
    undo->undo();
    QCOMPARE(project.assetEdits_.size(), std::size_t{1});

    // 重命名文件夹：其中全部资源一起移动。
    QVERIFY(module.RenameFolder(QStringLiteral("Units"), QStringLiteral("Models")).isEmpty());
    QVERIFY(module.FolderPaths().contains(QStringLiteral("Models")));
    QVERIFY(!module.FolderPaths().contains(QStringLiteral("Units")));

    // 删除（保存时生效）与撤销。
    QVERIFY(module.DeleteAssets({QStringLiteral("Models\\Foo.mdx")}).isEmpty());
    QCOMPARE(module.AssetCount(), 3);
    undo->undo();
    QCOMPARE(module.AssetCount(), 4);

    // 新建的空文件夹在树中出现，导入到当前文件夹。
    module.OpenFolder(QString{});
    module.NewFolder(QStringLiteral("Sounds"));
    QVERIFY(module.FolderPaths().contains(QStringLiteral("Sounds")));
    const QString wave = WriteFile(dir, "hit.wav", "RIFF");
    module.AddFiles({wave}, QStringLiteral("Sounds"));
    QCOMPARE(module.PendingPaths(), QStringList{QStringLiteral("Sounds\\hit.wav")});
    module.OpenFolder(QStringLiteral("Sounds"));
    QVERIFY(module.ListedRows().front().contains(QStringLiteral("待导入")));
    // 待导入文件也可以改名。
    QVERIFY(module.RenameAsset(QStringLiteral("Sounds\\hit.wav"), QStringLiteral("Sounds\\Hit2.wav")).isEmpty());
    QCOMPARE(module.PendingPaths(), QStringList{QStringLiteral("Sounds\\Hit2.wav")});

    const QString deep = QStringLiteral("Textures\\VeryLongDirectoryNameForImportedHudAssets\\CommandButtons\\VariantPreviewResources");
    QVERIFY(module.RenameAsset(QStringLiteral("Sounds\\Hit2.wav"), deep + QStringLiteral("\\Hit2.wav")).isEmpty());
    module.OpenFolder(deep);
    auto* search = page->findChild<QLineEdit*>("assetSearch");
    search->setText(QStringLiteral("Hit2"));
    auto* files = module.FileList();
    files->setCurrentIndex(files->model()->index(0, 0));
    files->setColumnWidth(0, 230);
    const QModelIndex selected = files->currentIndex();
    const int editIndex = undo->index();
    for (const int width : {1100, 480, 640, 1100, 480}) {
        search->setFocus();
        page->resize(width, 600);
        QApplication::processEvents();
        QCOMPARE(page->width(), width);
        QVERIFY(search->hasFocus());
        QCOMPARE(search->text(), QStringLiteral("Hit2"));
        if (width == 480) QVERIFY(page->findChild<QToolButton*>("assetMoreActions")->isVisible() && page->findChild<QPushButton*>("addImportButton")->isVisible());
        QCOMPARE(files->currentIndex(), selected);
        QCOMPARE(files->columnWidth(0), 230);
        QCOMPARE(module.CurrentFolder(), deep);
        QCOMPARE(undo->index(), editIndex);
        const auto shots = qEnvironmentVariable("WAR3_TEST_SCREENSHOT_DIR");
        if (!shots.isEmpty()) QVERIFY(page->grab().save(QDir(shots).filePath(QStringLiteral("assets-%1.png").arg(width))));
    }
    auto* scroll = page->findChild<QScrollArea*>("assetBreadcrumbScroll");
    const auto crumbs = scroll->findChildren<QToolButton*>();
    QVERIFY(scroll->viewport()->rect().intersects(QRect(crumbs.back()->mapTo(scroll->viewport(), QPoint()), crumbs.back()->size())));
    QCOMPARE(crumbs.back()->toolTip(), deep);
    crumbs.front()->setFocus();
    QTest::keyClick(crumbs.front(), Qt::Key_Space);
    QCOMPARE(module.CurrentFolder(), QString{});
    QCOMPARE(undo->index(), editIndex);
}

void AssetsModuleTests::PropertiesDialogValidatesCustomPath() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QtProject::EditorProject project;
    QVERIFY(OpenSyntheticMap(dir, project));
    Modules::AssetsModule module(project);
    module.Widget()->show();
    bool checked = false;
    QTimer::singleShot(100, [&]() {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog != nullptr && dialog->objectName() == QStringLiteral("assetPropertiesDialog"));
        auto* custom = dialog->findChild<QCheckBox*>(QStringLiteral("assetCustomPath"));
        auto* path = dialog->findChild<QLineEdit*>(QStringLiteral("assetPathEdit"));
        auto* ok = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
        // war3mapImported\ 下的文件：默认不是自定义路径，路径不可编辑。
        QVERIFY(!custom->isChecked() && !path->isEnabled());
        QVERIFY(dialog->findChild<QLabel*>(QStringLiteral("assetDisabledIconState"))->text().contains(QStringLiteral("DISBTNHero")));
        custom->setChecked(true);
        path->setText(QStringLiteral("ReplaceableTextures\\CommandButtons\\BTNOk.blp")); // 重名
        QVERIFY(!ok->isEnabled());
        path->setText(QStringLiteral("图标\\BTN?.blp"));
        QVERIFY(!ok->isEnabled());
        path->setText(QStringLiteral("图标\\BTN英雄.blp")); // 中文名和别的名字一样
        QVERIFY(ok->isEnabled());
        path->setText(QStringLiteral("ReplaceableTextures\\CommandButtons\\BTNHero.blp"));
        QVERIFY(ok->isEnabled());
        checked = true;
        ok->click();
    });
    module.EditProperties(QStringLiteral("war3mapImported\\BTNHero.blp"));
    QVERIFY(checked);
    QCOMPARE(project.assetEdits_.size(), std::size_t{1});
    QCOMPARE(project.assetEdits_.front().to, QStringLiteral("ReplaceableTextures\\CommandButtons\\BTNHero.blp"));
}

// 触发器、物体、图里别的文件各写着一处；暂停图标跟着按钮图标用；谁也没用到的写明没有找到。
void AssetsModuleTests::PropertiesListEveryPlaceThatUsesTheFile() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project) && AddUsages(dir, project));
    Modules::AssetsModule module(project); module.Widget()->show();
    const auto icon = LookAtUsages(module, QStringLiteral("war3mapImported\\BTNHero.blp"));
    QCOMPARE(icon.size(), 4);
    QCOMPARE(icon[0], QStringLiteral("用到它的地方（3）"));
    QVERIFY2(icon[1].startsWith(QStringLiteral("触发器 Setup|动作 · 显示图标")), qPrintable(icon[1]));
    QCOMPARE(icon[2], QStringLiteral("单位 h000|字段 uico"));
    QCOMPARE(icon[3], QStringLiteral("文件 Units\\Foo.mdx|写了 2 次"));

    QCOMPARE(LookAtUsages(module, QStringLiteral("Units\\Foo.mdx")),
        (QStringList{QStringLiteral("用到它的地方（0）"), QStringLiteral("没有找到用到它的地方|")}));
    // 直接放进导入列表：这里的触发器是拼出来的，取不了整图的修订，正式的导入会被拒绝。
    const auto bringIn = [&](const QString& path, const QByteArray& bytes) {
        QtProject::PendingImport entry;
        entry.diskPath = WriteFile(dir, path.section(QLatin1Char('\\'), -1), bytes);
        entry.archivePath = path;
        entry.size = bytes.size();
        project.pendingImports_.push_back(std::move(entry));
    };
    // .ai 文件不看：没有找到时写明，找到了就不提。
    bringIn(QStringLiteral("scripts\\boot.ai"), "x");
    QCOMPARE(LookAtUsages(module, QStringLiteral("Units\\Foo.mdx"), [](QDialog&, QTreeWidget& list) {
        QCOMPARE(list.topLevelItem(0)->toolTip(0), QStringLiteral("scripts\\boot.ai"));
    }), (QStringList{QStringLiteral("用到它的地方（0）"), QStringLiteral("没有找到用到它的地方；有 1 个文件没有查|")}));
    QCOMPARE(LookAtUsages(module, QStringLiteral("war3mapImported\\BTNHero.blp")), icon);
    // 装饰物写着 Rock.mdl，有两种变化，读的是 Rock0.mdx 和 Rock1.mdx。
    constexpr std::string_view rocks = "[D000]\n_parent=\"ARrk\"\nfile=\"Doodads\\\\Rock.mdl\"\nnumVar=2\n";
    auto doodads = ObjectData::LniObjectCodec(ObjectData::ObjectType::Doodad).Parse(std::as_bytes(std::span(rocks.data(), rocks.size())));
    project.objectDocuments_[static_cast<int>(ObjectData::ObjectType::Doodad)].reset(dynamic_cast<ObjectData::LniObjectDocument*>(doodads.document.release()));
    bringIn(QStringLiteral("Doodads\\Rock1.mdx"), "MDLX");
    QCOMPARE(LookAtUsages(module, QStringLiteral("Doodads\\Rock1.mdx")), (QStringList{QStringLiteral("用到它的地方（1）"), QStringLiteral("装饰物 D000|字段 file")}));
    // 用到按钮图标的地方，也就是用到它的暂停图标的地方。
    project.objectDocuments_[0].reset();
    project.triggerDocument_->argumentNodes[0].value.text = "ReplaceableTextures\\CommandButtons\\BTNOk.blp";
    const auto disabled = LookAtUsages(module, QStringLiteral("ReplaceableTextures\\CommandButtonsDisabled\\DISBTNOk.blp"));
    QCOMPARE(disabled.size(), 3);
    QCOMPARE(disabled[0], QStringLiteral("用到它的地方（1）"));
    QCOMPARE(disabled[1], QStringLiteral("跟着 BTNOk.blp 用（1）|"));
    QVERIFY2(disabled[2].startsWith(QStringLiteral("> 触发器 Setup|动作 · 显示图标")), qPrintable(disabled[2]));
    // 按钮图标只写在图里的文件里，暂停图标也算有人用。
    bringIn(QStringLiteral("skin.txt"), "Art=ReplaceableTextures\\CommandButtons\\BTNOk.blp");
    project.triggerDocument_->argumentNodes[0].value.text.clear();
    const auto written = LookAtUsages(module, QStringLiteral("ReplaceableTextures\\CommandButtonsDisabled\\DISBTNOk.blp"));
    QCOMPARE(written.size(), 3);
    QCOMPARE(written[0], disabled[0]); QCOMPARE(written[1], disabled[1]);
    QVERIFY2(written[2].startsWith(QStringLiteral("> 文件 skin.txt|")), qPrintable(written[2]));
}

// 双击一处就去那里。路径改了还没确定：能用的一起改掉，不能用的先留在窗口里。
void AssetsModuleTests::UsagesOpenTheirPlace() {
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QtProject::EditorProject project; QVERIFY(OpenSyntheticMap(dir, project) && AddUsages(dir, project));
    SelectionHost host; Modules::AssetsModule module(project); module.AttachHost(&host); module.Widget()->show();
    const auto path = QStringLiteral("war3mapImported\\BTNHero.blp");
    const auto open = [](QTreeWidget& list, int row) { emit list.itemActivated(list.topLevelItem(row), 0); };
    const auto rename = [](QDialog& dialog, const QString& to) {
        dialog.findChild<QCheckBox*>(QStringLiteral("assetCustomPath"))->setChecked(true);
        dialog.findChild<QLineEdit*>(QStringLiteral("assetPathEdit"))->setText(to);
    };
    QVERIFY(!LookAtUsages(module, path, [&](QDialog&, QTreeWidget& list) { open(list, 2); }).isEmpty());
    QCOMPARE(host.targets.size(), std::size_t{1});
    QCOMPARE(host.targets[0].module, QStringLiteral("assets")); QCOMPARE(host.targets[0].id, QStringLiteral("Units\\Foo.mdx"));
    QVERIFY(!LookAtUsages(module, path, [&](QDialog&, QTreeWidget& list) { open(list, 0); }).isEmpty());
    QCOMPARE(host.targets.size(), std::size_t{2});
    QCOMPARE(host.targets[1].kind, QStringLiteral("eca")); QCOMPARE(host.targets[1].id, QStringLiteral("200"));
    QVERIFY(project.assetEdits_.empty());

    // 手工搭的触发器没有原文可以登记修订，改路径时不带它。
    project.triggerDocument_.reset(); project.ResetEditTracking();
    QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
    bool stayed = false;
    QVERIFY(!LookAtUsages(module, path, [&](QDialog& dialog, QTreeWidget& list) {
        rename(dialog, QStringLiteral("..\\BTNHero.blp"));
        open(list, 0);
        stayed = dialog.isVisible();
    }).isEmpty());
    QVERIFY(stayed); QCOMPARE(host.targets.size(), std::size_t{2}); QVERIFY(project.assetEdits_.empty());
    QVERIFY(!LookAtUsages(module, path, [&](QDialog& dialog, QTreeWidget& list) {
        rename(dialog, QStringLiteral("Icons\\BTNHero.blp"));
        open(list, 0);
    }).isEmpty());
    QCOMPARE(host.targets.size(), std::size_t{3}); QCOMPARE(host.targets[2].id, QStringLiteral("unit:h000"));
    QVERIFY2(project.assetEdits_.size() == 1, qPrintable(host.status));
    QCOMPARE(project.assetEdits_.front().to, QStringLiteral("Icons\\BTNHero.blp"));
}

void AssetsModuleTests::MovesInShellKeepingWidget() {
    QTemporaryDir dir;
    const QString a = WriteFile(dir, "a.wav", "a");
    QtProject::EditorProject project;
    Shell::ModuleRegistry registry;
    auto owned = std::make_unique<Modules::AssetsModule>(project);
    auto* module = owned.get();
    QVERIFY(registry.Register(std::move(owned)));
    QPointer<QWidget> widget;
    {
        Shell::ShellWindow shell(registry, nullptr);
        shell.show();
        shell.ActivateModule("assets");
        widget = module->Widget();
        module->AddFiles({a});
        module->OpenFolder(QStringLiteral("Sounds"));
        shell.PlaceModule("assets", Shell::Placement::Float(40, 40));
        shell.PlaceModule("assets", Shell::Placement::Side());
        shell.PlaceModule("assets", Shell::Placement::Main());
        QCOMPARE(module->Widget(), widget.data());
        QCOMPARE(module->CurrentFolder(), QStringLiteral("Sounds"));
        const QJsonObject state = module->SaveViewState();
        QCOMPARE(state.value("folder").toString(), QStringLiteral("Sounds"));
    }
    QVERIFY(widget);
    QCOMPARE(widget->parentWidget(), nullptr);
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication application(argc, argv);
    UiKit::ApplyApplicationFont(UiKit::LoadFonts(UiKit::DefaultFontDirectory()));
    UiKit::ThemeManager theme;
    theme.ApplyTheme(QStringLiteral("graphite"));
    AssetsModuleTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "AssetsModuleTests.moc"
