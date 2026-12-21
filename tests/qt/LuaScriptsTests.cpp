#include "TriggerLuaScripts.h"
#include "TriggerModule.h"
#include "AssetsModule.h"
#include "AssetOwnedPayload.h"
#include "ProjectLuaFolder.h"
#include "ProjectLuaModules.h"
#include "EditorProject.h"
#include "MapSaveJob.h"
#include "Theme/ThemeManager.h"
#include "Widgets/CodeView.h"
#include "Widgets/CodeAssistPopup.h"
#include "Widgets/CodeProblemsView.h"
#include "Widgets/ProblemList.h"
#include "Widgets/ResponsiveToolBar.h"
#include "Modules/ModuleHost.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/Workspace.h"
#include "War3MapCore/Lua/LuaSyntax.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/HLua/ProjectConfiguration.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "../../src/QtCommon/LuaReloadButtonState.h"

#include <QApplication>
#include "Fonts/FontLoader.h"
#include <QCryptographicHash>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTextBlock>
#include <QTreeWidget>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QTreeView>
#include <QPushButton>
#include <QPixmap>
#include <QTabWidget>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QMessageBox>
#include <QTextCharFormat>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QUndoStack>
#include <QSettings>
#include <QToolBar>
#include <QAction>

#include <algorithm>

using namespace War3Map;
namespace {
std::vector<std::byte> Bytes(std::string_view text) {
    const auto* start = reinterpret_cast<const std::byte*>(text.data()); return {start, start + text.size()};
}
std::shared_ptr<const std::vector<std::byte>> Payload(std::string_view text) { return std::make_shared<const std::vector<std::byte>>(Bytes(text)); }
bool OpenMap(const QTemporaryDir& dir, QtProject::EditorProject& project) {
    const auto path = std::filesystem::path(dir.filePath("lua-assets.w3x").toStdWString());
    const std::vector<Mpq::MpqBuildFile> files{
        {"war3map.w3i", Bytes("synthetic"), false},
        {"Scripts\\Existing.lua", Bytes("local count = 1\r\nreturn count\r\n"), false},
        {"Scripts\\Legacy.lua", {std::byte{'-'}, std::byte{'-'}, std::byte{' '}, std::byte{0xD6}, std::byte{0xD0}, std::byte{'\n'}}, false},
        {"Scripts\\BomCrLf.lua", Bytes("\xEF\xBB\xBF" "local count = 1\r\nreturn count\r\n"), false},
        {"Scripts\\Unicode.lua", Bytes("local text = \"\xC2\xA0\xE2\x80\xA8\xE2\x80\xA9\"\r\nreturn text\r\n"), false},
    };
    if (!Mpq::WriteMpqArchive(path, files).Succeeded()) return false;
    auto archive = MapArchiveSession::Open(path); if (!archive.Succeeded()) return false;
    project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
    project.sourceArchivePath_ = path; project.projectRoot_ = dir.path().toStdWString(); project.ResetEditTracking();
    return true;
}
std::string OwnedSourceText(const QtProject::OwnedAssetSource& source) { return {reinterpret_cast<const char*>(source.bytes->data()), source.bytes->size()}; }
bool HasDiagnostic(const QtProject::EditorProject& project, const QString& code) {
    for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row)
        if (project.diagnosticsModel_->index(row, 2).data().toString() == code) return true;
    return false;
}
class LuaHost final : public Shell::ModuleHost {
public:
    Shell::NavigationTarget lastTarget;
    int undoChanges = 0;
    void Navigate(const Shell::NavigationTarget& target) override { lastTarget = target; }
    void ActivateModule(const Shell::ModuleId&) override {}
    void ShowStatusMessage(const QString&, int) override {}
    void UndoStackChanged(const Shell::ModuleId&) override { ++undoChanges; }
};
}

class LuaScriptsTests final : public QObject {
    Q_OBJECT
private slots:
    void ReloadButtonShowsRebuildStateEvenWhenAlreadyPending() {
        QToolButton button;button.setText(QStringLiteral("热重载 Lua"));
        QPixmap icon(16,16);icon.fill(Qt::white);button.setIcon(QIcon(icon));
        QtCommon::ApplyLuaReloadButtonState(button,QStringLiteral("热重载 Lua"),true,false);
        button.setToolButtonStyle(Qt::ToolButtonIconOnly);
        const auto compactWidth=button.sizeHint().width();
        QtCommon::ApplyLuaReloadButtonState(button,QStringLiteral("热重载 Lua（需重新构建）"),true,true);
        QCOMPARE(button.toolButtonStyle(),Qt::ToolButtonTextBesideIcon);
        QCOMPARE(button.text(),QStringLiteral("需重新构建"));
        QVERIFY(button.sizeHint().width()>compactWidth);
        QVERIFY(button.property("hluaRebuildRequired").toBool());
        QtCommon::ApplyLuaReloadButtonState(button,QStringLiteral("热重载 Lua"),false,false);
        QCOMPARE(button.toolButtonStyle(),Qt::ToolButtonTextBesideIcon);
        QCOMPARE(button.text(),QStringLiteral("热重载 Lua"));
        QVERIFY(!button.property("luaReloadPending").toBool() && !button.property("hluaRebuildRequired").toBool());
    }
    void RebuildLabelSurvivesCompactHeaderLayout() {
        UiKit::ResponsiveToolBar bar;bar.resize(180,42);
        QPixmap pixels(16,16);pixels.fill(Qt::white);
        QAction reload(QIcon(pixels),QStringLiteral("热重载 Lua"),&bar);
        QAction other(QIcon(pixels),QString(80,QChar('x')),&bar);
        auto* button=bar.AddAction(&reload,100);
        bar.AddAction(&other);
        QtCommon::ApplyLuaReloadButtonState(*button,reload.text(),true,true);
        bar.show();QCoreApplication::processEvents();
        bar.Refresh();
        QCOMPARE(button->toolButtonStyle(),Qt::ToolButtonTextBesideIcon);
        QCOMPARE(button->text(),QStringLiteral("需重新构建"));
        QVERIFY(!button->isHidden());
        QtCommon::ApplyLuaReloadButtonState(*button,reload.text(),false,false);bar.Refresh();
        QCOMPARE(button->toolButtonStyle(),Qt::ToolButtonIconOnly);
        QVERIFY(!button->property("toolbarKeepText").toBool());
    }
    void HLuaRecognitionKeepsUnavailableActionsDisabled() {
        QTemporaryDir directory;QVERIFY(directory.isValid());
        QtProject::EditorProject project;
        const auto map=std::filesystem::path(directory.filePath("hlua-original.w3x").toStdWString());
        const std::vector<Mpq::MpqBuildFile> files{{"war3map.w3i",Bytes("synthetic"),false}};
        QVERIFY(Mpq::WriteMpqArchive(map,files).Succeeded());
        auto archive=MapArchiveSession::Open(map);QVERIFY(archive.Succeeded());
        project.archiveSession_=std::make_unique<MapArchiveSession>(std::move(*archive.value));
        project.sourceArchivePath_=map;project.projectRoot_=directory.path().toStdWString();project.ResetEditTracking();
        const auto root=directory.filePath("project");QVERIFY(QDir().mkpath(root+"/hslk"));
        QFile file(root+"/main.lua");QVERIFY(file.open(QIODevice::WriteOnly));QCOMPARE(file.write("function main() end\n"),20);file.close();
        auto& folder=project.LuaFolderSource();const auto review=folder.Review(std::filesystem::path(root.toStdWString()));
        QVERIFY(review.Succeeded());QVERIFY(!folder.Associate(*review.value,Services::LuaFolderChoice::Map).Succeeded());
        QVERIFY(QFileInfo::exists(root+"/main.lua"));
        QVERIFY(folder.Associate(*review.value,Services::LuaFolderChoice::Folder).Succeeded());
        QVERIFY(QtProject::ValidateHLuaHostEdits(project).Succeeded());
        project.triggerDirty_=true;QVERIFY(!QtProject::ValidateHLuaHostEdits(project).Succeeded());project.triggerDirty_=false;
        project.objectDirty_[0]=true;QVERIFY(!QtProject::ValidateHLuaHostEdits(project).Succeeded());project.objectDirty_[0]=false;
        project.pendingImports_.push_back({"other.dat",{},1,Payload("x"),false});
        QVERIFY(!QtProject::ValidateHLuaHostEdits(project).Succeeded());project.pendingImports_.pop_back();
        QSettings settings;const bool present=settings.contains("hlua/frameworkRoot");const auto old=settings.value("hlua/frameworkRoot");
        settings.remove("hlua/frameworkRoot");
        Modules::TriggerLuaScripts scripts(project);scripts.RefreshHLuaToolbar();
        const auto state=QtProject::HLuaFolderSourceInfo(project);
        QVERIFY(state.value("recognized").toBool());QVERIFY(!state.value("available").toBool());
        QCOMPARE(state.value("code").toString(),"HLUA_FRAMEWORK_UNSET");
        auto* toolbar=scripts.findChild<QToolBar*>("hluaProjectToolbar");QVERIFY(toolbar);QVERIFY(!toolbar->isHidden());
        QSignalSpy actions(&scripts,&Modules::TriggerLuaScripts::HLuaActionRequested);
        for(auto* action:toolbar->actions()) {
            if(action->data()=="framework"){QVERIFY(action->isEnabled());action->trigger();}
            else {QVERIFY(!action->isEnabled());QVERIFY(!action->toolTip().isEmpty());}
        }
        QCOMPARE(actions.size(),1);QCOMPARE(actions.front().front().toString(),"framework");
        if(present)settings.setValue("hlua/frameworkRoot",old);else settings.remove("hlua/frameworkRoot");
        const auto output=std::filesystem::path(directory.filePath("built.w3x").toStdWString());
        const auto marker=HLua::EncodeProjectBuildState({folder.Snapshot()->sha256,std::string(64,'b'),""});QVERIFY(marker.Succeeded());
        const auto link=Services::EncodeLuaFolderLink(std::filesystem::path(root.toStdWString()),output);QVERIFY(link.Succeeded());
        const std::vector<Mpq::MpqBuildFile> built{{"war3map.w3i",Bytes("synthetic"),false},
            {std::string(HLua::kBuildStateMember),*marker.value,false},{std::string(Services::kLuaFolderMember),*link.value,false},
            {"main.lua",Bytes("function main() end\n"),false},{"lib/original-fixture.lua",Bytes("return {}"),false}};
        QVERIFY(Mpq::WriteMpqArchive(output,built).Succeeded());
        auto saved=MapArchiveSession::Open(output);QVERIFY(saved.Succeeded());
        project.pendingImports_.clear();project.assetEdits_.clear();project.AssetUndoStack()->clear();
        project.archiveSession_=std::make_unique<MapArchiveSession>(std::move(*saved.value));project.sourceArchivePath_=output;
        folder.Refresh();QVERIFY(folder.Active());QVERIFY(!folder.HasMapChanges());
        QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Append));file.write("-- author edit\n");file.close();
        folder.Refresh();QVERIFY(folder.HasMapChanges());
    }
    void initTestCase() { UiKit::ThemeManager theme; theme.ApplyTheme("graphite"); }
    void ExternalFolderTransactionWatcherAndDraftConflict() {
        QTemporaryDir directory; QVERIFY(directory.isValid());
        QtProject::EditorProject project;
        const auto path = std::filesystem::path(directory.filePath("linked.w3x").toStdWString());
        const std::vector<Mpq::MpqBuildFile> files{{"war3map.w3i", Bytes("synthetic"), false},
            {"lessons\\reload.lua", Bytes("return 1\r\n"), false}};
        QVERIFY(Mpq::WriteMpqArchive(path, files).Succeeded());
        auto archive = MapArchiveSession::Open(path); QVERIFY(archive.Succeeded());
        project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
        project.sourceArchivePath_ = path; project.projectRoot_ = directory.path().toStdWString(); project.ResetEditTracking();
        const auto folder = directory.filePath("scripts"); QVERIFY(QDir().mkdir(folder));
        const auto root = std::filesystem::path(folder.toStdWString());
        auto& source = project.LuaFolderSource();
        const auto review = source.Review(root); QVERIFY(review.Succeeded()); QVERIFY(review.value->emptyDirectory);
        QVERIFY(source.Associate(*review.value, Services::LuaFolderChoice::Map).Succeeded());
        QVERIFY(source.Active()); QCOMPARE(project.AssetUndoStack()->count(), 1);
        QVERIFY(!source.HasMapChanges());
        const auto file = folder + "/lessons/reload.lua";
        QVERIFY(QFileInfo::exists(file));
        Modules::TriggerLuaScripts scripts(project); scripts.show(); QVERIFY(scripts.SelectScript("lessons\\reload.lua"));
        auto put = [&](const QByteArray& body) { QFile out(file); if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false; return out.write(body) == body.size(); };
        QVERIFY(put("return 2\r\n"));
        QTRY_VERIFY_WITH_TIMEOUT(scripts.Editor()->toPlainText().contains("return 2"), 5000);
        QVERIFY(source.HasMapChanges());
        scripts.Editor()->setPlainText("return 3\n"); QVERIFY(scripts.HasPendingDraft());
        QVERIFY(put("return 4\r\n"));
        source.Refresh(); QVERIFY(scripts.Editor()->toPlainText().contains("return 3"));
        // 取消冲突保留草稿及磁盘；随后显式保留草稿才写盘。
        QTimer::singleShot(0, [] { for (auto* widget : QApplication::topLevelWidgets()) if (auto* box = qobject_cast<QMessageBox*>(widget)) box->reject(); });
        QVERIFY(!scripts.CommitPendingDraft()); QVERIFY(scripts.HasPendingDraft());
        QTimer::singleShot(0, [] { for (auto* widget : QApplication::topLevelWidgets()) if (auto* box = qobject_cast<QMessageBox*>(widget))
            for (auto* button : box->buttons()) if (button->text().contains(QStringLiteral("保留编辑器"))) button->click(); });
        QVERIFY(scripts.CommitPendingDraft()); QVERIFY(!scripts.HasPendingDraft());
        QFile output(file); QVERIFY(output.open(QIODevice::ReadOnly)); QCOMPARE(output.readAll(), QByteArray("return 3\r\n")); output.close();
        QCOMPARE(project.AssetUndoStack()->count(), 1);
        scripts.Editor()->setPlainText("return 6\n"); QVERIFY(put("return 7\r\n")); source.Refresh();
        QTimer::singleShot(0, [] { for (auto* widget : QApplication::topLevelWidgets()) if (auto* box = qobject_cast<QMessageBox*>(widget))
            for (auto* button : box->buttons()) if (button->text().contains(QStringLiteral("使用外部"))) button->click(); });
        QVERIFY(scripts.CommitPendingDraft()); QVERIFY(!scripts.HasPendingDraft());
        QVERIFY(scripts.Editor()->toPlainText().contains("return 7")); QCOMPARE(project.AssetUndoStack()->count(), 1);
        QVERIFY(source.Unlink().Succeeded()); QVERIFY(!source.Linked()); QCOMPARE(project.AssetUndoStack()->count(), 2);
        project.AssetUndoStack()->undo(); QVERIFY(source.Active());
        project.AssetUndoStack()->undo(); QVERIFY(!source.Linked());
        project.AssetUndoStack()->redo(); QVERIFY(source.Active());
        // Windows目录通知句柄可能阻止直接改名。先解除监视，再恢复同一关联，模拟重开时缺路径。
        QVERIFY(source.Unlink().Succeeded());
        QVERIFY(QDir().rename(folder, folder + "-hidden"));
        project.AssetUndoStack()->undo(); source.Refresh(); QVERIFY(source.Missing());
        source.Refresh();
        project.AddDiagnostics({{DiagnosticSeverity::Warning, "LuaFolder", "LUA_FOLDER_MISSING", "保存时使用地图内Lua。"}});
        int missingWarnings = 0;
        for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row)
            if (project.diagnosticsModel_->index(row, 2).data().toString() == QStringLiteral("LUA_FOLDER_MISSING")) ++missingWarnings;
        QCOMPARE(missingWarnings, 1);
        const auto fallback = QtProject::ReadLuaScript(project, "lessons\\reload.lua"); QVERIFY(fallback.Succeeded());
        QVERIFY(fallback.value->text.contains("return 1"));
        QVERIFY(QDir().rename(folder + "-hidden", folder)); source.Refresh(); QVERIFY(source.Active());
        const auto restored = QtProject::ReadLuaScript(project, "lessons\\reload.lua"); QVERIFY(restored.Succeeded());
        QVERIFY(restored.value->text.contains("return 7"));
        QVERIFY(!scripts.StatusText().contains(QStringLiteral("不存在")));
        // 关联文件夹里的脚本在界面上删除：文件离开文件夹，不进地图撤销栈。
        const auto extra = folder + "/extra.lua";
        { QFile out(extra); QVERIFY(out.open(QIODevice::WriteOnly)); QVERIFY(out.write("return 8\n") > 0); }
        source.Refresh();
        const auto undoBeforeDelete = project.AssetUndoStack()->count();
        QVERIFY2(scripts.DeleteScript("extra.lua"), qPrintable(scripts.StatusText()));
        QVERIFY(!QFileInfo::exists(extra)); QVERIFY(QFileInfo::exists(file));
        QCOMPARE(project.AssetUndoStack()->count(), undoBeforeDelete);
        QVERIFY(put(QByteArray("return '\xff'", 10))); source.Refresh(); QVERIFY(!source.Active());
        const auto assets = project.CaptureAssets();
        QVERIFY(!scripts.CreateScript("unavailable.lua", "return 9\n")); QVERIFY(project.CaptureAssets() == assets);
        QVERIFY(put("return 5\n")); QTRY_VERIFY_WITH_TIMEOUT(source.Active(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(scripts.Editor()->toPlainText().contains("return 5"), 5000);
    }
    void OriginalLuaDiagnosticVisualAndProblemNavigation() {
        const auto directory = qEnvironmentVariable("WAR3_CODE_ERRORS_CAPTURE_DIR");
        if (directory.isEmpty()) QSKIP("Opt-in original Qt diagnostic capture; compile-only, no game execution.");
        QCOMPARE(QApplication::platformName(), QStringLiteral("offscreen"));
        bool dprValid = false;
        const auto expectedDpr = qEnvironmentVariable("WAR3_CODE_ERRORS_EXPECTED_DPR").toInt(&dprValid);
        QVERIFY(dprValid && (expectedDpr == 1 || expectedDpr == 2));
        const QFileInfo output(directory);
        QVERIFY(output.isAbsolute()); QVERIFY(!output.exists());
        QVERIFY(QFileInfo(output.absolutePath()).isDir());
        const auto fonts = UiKit::LoadFonts(UiKit::DefaultFontDirectory());
        QVERIFY(fonts.bundledUi); QVERIFY(fonts.bundledCode); QVERIFY(fonts.failedFiles.isEmpty());
        UiKit::ApplyApplicationFont(fonts);

        QTemporaryDir source; QVERIFY(source.isValid());
        QtProject::EditorProject project; QVERIFY(OpenMap(source, project));
        const auto sourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(sourceSha.Succeeded());
        const auto assetBefore = project.CaptureAssets();
        const auto original = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(original.Succeeded());
        Modules::TriggerLuaScripts scripts(project); scripts.resize(1280, 780); scripts.show();
        QVERIFY(scripts.SelectScript("Scripts\\Existing.lua"));
        auto* editor = scripts.Editor(); QVERIFY(editor); QVERIFY(!editor->isReadOnly());
        const QFontInfo codeFont(editor->font());
        const QFontMetricsF codeMetrics(editor->font());
        QVERIFY(codeFont.fixedPitch());
        QVERIFY(fonts.codeFamilies.contains(codeFont.family()));
        QVERIFY(qAbs(codeMetrics.horizontalAdvance(QStringLiteral("iiiiiiii"))
            - codeMetrics.horizontalAdvance(QStringLiteral("WWWWWWWW"))) < 0.1);
        QVERIFY2(qAbs(editor->tabStopDistance() - codeMetrics.horizontalAdvance(QLatin1Char(' ')) * 4) < 0.1,
            qPrintable(QStringLiteral("actual=%1 expected=%2 resolved=%3").arg(editor->tabStopDistance())
                .arg(codeMetrics.horizontalAdvance(QLatin1Char(' ')) * 4).arg(codeFont.family())));
        const QString fixture = QStringLiteral(
            "-- 原创检查夹具：仅编译检查，不执行代码\n"
            "local function calculate(value)\n"
            "    local total = value + 1\n"
            ") -- 原创：此行故意含语法错误（不执行）\n"
            "    return total\n"
            "end\n"
            "\n"
            "return calculate(3)\n");
        editor->SetText(fixture); editor->RequestCheck();
        QTRY_VERIFY_WITH_TIMEOUT(!editor->IsLoading() && !editor->IsChecking() && editor->CheckResult().completed, 8000);
        const auto& checked = editor->CheckResult();
        QVERIFY(checked.syntaxChecked); QVERIFY(!checked.semanticChecked); QVERIFY(!checked.cancelled);
        QCOMPARE(checked.generation, editor->Generation());
        QCOMPARE(editor->toPlainText(), fixture); QVERIFY(scripts.HasPendingDraft());
        QCOMPARE(project.AssetUndoStack()->count(), 0);
        auto* problems = scripts.findChild<UiKit::CodeProblemsView*>("luaCodeProblems"); QVERIFY(problems);
        auto* issues = problems->findChild<QTreeView*>("problemListView"); QVERIFY(issues);
        auto* gutter = editor->findChild<QWidget*>("codeGutter"); QVERIFY(gutter);
        QVERIFY(editor->GutterWidth() > 30); QVERIFY(gutter->isVisible());
        QVERIFY(problems->IssueCount() > 0); QVERIFY(problems->StatusText().contains(QStringLiteral("错误")));

        const auto error = std::find_if(checked.diagnostics.cbegin(), checked.diagnostics.cend(), [editor](const auto& item) {
            return item.severity == UiKit::CodeSeverity::Error && item.source == editor->SourceName() && item.line == 4;
        });
        QVERIFY(error != checked.diagnostics.cend());
        // 错误列表行：第 0 列带来源、行、列（UserRole+2/+3/+4）。
        QModelIndex row;
        for (int index = 0; index < issues->model()->rowCount(); ++index) {
            const auto item = issues->model()->index(index, 0);
            if (item.data(Qt::UserRole + 2).toString() == error->source
                && item.data(Qt::UserRole + 3).toInt() == error->line
                && item.data(Qt::UserRole + 4).toInt() == error->column) { row = item; break; }
        }
        QVERIFY(row.isValid());
        const auto markers = editor->extraSelections();
        QVERIFY(std::any_of(markers.cbegin(), markers.cend(), [](const auto& marker) {
            return marker.cursor.blockNumber() == 3 && marker.cursor.hasSelection()
                && marker.format.underlineStyle() == QTextCharFormat::WaveUnderline
                && marker.format.underlineColor().red() > marker.format.underlineColor().green();
        }));
        editor->GoToLine(1); issues->setCurrentIndex(row); issues->scrollTo(row);
        QCoreApplication::processEvents();
        QVERIFY(issues->isVisible()); QVERIFY(!issues->visualRect(row).isEmpty());
        const auto rowPoint = issues->visualRect(row).center();
        QTest::mouseClick(issues->viewport(), Qt::LeftButton, Qt::NoModifier, rowPoint);
        QSignalSpy navigated(problems, &UiKit::CodeProblemsView::LocationRequested);
        QTest::mouseDClick(issues->viewport(), Qt::LeftButton, Qt::NoModifier, rowPoint);
        QTest::mouseRelease(issues->viewport(), Qt::LeftButton, Qt::NoModifier, rowPoint);
        QTRY_COMPARE_WITH_TIMEOUT(navigated.count(), 1, 2000);
        QCOMPARE(navigated.front().at(0).toString(), error->source);
        QCOMPARE(navigated.front().at(1).toInt(), 4);
        QCOMPARE(editor->textCursor().blockNumber(), 3);
        QCoreApplication::processEvents();
        QVERIFY(editor->height() > 350); QVERIFY(problems->height() > 60);
        QVERIFY(qAbs(scripts.devicePixelRatioF() - expectedDpr) < 0.01);
        const auto screenshot = scripts.grab();
        QVERIFY(!screenshot.isNull()); QVERIFY(qAbs(screenshot.devicePixelRatio() - expectedDpr) < 0.01);
        QCOMPARE(screenshot.size(), QSize(scripts.width() * expectedDpr, scripts.height() * expectedDpr));
        QVERIFY(project.CaptureAssets() == assetBefore);
        const auto afterSourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(afterSourceSha.Succeeded());
        QCOMPARE(*afterSourceSha.value, *sourceSha.value);
        const auto afterMember = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(afterMember.Succeeded());
        QCOMPARE(*afterMember.value->bytes, *original.value->bytes);

        QVERIFY(QDir().mkdir(directory));
        const auto name = QStringLiteral("c2-lua-errors-dpr%1.png").arg(expectedDpr);
        QFile image(QDir(directory).filePath(name)); QVERIFY(image.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QVERIFY(screenshot.save(&image, "PNG")); image.close();
        QJsonArray diagnostics;
        for (const auto& issue : checked.diagnostics) diagnostics.append(QJsonObject{
            {"source", issue.source}, {"code", issue.code}, {"message", issue.message},
            {"line", issue.line}, {"utf16_column", issue.column}, {"length", issue.length},
            {"error", issue.severity == UiKit::CodeSeverity::Error}});
        const QJsonObject receipt{
            {"evidence", "production Qt widget + actual Lua 5.3 compile-only diagnostic; not game/semantic proof"},
            {"qt_version", QString::fromLatin1(qVersion())}, {"platform", QApplication::platformName()},
            {"bundled_ui_font", fonts.bundledUi}, {"bundled_code_font", fonts.bundledCode},
            {"loaded_font_files", QJsonArray::fromStringList(fonts.loadedFiles)},
            {"ui_font_families", QJsonArray::fromStringList(fonts.uiFamilies)},
            {"code_font_families", QJsonArray::fromStringList(fonts.codeFamilies)},
            {"editor_font_requested_families", QJsonArray::fromStringList(editor->font().families())},
            {"editor_font_resolved_family", codeFont.family()}, {"editor_font_fixed_pitch", codeFont.fixedPitch()},
            {"editor_font_pixel_size", codeFont.pixelSize()}, {"tab_stop_spaces", 4},
            {"dpr", expectedDpr}, {"logical_width", scripts.width()}, {"logical_height", scripts.height()},
            {"pixel_width", screenshot.width()}, {"pixel_height", screenshot.height()},
            {"fixture_utf8_sha256", QString::fromLatin1(QCryptographicHash::hash(fixture.toUtf8(), QCryptographicHash::Sha256).toHex())},
            {"source_archive_sha256_before", QString::fromStdString(*sourceSha.value)},
            {"source_archive_sha256_after", QString::fromStdString(*afterSourceSha.value)},
            {"source_member_bytes_unchanged", true}, {"asset_state_unchanged", true}, {"asset_undo_count", 0},
            {"syntax_checked", checked.syntaxChecked}, {"semantic_checked", checked.semanticChecked},
            {"diagnostics", diagnostics}, {"problem_navigation_signals", static_cast<int>(navigated.count())},
            {"lua_location_precision", "line-only; marker begins at first character, not a compiler token column"},
            {"navigated_line", editor->textCursor().blockNumber() + 1}, {"screenshot", name}};
        QFile metadata(QDir(directory).filePath("capture.json")); QVERIFY(metadata.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        const auto encoded = QJsonDocument(receipt).toJson(QJsonDocument::Indented);
        QCOMPARE(metadata.write(encoded), static_cast<qint64>(encoded.size())); metadata.close();
        scripts.DiscardPendingDraft(); QVERIFY(!scripts.HasPendingDraft());
        QCOMPARE(project.AssetUndoStack()->count(), 0); QVERIFY(project.CaptureAssets() == assetBefore);
    }

    void OwnedCreationUsesSameResourceQueueAndKeepsMapSaveClosed() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::AssetsModule assets(project); assets.Widget();
        Modules::TriggerLuaScripts scripts(project); scripts.resize(1120, 700); scripts.show();
        const auto sourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(sourceSha.Succeeded());
        const auto files = QDir(dir.path()).entryList(QDir::Files);
        QVERIFY(scripts.CreateScript("Lua\\demo.lua", "local value = 3\nreturn value\n"));
        QVERIFY(scripts.ScriptPaths().contains("Lua\\demo.lua")); QCOMPARE(scripts.SelectedPath(), QStringLiteral("Lua\\demo.lua"));
        QCOMPARE(project.pendingImports_.size(), std::size_t{1});
        const auto& pending = project.pendingImports_.front(); QVERIFY(pending.ownedPayload); QVERIFY(pending.diskPath.isEmpty()); QVERIFY(pending.runtimeLuaDraft);
        QCOMPARE(pending.size, static_cast<qint64>(pending.ownedPayload->size()));
        const auto source = QtProject::ReadOwnedAsset(project, "lua/demo.lua"); QVERIFY(source.Succeeded());
        QCOMPARE(OwnedSourceText(*source.value), std::string("local value = 3\nreturn value\n"));
        assets.OpenFolder("Lua"); QVERIFY(assets.ListedRows().join('\n').contains("demo.lua"));
        QCOMPARE(assets.UndoStack(), project.AssetUndoStack()); QCOMPARE(assets.UndoStack()->count(), 1);
        // 入口写法在使用帮助里，面板不放说明文字。
        QVERIFY(!scripts.findChild<QLabel*>("luaEntryHint"));
        // 语法正确的手写 Lua 按普通导入资源进入保存；语法错误时拒绝并指出文件与行。
        const auto output = std::filesystem::path(dir.filePath("runtime-lua-save.w3x").toStdWString());
        project.ClearDiagnostics(); QVERIFY(project.PrepareMapSave(output, false));
        QVERIFY(!HasDiagnostic(project, "MAP_LUA_SYNTAX"));
        QVERIFY(scripts.CreateScript("Lua\\broken.lua", "local value = (\n"));
        project.ClearDiagnostics(); QVERIFY(!project.PrepareMapSave(output, false));
        QVERIFY(HasDiagnostic(project, "MAP_LUA_SYNTAX")); QVERIFY(!QFile::exists(QString::fromStdWString(output.wstring())));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files), files);
        QCOMPARE(Sha256File(project.sourceArchivePath_).value.value_or(""), *sourceSha.value);
        const auto snapshots = qEnvironmentVariable("WAR3_TEST_SCREENSHOT_DIR");
        if (!snapshots.isEmpty()) { QApplication::processEvents(); QVERIFY(scripts.grab().save(QDir(snapshots).filePath("c3-lua-owned-runtime-gate.png"))); }
    }
    void RequireModulesCompleteAndMissingModulesAreReported() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::TriggerLuaScripts scripts(project); scripts.resize(1120, 700); scripts.show();
        QVERIFY(scripts.CreateScript("Lua\\helper.lua", "local M = {}\n-- 打招呼\nfunction M.greet(name)\n    print(name)\nend\nreturn M\n"));
        QVERIFY(scripts.CommitPendingDraft());
        QVERIFY(scripts.CreateScript("Lua\\main.lua", "local h = require \"Lua.helper\"\n"));
        auto* editor = scripts.Editor(); editor->setFocus(); editor->moveCursor(QTextCursor::End);
        auto* popup = editor->findChild<UiKit::CodeCompletionPopup*>(); QVERIFY(popup);
        QTest::keyClicks(editor, "h.");
        QVERIFY(popup->isVisible()); QVERIFY(popup->Current()); QCOMPARE(popup->Current()->label, QStringLiteral("greet"));
        QCOMPARE(popup->Current()->documentation, QStringLiteral("打招呼"));
        QTest::keyClick(editor, Qt::Key_Tab); QVERIFY(editor->toPlainText().endsWith("h.greet"));
        auto* tip = editor->findChild<UiKit::CodeSignatureTip*>(); QVERIFY(tip);
        QTest::keyClicks(editor, "("); QVERIFY(tip->isVisible()); QVERIFY(tip->Text().contains(QStringLiteral(">name</b>")));
        editor->SetText("local missing = require \"Lua.nothing\"\nreturn missing\n");
        QTRY_VERIFY_WITH_TIMEOUT(!editor->IsChecking() && editor->CheckResult().completed, 5000);
        const auto& diagnostics = editor->CheckResult().diagnostics;
        QVERIFY(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& item) { return item.code == "LUA_MODULE_NOT_FOUND" && item.line == 1; }));
    }
    void TypingAtFileEndKeepsCaretProblemsAndCompletionStable() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::TriggerLuaScripts scripts(project); scripts.resize(1120, 520); scripts.show();
        QString text;
        for (int line = 0; line < 80; ++line) text += QStringLiteral("local value%1 = %1\n").arg(line);
        QVERIFY(scripts.CreateScript("Lua\\long.lua", text));
        auto* editor = scripts.Editor(); editor->setFocus(); editor->moveCursor(QTextCursor::End); editor->ensureCursorVisible();
        QTRY_VERIFY_WITH_TIMEOUT(!editor->IsChecking() && editor->CheckResult().completed, 5000);
        auto* problems = scripts.findChild<UiKit::CodeProblemsView*>(); QVERIFY(problems);
        auto* popup = editor->findChild<UiKit::CodeCompletionPopup*>(); QVERIFY(popup);
        const auto caretVisible = [editor] { return editor->viewport()->rect().contains(editor->cursorRect()); };
        QVERIFY(caretVisible());
        for (const char ch : std::string("valu")) {
            QTest::keyClick(editor, ch);
            // 检查进行中：上次的列表保留，编辑区高度不变。
            QVERIFY(caretVisible());
        }
        QVERIFY(popup->isVisible());
        const int rowsWhileChecking = problems->List()->View()->model()->rowCount();
        QTRY_VERIFY_WITH_TIMEOUT(!editor->IsChecking() && editor->CheckResult().completed, 5000);
        QApplication::processEvents();
        QVERIFY(problems->List()->View()->model()->rowCount() > 0); QVERIFY(rowsWhileChecking > 0);
        QVERIFY(caretVisible());
        QVERIFY2(popup->isVisible(), "检查结果回来后补全列表被关闭");
        QTest::keyClick(editor, Qt::Key_Escape); QVERIFY(!popup->isVisible());
    }
    void SyntaxChecksAndUndoPreserveOriginalBytes() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::TriggerLuaScripts scripts(project); scripts.show(); QVERIFY(scripts.SelectScript("Scripts\\Existing.lua"));
        const auto original = QtProject::ReadOwnedAsset(project, scripts.SelectedPath()); QVERIFY(original.Succeeded());
        QCOMPARE(OwnedSourceText(*original.value), std::string("local count = 1\r\nreturn count\r\n"));
        QVERIFY(!scripts.HasPendingDraft()); QVERIFY(scripts.CommitPendingDraft()); QCOMPARE(project.AssetUndoStack()->count(), 0);
        scripts.Editor()->SetText("local count =\n");
        QVERIFY(scripts.Editor()->IsChecking() || scripts.Editor()->CheckResult().generation != scripts.Editor()->Generation());
        auto* apply = scripts.findChild<QPushButton*>("luaApplyDraft"); QVERIFY(apply); QVERIFY(apply->isEnabled()); apply->click();
        QVERIFY(!scripts.HasPendingDraft()); QCOMPARE(project.AssetUndoStack()->count(), 1);
        const auto unfinished = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(unfinished.Succeeded());
        QVERIFY(unfinished.value->runtimeLuaDraft); QVERIFY(project.pendingImports_.front().diskPath.isEmpty());
        QCOMPARE(OwnedSourceText(*unfinished.value), std::string("local count =\r\n"));
        QTRY_VERIFY_WITH_TIMEOUT(!scripts.Editor()->IsChecking() && scripts.Editor()->CheckResult().completed, 5000);
        QVERIFY(std::any_of(scripts.Editor()->CheckResult().diagnostics.begin(), scripts.Editor()->CheckResult().diagnostics.end(),
            [](const auto& issue) { return issue.severity == UiKit::CodeSeverity::Error; }));
        auto* problems = scripts.findChild<UiKit::CodeProblemsView*>("luaCodeProblems"); QVERIFY(problems); QVERIFY(problems->IssueCount() > 0);
        QVERIFY(problems->StatusText().contains(QStringLiteral("错误")));
        const auto markers = scripts.Editor()->extraSelections();
        QVERIFY(std::any_of(markers.begin(), markers.end(), [](const auto& marker) {
            return marker.format.underlineStyle() == QTextCharFormat::WaveUnderline
                && marker.format.underlineColor().red() > marker.format.underlineColor().green();
        }));
        scripts.Editor()->SetText("local count = 2\nreturn count\n");
        QVERIFY(scripts.CommitPendingDraft()); QVERIFY(!scripts.HasPendingDraft()); QCOMPARE(project.AssetUndoStack()->count(), 2);
        const auto edited = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(edited.Succeeded());
        QVERIFY(edited.value->runtimeLuaDraft); QCOMPARE(OwnedSourceText(*edited.value), std::string("local count = 2\r\nreturn count\r\n"));
        project.AssetUndoStack()->undo(); const auto undoneIncomplete = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(undoneIncomplete.Succeeded());
        QCOMPARE(*undoneIncomplete.value->bytes, *unfinished.value->bytes);
        project.AssetUndoStack()->undo(); const auto undone = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(undone.Succeeded());
        QCOMPARE(undone.value->sha256, original.value->sha256); QCOMPARE(OwnedSourceText(*undone.value), OwnedSourceText(*original.value));
        project.AssetUndoStack()->redo(); project.AssetUndoStack()->redo(); const auto redone = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(redone.Succeeded());
        QCOMPARE(redone.value->sha256, edited.value->sha256);
        const auto archive = project.archiveSession_->ReadMember("Scripts\\Existing.lua"); QVERIFY(archive.Succeeded());
        QCOMPARE(*archive.value, *original.value->bytes);
    }
    void ResourceRenameAndDeleteSynchronizeTheSourceView() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::AssetsModule assets(project); assets.Widget(); Modules::TriggerLuaScripts scripts(project); scripts.show();
        QVERIFY(scripts.CreateScript("Lua\\one.lua", "return 7\n"));
        const auto payload = project.pendingImports_.front().ownedPayload;
        QVERIFY(assets.RenameAsset("Lua\\one.lua", "Lua\\two.lua").isEmpty());
        QCOMPARE(scripts.SelectedPath(), QStringLiteral("Lua\\two.lua"));
        QVERIFY(scripts.ScriptPaths().contains("Lua\\two.lua")); QVERIFY(!scripts.ScriptPaths().contains("Lua\\one.lua"));
        QCOMPARE(project.pendingImports_.front().ownedPayload, payload); QVERIFY(project.pendingImports_.front().runtimeLuaDraft);
        QVERIFY(assets.DeleteAssets({"Lua\\two.lua"}).isEmpty()); QVERIFY(!scripts.ScriptPaths().contains("Lua\\two.lua"));
        QVERIFY(scripts.SelectedPath().isEmpty()); QVERIFY(scripts.Editor()->isReadOnly());
        assets.UndoStack()->undo(); QVERIFY(scripts.ScriptPaths().contains("Lua\\two.lua"));
        QVERIFY(scripts.SelectScript("Lua\\two.lua")); QCOMPARE(scripts.Editor()->toPlainText(), QStringLiteral("return 7\n"));
        assets.UndoStack()->undo(); QCOMPARE(scripts.SelectedPath(), QStringLiteral("Lua\\one.lua"));
        QVERIFY(!scripts.CreateScript("lua/ONE.lua")); QVERIFY(!scripts.RenameScript("Lua\\one.lua", "Lua\\bad.txt"));
        QCOMPARE(project.pendingImports_.front().ownedPayload, payload);
    }
    void EmptySelectionResetsSourceNoteAndDisablesFileActions() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        const auto sourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(sourceSha.Succeeded());
        Modules::AssetsModule assets(project); assets.Widget(); Modules::TriggerLuaScripts scripts(project); scripts.show();
        auto* note = scripts.findChild<QLabel*>("luaSourceNote"); QVERIFY(note);
        const auto empty = [&] {
            if (!scripts.SelectedPath().isEmpty() || !scripts.Editor()->isReadOnly() || !scripts.Editor()->toPlainText().isEmpty()
                || !note->text().isEmpty()) return false;
            for (const auto* name : {"luaRenameScript", "luaDeleteScript", "luaRevealAsset", "luaCheckSyntax"}) {
                auto* button = scripts.findChild<QPushButton*>(name);
                if (!button || button->isEnabled()) return false;
            }
            return true;
        };
        QVERIFY(empty());
        QVERIFY(scripts.SelectScript("Scripts\\Existing.lua"));
        for (const auto* name : {"luaRenameScript", "luaDeleteScript", "luaRevealAsset", "luaCheckSyntax"}) {
            auto* button = scripts.findChild<QPushButton*>(name); QVERIFY(button); QVERIFY(button->isEnabled());
        }
        QVERIFY(note->text().contains(QStringLiteral("Scripts\\Existing.lua")));
        QVERIFY(scripts.DeleteScript("Scripts\\Existing.lua")); QVERIFY(empty());
        project.AssetUndoStack()->undo(); QVERIFY(scripts.SelectScript("Scripts\\Existing.lua"));
        QVERIFY(assets.DeleteAssets({"Scripts\\Existing.lua"}).isEmpty()); QVERIFY(empty());
        project.AssetUndoStack()->undo(); QVERIFY(scripts.SelectScript("Scripts\\Existing.lua"));
        scripts.Editor()->SetText("local value =\n"); QVERIFY(scripts.HasPendingDraft());
        QVERIFY(assets.DeleteAssets({"Scripts\\Existing.lua"}).isEmpty()); QVERIFY(scripts.HasPendingDraft());
        scripts.DiscardPendingDraft(); QVERIFY(empty()); QVERIFY(!scripts.HasPendingDraft());
        QCOMPARE(Sha256File(project.sourceArchivePath_).value.value_or(""), *sourceSha.value);
    }
    void StaleDraftSurvivesExternalEditButUnrelatedEditDoesNotInvalidateIt() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::TriggerLuaScripts scripts(project); scripts.show(); QVERIFY(scripts.SelectScript("Scripts\\Existing.lua"));
        scripts.Editor()->SetText("local count = 2\nreturn count\n");
        QTRY_VERIFY_WITH_TIMEOUT(!scripts.Editor()->IsChecking() && scripts.Editor()->CheckResult().completed, 5000);
        QVERIFY(project.RecordAssetEdit("unrelated Lua draft", [&](QtProject::AssetState& candidate) { return QtProject::PutOwnedAsset(project, candidate, "Lua\\other.lua", Payload("return 3\n")); }).isEmpty());
        QVERIFY(scripts.CommitPendingDraft());
        scripts.Editor()->SetText("local count = 4\nreturn count\n");
        QTRY_VERIFY_WITH_TIMEOUT(!scripts.Editor()->IsChecking() && scripts.Editor()->CheckResult().completed, 5000);
        QVERIFY(project.RecordAssetEdit("external edit", [&](QtProject::AssetState& candidate) { return QtProject::PutOwnedAsset(project, candidate, "Scripts\\Existing.lua", Payload("return 9\n")); }).isEmpty());
        const auto undoCount = project.AssetUndoStack()->count();
        QVERIFY(!scripts.CommitPendingDraft()); QVERIFY(scripts.HasPendingDraft()); QCOMPARE(project.AssetUndoStack()->count(), undoCount);
        QCOMPARE(scripts.Editor()->toPlainText(), QStringLiteral("local count = 4\nreturn count\n"));
        const auto live = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(live.Succeeded()); QCOMPARE(OwnedSourceText(*live.value), std::string("return 9\n"));
        scripts.DiscardPendingDraft(); QVERIFY(!scripts.HasPendingDraft()); QCOMPARE(scripts.Editor()->toPlainText(), QStringLiteral("return 9\n"));
    }
    void UnknownEncodingRemainsReadonlyAndUnmodified() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::TriggerLuaScripts scripts(project); scripts.show(); QVERIFY(scripts.SelectScript("Scripts\\Legacy.lua"));
        QTRY_VERIFY_WITH_TIMEOUT(!scripts.Editor()->IsLoading() && !scripts.Editor()->IsChecking(), 5000);
        QVERIFY(scripts.Editor()->isReadOnly()); QVERIFY(!scripts.HasPendingDraft()); QVERIFY(scripts.CommitPendingDraft());
        QCOMPARE(project.AssetUndoStack()->count(), 0); QVERIFY(!scripts.Editor()->CheckResult().syntaxChecked);
        QVERIFY(scripts.Editor()->DecodeNotice().contains(QStringLiteral("推测")));
        const auto source = QtProject::ReadOwnedAsset(project, "Scripts\\Legacy.lua"); QVERIFY(source.Succeeded());
        QCOMPARE(*source.value->bytes, (std::vector<std::byte>{std::byte{'-'}, std::byte{'-'}, std::byte{' '}, std::byte{0xD6}, std::byte{0xD0}, std::byte{'\n'}}));
    }
    void SpecialWhitespaceIsReadonlyAndCannotPublishAlteredDisplay() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        const auto sourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(sourceSha.Succeeded());
        const auto original = QtProject::ReadOwnedAsset(project, "Scripts\\Unicode.lua"); QVERIFY(original.Succeeded());
        // 原字节是合法 Lua；只读来自显示投影能力，不可报告成 Lua 语法错误。
        QVERIFY(Lua::CheckSyntax(OwnedSourceText(*original.value), "Unicode.lua").Succeeded());
        Modules::TriggerLuaScripts scripts(project); scripts.show(); QVERIFY(scripts.SelectScript("Scripts\\Unicode.lua"));
        QTRY_VERIFY_WITH_TIMEOUT(!scripts.Editor()->IsLoading() && !scripts.Editor()->IsChecking(), 5000);
        QVERIFY(scripts.Editor()->isReadOnly()); QVERIFY(!scripts.HasPendingDraft());
        auto* note = scripts.findChild<QLabel*>("luaSourceNote");
        QVERIFY(note && note->text().endsWith(QStringLiteral("只读")) && note->toolTip().contains(QStringLiteral("特殊空白字符")));
        auto* apply = scripts.findChild<QPushButton*>("luaApplyDraft"); QVERIFY(apply && !apply->isEnabled());
        QVERIFY(!scripts.Editor()->CheckResult().syntaxChecked);
        const auto displayed = scripts.Editor()->toPlainText(); QTest::keyClicks(scripts.Editor(), "changed");
        QCOMPARE(scripts.Editor()->toPlainText(), displayed);
        // 即使测试代码绕过只读控件改了显示，来源能力也不能生成 owned 草稿。
        scripts.Editor()->SetText("return 9\n"); QVERIFY(!scripts.HasPendingDraft()); QVERIFY(scripts.CommitPendingDraft());
        QCOMPARE(project.AssetUndoStack()->count(), 0); QVERIFY(project.pendingImports_.empty());
        const auto unchanged = QtProject::ReadOwnedAsset(project, "Scripts\\Unicode.lua"); QVERIFY(unchanged.Succeeded());
        QCOMPARE(*unchanged.value->bytes, *original.value->bytes); QCOMPARE(unchanged.value->sha256, original.value->sha256);
        scripts.DiscardPendingDraft(); QTRY_VERIFY_WITH_TIMEOUT(!scripts.Editor()->IsLoading(), 5000);
        QVERIFY(scripts.Editor()->isReadOnly()); QCOMPARE(scripts.Editor()->toPlainText(), displayed);
        QCOMPARE(Sha256File(project.sourceArchivePath_).value, sourceSha.value);
    }
    void ArchiveIdentityIsAuthoritativeWithExtractedDirectoryProjection() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        auto projection = DirectoryWorkspace::Open(std::filesystem::path(dir.path().toStdWString()));
        QVERIFY(projection.Succeeded()); project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*projection.value));
        const auto source = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(source.Succeeded());
        QVERIFY(source.value->archive && source.value->directory);
        QVERIFY(source.value->sourceSha256 == source.value->archive->SourceSha256());
        QVERIFY(source.value->sourceSha256 != source.value->directory->Snapshot().aggregateSha256);
        QVERIFY(QtProject::VerifyOwnedAsset(project, *source.value).Succeeded());
        Modules::TriggerLuaScripts scripts(project); QVERIFY(scripts.SelectScript("Scripts\\Existing.lua"));
        scripts.Editor()->SetText("local count =\n"); QVERIFY(scripts.CommitPendingDraft());
        QCOMPARE(OwnedSourceText(*QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua").value), std::string("local count =\r\n"));
        // 目录会话指针仍是身份一部分，不能让另一投影借用旧能力。
        auto replacement = DirectoryWorkspace::Open(std::filesystem::path(dir.path().toStdWString())); QVERIFY(replacement.Succeeded());
        project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*replacement.value));
        QVERIFY(!QtProject::VerifyOwnedAsset(project, *source.value).Succeeded());
    }
    void FinalProjectIdentityRefreshesCleanLuaButNeverRebindsPendingDraft() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::TriggerLuaScripts scripts(project); QVERIFY(scripts.SelectScript("Scripts\\Existing.lua"));
        const auto previous = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(previous.Succeeded());
        project.projectFilePath_ = dir.filePath("active.forge").toStdWString();
        project.ResetEditTracking(); project.RefreshProjectWatch();
        QVERIFY(!QtProject::VerifyOwnedAsset(project, *previous.value).Succeeded());
        scripts.Editor()->SetText("local count =\n"); QVERIFY(scripts.CommitPendingDraft());
        const auto applied = QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua"); QVERIFY(applied.Succeeded());
        QCOMPARE(OwnedSourceText(*applied.value), std::string("local count =\r\n"));
        scripts.Editor()->SetText("return 7\n"); QVERIFY(scripts.HasPendingDraft());
        const int undoCount = project.AssetUndoStack()->count();
        project.ResetEditTracking(); project.RefreshProjectWatch();
        QVERIFY(!scripts.CommitPendingDraft()); QVERIFY(scripts.HasPendingDraft());
        QCOMPARE(scripts.Editor()->toPlainText(), QStringLiteral("return 7\n"));
        QCOMPARE(project.AssetUndoStack()->count(), undoCount);
        scripts.DiscardPendingDraft(); QVERIFY(!scripts.HasPendingDraft());
        scripts.Editor()->SetText("return 9\n"); project.sourceChangeSuspected_ = true; project.RefreshProjectWatch();
        QVERIFY(!scripts.CommitPendingDraft()); QVERIFY(scripts.HasPendingDraft());
        QCOMPARE(project.AssetUndoStack()->count(), undoCount);
        QCOMPARE(OwnedSourceText(*QtProject::ReadOwnedAsset(project, "Scripts\\Existing.lua").value), std::string("local count =\r\n"));
    }
    void BomAndCrLfUneditedCommitAndDiscardPreserveOriginalBytes() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        const auto sourceSha = Sha256File(project.sourceArchivePath_); QVERIFY(sourceSha.Succeeded());
        Modules::TriggerLuaScripts scripts(project); scripts.show(); QVERIFY(scripts.SelectScript("Scripts\\BomCrLf.lua"));
        QVERIFY(!scripts.Editor()->isReadOnly()); QVERIFY(!scripts.HasPendingDraft());
        const auto original = QtProject::ReadOwnedAsset(project, "Scripts\\BomCrLf.lua"); QVERIFY(original.Succeeded());
        QCOMPARE(OwnedSourceText(*original.value), std::string("\xEF\xBB\xBF" "local count = 1\r\nreturn count\r\n"));
        QVERIFY(scripts.CommitPendingDraft()); scripts.DiscardPendingDraft(); QVERIFY(scripts.CommitPendingDraft());
        QVERIFY(!scripts.HasPendingDraft()); QCOMPARE(project.AssetUndoStack()->count(), 0); QVERIFY(project.pendingImports_.empty());
        const auto unchanged = QtProject::ReadOwnedAsset(project, "Scripts\\BomCrLf.lua"); QVERIFY(unchanged.Succeeded());
        QCOMPARE(*unchanged.value->bytes, *original.value->bytes); QCOMPARE(unchanged.value->sha256, original.value->sha256);
        QCOMPARE(Sha256File(project.sourceArchivePath_).value.value_or(""), *sourceSha.value);
    }
    void MutableCallerAliasCannotChangePublishedOrUndoBytes() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        auto mutableBytes = std::make_shared<std::vector<std::byte>>(Bytes("return 1\n"));
        const std::shared_ptr<const std::vector<std::byte>> input = mutableBytes;
        QVERIFY(project.RecordAssetEdit("owned Lua", [&](QtProject::AssetState& candidate) {
            return QtProject::PutOwnedAsset(project, candidate, "Lua\\sealed.lua", input);
        }).isEmpty());
        const auto original = QtProject::ReadOwnedAsset(project, "Lua\\sealed.lua"); QVERIFY(original.Succeeded());
        QVERIFY(original.value->bytes != input); *mutableBytes = Bytes("return 9\n");
        const auto current = QtProject::ReadOwnedAsset(project, "Lua\\sealed.lua"); QVERIFY(current.Succeeded());
        QCOMPARE(OwnedSourceText(*current.value), std::string("return 1\n")); QCOMPARE(current.value->sha256, original.value->sha256);
        project.AssetUndoStack()->undo(); QVERIFY(!QtProject::ReadOwnedAsset(project, "Lua\\sealed.lua").Succeeded());
        project.AssetUndoStack()->redo(); const auto redone = QtProject::ReadOwnedAsset(project, "Lua\\sealed.lua"); QVERIFY(redone.Succeeded());
        QCOMPARE(OwnedSourceText(*redone.value), std::string("return 1\n")); QCOMPARE(redone.value->sha256, original.value->sha256);
    }
    void RuntimeDraftRoleCannotBeDroppedByRenameOrDiskReplacement() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::TriggerLuaScripts scripts(project); QVERIFY(scripts.CreateScript("Lua\\sealed.lua", "return 1\n"));
        Modules::AssetsModule assets(project); assets.Widget();
        QVERIFY(assets.RenameAsset("Lua\\sealed.lua", "Lua\\sealed.txt").isEmpty());
        QVERIFY(project.pendingImports_.front().runtimeLuaDraft); QVERIFY(project.pendingImports_.front().ownedPayload);
        QFile replacement(dir.filePath("sealed.txt")); QVERIFY(replacement.open(QIODevice::WriteOnly)); QCOMPARE(replacement.write("return (\n"), qint64{9}); replacement.close();
        assets.AddFiles({replacement.fileName()}, "Lua"); QCOMPARE(project.pendingImports_.size(), std::size_t{1});
        QVERIFY(project.pendingImports_.front().runtimeLuaDraft); QVERIFY(!project.pendingImports_.front().ownedPayload);
        const auto output = std::filesystem::path(dir.filePath("role-must-not-save.w3x").toStdWString());
        project.ClearDiagnostics(); QVERIFY(!project.PrepareMapSave(output, false));
        // 改名或用磁盘文件替换后 Lua 角色仍保留，保存时继续做语法检查。
        QVERIFY(HasDiagnostic(project, "MAP_LUA_SYNTAX")); QVERIFY(!QFile::exists(QString::fromStdWString(output.wstring())));
        assets.UndoStack()->undo(); QVERIFY(project.pendingImports_.front().ownedPayload); QVERIFY(project.pendingImports_.front().runtimeLuaDraft);
        assets.UndoStack()->undo(); QCOMPARE(project.pendingImports_.front().archivePath, QStringLiteral("Lua\\sealed.lua"));
        QVERIFY(project.pendingImports_.front().runtimeLuaDraft);
    }
    void TriggerWorkspaceRoutesAssetUndoAndRetainsInvalidDraftOnTabSwitch() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        LuaHost host; Modules::TriggerModule module(project); module.AttachHost(&host);
        auto* page = module.Widget(); page->resize(1200, 780); page->show();
        auto* tabs = page->findChild<QTabWidget*>("triggerWorkspaceTabs"); QVERIFY(tabs); QCOMPARE(tabs->count(), 2);
        auto* scripts = module.LuaScripts(); QVERIFY(scripts); QVERIFY(scripts->CreateScript("Lua\\workspace.lua", "return 7\n"));
        tabs->setCurrentIndex(1); QCOMPARE(module.UndoStack(), project.AssetUndoStack()); QCOMPARE(host.undoChanges, 1);
        module.SetSearchText("return"); QCOMPARE(scripts->Editor()->textCursor().selectedText(), QStringLiteral("return"));
        const auto nulDraft = QStringLiteral("return 8\n") + QChar{u'\0'};
        scripts->Editor()->SetText(nulDraft);
        QVERIFY(module.HasPendingCodeDraft()); QVERIFY(!module.CommitPendingEdits());
        QVERIFY(scripts->StatusText().contains(QStringLiteral("NUL")));
        tabs->setCurrentIndex(0); QCOMPARE(tabs->currentIndex(), 1); QCOMPARE(host.undoChanges, 1);
        QCOMPARE(scripts->Editor()->toPlainText(), nulDraft); QCOMPARE(project.AssetUndoStack()->count(), 1);
        module.DiscardPendingCodeDraft(); QVERIFY(!module.HasPendingCodeDraft());
        tabs->setCurrentIndex(0); QCOMPARE(module.UndoStack(), project.triggerUndoStack_); QCOMPARE(host.undoChanges, 2);
        QVERIFY(module.Reveal({"triggers", "lua-file", "Lua\\workspace.lua"})); QCOMPARE(tabs->currentIndex(), 1);
        auto* reveal = scripts->findChild<QPushButton*>("luaRevealAsset"); QVERIFY(reveal); reveal->click();
        QCOMPARE(host.lastTarget.module, QStringLiteral("assets")); QCOMPARE(host.lastTarget.kind, QStringLiteral("asset")); QCOMPARE(host.lastTarget.id, scripts->SelectedPath());
    }
    void InvalidPathsBudgetsAndAmbiguousSourcesPublishNothing() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        Modules::TriggerLuaScripts scripts(project); const auto before = project.CaptureAssets();
        QVERIFY(!scripts.CreateScript("Lua\\..\\unsafe.lua")); QVERIFY(!scripts.CreateScript("Scripts\\war3map.lua"));
        QVERIFY(!scripts.CreateScript("Lua\\large.lua", QString(static_cast<qsizetype>(QtProject::kOwnedLuaAssetBytes) + 1, QChar('x'))));
        QVERIFY(project.CaptureAssets() == before); QCOMPARE(project.AssetUndoStack()->count(), 0);
        // 模拟载入的旧冲突状态；新的编辑事务必须拒绝制造重复来源。
        project.pendingImports_.push_back({"Lua\\ambiguous.lua", {}, 9, Payload("return 1\n"), true});
        project.pendingImports_.push_back({"lua/AMBIGUOUS.lua", {}, 9, Payload("return 2\n"), true});
        project.ObserveEditState("legacy ambiguous fixture");
        const auto ambiguous = project.CaptureAssets(); QVERIFY(!QtProject::ReadOwnedAsset(project, "Lua\\ambiguous.lua").Succeeded());
        QVERIFY(!project.RecordAssetEdit("must not pick source", [&](QtProject::AssetState& candidate) {
            return QtProject::PutOwnedAsset(project, candidate, "Lua\\ambiguous.lua", Payload("return 3\n"));
        }).isEmpty());
        QVERIFY(project.CaptureAssets() == ambiguous); QCOMPARE(project.AssetUndoStack()->count(), 0);
    }
    void InvalidUtf8AndNulCannotPublishOwnedDrafts() {
        QTemporaryDir dir; QVERIFY(dir.isValid()); QtProject::EditorProject project; QVERIFY(OpenMap(dir, project));
        const auto before = project.CaptureAssets();
        const std::vector<std::string> invalidUtf8{
            std::string("-- \xD6\xD0\n"), std::string("\xC0\xAF"), std::string("\xED\xA0\x80"),
            std::string("\xF4\x90\x80\x80"), std::string("\xE2\x82"), std::string("\x80")
        };
        for (const auto& raw : invalidUtf8) {
            const auto problem = project.RecordAssetEdit("refuse invalid UTF-8", [&](QtProject::AssetState& candidate) {
                return QtProject::PutOwnedAsset(project, candidate, "Lua\\invalid.lua", Payload(raw));
            });
            QVERIFY(problem.contains(QStringLiteral("UTF-8"))); QVERIFY(project.CaptureAssets() == before);
        }
        const std::string nul("return 1\n\0", 10);
        const auto problem = project.RecordAssetEdit("refuse NUL", [&](QtProject::AssetState& candidate) {
            return QtProject::PutOwnedAsset(project, candidate, "Lua\\invalid.lua", Payload(nul));
        });
        QVERIFY(problem.contains(QStringLiteral("NUL"))); QVERIFY(project.CaptureAssets() == before); QCOMPARE(project.AssetUndoStack()->count(), 0);
    }
};

QTEST_MAIN(LuaScriptsTests)
#include "LuaScriptsTests.moc"
