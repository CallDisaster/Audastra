#include "MainWindow.h"
#include "RoomController.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"
#include "RecoveryPreferences.h"
#include "MapSettingsModule.h"
#include "SoundsModule.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "ObjectModule.h"
#include "TriggerModule.h"
#include "ProjectFileIO.h"
#include "ProjectSaveJob.h"
#include "RecoveryBackupCleanup.h"
#include "RecoveryPoints.h"
#include "RecoveryExitDialog.h"
#include "ProjectOpen.h"
#include "Commands/MapDataCommands.h"
#include "TriggerModels.h"
#include "Icons/IconProvider.h"
#include "War3MapCore/CapabilityRegistry.h"
#include "War3MapCore/EditorSession.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/ProjectStore.h"
#include "War3MapCore/VerifiedFile.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Workspace.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/Trigger/ScriptBuildService.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QSettings>
#include <QPointer>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QPushButton>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>
#include <QUndoStack>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <tuple>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace War3Map;
namespace {
QString ProjectText(std::string_view value) { return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size())); }
QString Path(const std::filesystem::path& path) { return QString::fromStdWString(path.wstring()); }

// 这次编辑的恢复点，或者位置和名字都像恢复点的文件：存好就删，放满三十天也删，工程不能存在那里。
bool UsedForRecovery(const War3Map::QtProject::EditorProject& project, const std::filesystem::path& file) {
    const auto same = [&file](const std::filesystem::path& point) {
        std::error_code missing;
        return !point.empty() && (point == file || std::filesystem::equivalent(point, file, missing));
    };
    return same(project.recoveryPath_) || same(project.restoredRecoveryPath_) || War3Map::QtProject::IsRecoveryPointFile(file);
}
QString UsedForRecoveryText(const std::filesystem::path& file) {
    return MainWindow::tr("“%1”是恢复点用的文件，存好以后会自动删掉，工程不能存在这里。请换一个文件名或位置。").arg(Path(file.filename()));
}
}

std::string MainWindow::ProjectFingerprint() const {
    return project_->ProjectFingerprint();
}

bool MainWindow::SaveEditorProjectToPath(const std::filesystem::path& target, bool recovery) {
    if (!CheckPendingTerrainCommit(tr("保存工程"))) return false;
    if (target.empty() || project_->projectRoot_.empty()) return false;
    // 只写进问题列表看起来像存好了：列表打开，状态栏也说一句。
    const auto failed = [this](const QString& reason) {
        if (auto* dock = findChild<QDockWidget*>("diagnosticsDock")) dock->show();
        statusBar()->showMessage(tr("工程没有保存：%1").arg(reason), 15000);
        return false;
    };
    if (!recovery && UsedForRecovery(*project_, target)) {
        AddDiagnostic(tr("错误"), tr("工程"), QStringLiteral("PROJECT_PATH_USED_FOR_RECOVERY"), UsedForRecoveryText(target));
        return failed(UsedForRecoveryText(target));
    }
    if (settingsModule_->HasPendingDraft() && !settingsModule_->ApplyDraft()) return false;
    if (soundsModule_->HasPendingDraft() && !soundsModule_->ApplyPendingDraft()) return false;
    if (!triggersModule_->CommitPendingEdits()) return false;
    if (room_ && !recovery) room_->TakeInBefore(false);
    const auto written = project_->SaveProjectToPath(target, recovery);
    for (const auto& diagnostic : written.diagnostics) {
        const auto level = diagnostic.severity == DiagnosticSeverity::Error ? tr("错误")
            : diagnostic.severity == DiagnosticSeverity::Warning ? tr("警告") : tr("信息");
        AddDiagnostic(level, tr("工程"), ProjectText(diagnostic.code), ProjectText(diagnostic.message));
        if (diagnostic.origin && !diagnostic.origin->source.empty())
            AddDiagnostic(tr("信息"), tr("工程"), tr("PROJECT_RECOVERABLE_FILE"), Path(diagnostic.origin->source));
    }
    // 工程层负责内容与基线，界面只提交草稿和显示结果。
    UpdateEditDirtyFlags();
    if (!written.Succeeded()) {
        const auto error = std::find_if(written.diagnostics.begin(), written.diagnostics.end(),
            [](const auto& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; });
        return failed(error == written.diagnostics.end() ? tr("请查看问题列表。") : ProjectText(error->message));
    }
    if (!recovery && EditsSaved()) DropRecoveryPoints();
    if (written.value->backupPath) AddDiagnostic(tr("信息"), tr("工程"), tr("PROJECT_BACKUP_SAVED"),
        tr("上一版工程：%1").arg(Path(*written.value->backupPath)));
    const bool draftOnly = std::any_of(written.diagnostics.begin(), written.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code == "TERRAIN_JOURNAL_DRAFT_ONLY";
    });
    statusBar()->showMessage(draftOnly ? tr("工程草稿已保存 · 地形历史或来源未恢复")
        : recovery ? tr("已保存恢复点") : tr("工程已保存 · %1").arg(Path(target.filename())), draftOnly ? 15000 : 5000);
    return true;
}

bool MainWindow::OpenEditorProjectPath(const std::filesystem::path& path) {
    OpenNotice openNotice(this);
    War3Map::RunLog::Info("打开", "工程 " + War3Map::IO::PathUtf8(path));
    lastProjectOpenFailure_.clear();
    // 打开失败时原因写进错误列表并把列表打开，状态栏也给一句；只写错误列表看起来像点了没反应。
    const auto failed = [this](const QString& reason) {
        lastProjectOpenFailure_ = reason;
        War3Map::RunLog::Warning("打开", "工程没有打开：" + reason.toStdString());
        if (auto* dock = findChild<QDockWidget*>("diagnosticsDock")) dock->show();
        statusBar()->showMessage(tr("工程没有打开：%1").arg(reason), 15000);
        return false;
    };
    auto prepared = [&] {
        // 读工程在界面线程上做：地形的撤销记录要一笔笔重放，画过几十笔的要等上几秒，先让人看到在忙什么。
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const auto restoreCursor = qScopeGuard([] { QApplication::restoreOverrideCursor(); });
        statusBar()->showMessage(tr("正在读取工程，恢复撤销记录…"));
        statusBar()->repaint();
        const auto clearMessage = qScopeGuard([this] { statusBar()->clearMessage(); });
        return War3Map::QtProject::PrepareProjectOpen(path, project_->war3GameRoot_);
    }();
    if (!prepared.Succeeded()) {
        for (const auto& diagnostic : prepared.diagnostics)
            AddDiagnostic(tr("错误"), tr("工程"), ProjectText(diagnostic.code), ProjectText(diagnostic.message));
        return failed(prepared.diagnostics.empty() ? tr("工程文件读取失败") : ProjectText(prepared.diagnostics.front().message));
    }
    auto& candidate = **prepared.value;
    const bool map = candidate.map;
    auto& objects = candidate.objects;
    auto& triggers = candidate.triggers;
    auto& catalog = candidate.catalog;
    auto& imports = candidate.imports;
    // 完成全部解析后才切换工作区，任何预检错误不会丢掉当前编辑。
    // 工程的私有基线属于恢复实现，不是作者打开的地图；保持外部入口，不登记最近地图。
    // 作者原图仍与基线逐字节相同时直接打开原图，“保存地图”写回原位置；否则只能另存为。
    const auto mapSource = map && candidate.sourceMapMatchesBaseline ? candidate.sourceMapPath : candidate.BaselinePath();
    // 退回这次编辑自己的恢复点：换过去的时候不能把它当成用不着的删掉。
    std::pair<std::filesystem::path, std::string> own;
    if (!project_->recoveryPath_.empty() && QFileInfo(Path(path)) == QFileInfo(Path(project_->recoveryPath_)))
        own = {std::exchange(project_->recoveryPath_, {}), std::exchange(project_->recoveryFileSha256_, {})};
    if (!(map ? OpenMapArchivePath(mapSource) : OpenWorkspacePath(candidate.BaselinePath()))) {
        if (!own.first.empty()) std::tie(project_->recoveryPath_, project_->recoveryFileSha256_) = std::move(own);
        return failed(map ? tr("工程里的地图打不开") : tr("工程里的工作区打不开"));
    }
    project_->recordedSourceMapPath_ = candidate.sourceMapPath;
    const auto originalMapScopes = project_->editRevision_.Current();
    project_->restoredFiles_ = std::move(candidate.extraction); // 会话结束后自动回收提取目录。
    project_->mapEdits_ = std::move(candidate.mapDataEdits);
    project_->terrainJournalWarning_ = candidate.terrainJournalWarning;
    const auto installedHistory = War3Map::QtProject::InstallRestoredMapDataHistory(*project_,
        std::move(candidate.terrainReceipts), candidate.terrainCurrentIndex, candidate.terrainSavedIndex);
    if (!installedHistory.Succeeded()) {
        for (auto* stack : project_->MapDataUndoStacks()) {
            if (!stack) continue;
            const QSignalBlocker historySignals(stack);
            stack->clear();
        }
        candidate.terrainJournalWarning = "草稿已完整保留；地形历史无法安装到撤销栈，撤销和重做未恢复。";
        project_->terrainJournalWarning_ = candidate.terrainJournalWarning;
        prepared.diagnostics.erase(std::remove_if(prepared.diagnostics.begin(), prepared.diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.code == "TERRAIN_JOURNAL_RESTORED";
        }), prepared.diagnostics.end());
        auto warnings = installedHistory.diagnostics;
        for (auto& diagnostic : warnings) diagnostic.severity = DiagnosticSeverity::Warning;
        prepared.diagnostics.insert(prepared.diagnostics.end(), warnings.begin(), warnings.end());
    }
    objectsModule_->DetachDocuments();
    for (int i = 0; i < 7; ++i) {
        if (!objects[i]) continue;
        if (map && !project_->nativeObjectDocuments_[i]) {
            auto empty = ObjectData::NativeObjectDocument::CreateEmpty(static_cast<ObjectData::ObjectType>(i));
            project_->nativeObjectDocuments_[i] = std::make_unique<ObjectData::NativeObjectDocument>(std::move(*empty.value));
        }
        project_->objectDocuments_[i] = std::move(objects[i]); project_->objectDirty_[i] = true;
    }
    if (triggers) {
        project_->activeUiDataRoot_ = candidate.uiRoot;
        project_->compilerDataRoot_ = candidate.compilerRoot;
        // 内嵌定义用于无损恢复；本机包的 JASS includes 仍从原工具根目录发现。
        if (!candidate.compilerRoot.empty()) {
            const auto restoredRoot = project_->activeUiDataRoot_;
            project_->activeUiDataRoot_ = candidate.compilerRoot;
            const auto localCatalog = project_->LoadEffectiveUiCatalog(candidate.compilerRoot);
            project_->AddDiagnostics(localCatalog.diagnostics);
            project_->activeUiDataRoot_ = restoredRoot;
        }
        project_->ReplaceTriggerWorkspace(std::move(catalog), std::move(triggers));
        project_->guiConversionSnapshots_ = std::move(candidate.guiConversionSnapshots);
        project_->triggerDirty_ = true; project_->restoredTriggerOverlay_ = true;
        triggersModule_->RefreshEditor(); RefreshVariablesPage();
    }
    project_->pendingImports_ = std::move(imports);
    project_->assetEdits_ = std::move(candidate.assetEdits);
    project_->runtimeApprovedPackageSha256_ = std::move(candidate.runtimeApprovedPackageSha256);
    objectsModule_->UpdateObjectReferenceEntries(); objectsModule_->ShowObjectType(0); project_->NotifyImportsChanged(); UpdateExportAvailability(); UpdateStatusBar();
    const bool recoveryProject = candidate.recovery;
    project_->lastProjectFingerprint_ = recoveryProject ? std::string{} : ProjectFingerprint();
    project_->restoredProjectJournalJson_ = candidate.journalJson;
    const auto restoredScopes = CaptureEditScopes();
    if (restoredScopes) {
        project_->editTrackingReady_ = project_->editRevision_.Reset(*restoredScopes,
            recoveryProject ? originalMapScopes : *restoredScopes, originalMapScopes).Succeeded();
        project_->editTrackingFailed_ = !project_->editTrackingReady_;
        UpdateEditDirtyFlags();
    }
    if (!recoveryProject) {
        project_->projectFilePath_ = candidate.sourcePath;
        project_->projectFileSha256_ = candidate.sourceSha256;
    } else if (!own.first.empty() || War3Map::QtProject::IsLeftRecoveryPoint(Path(path))) project_->restoredRecoveryPath_ = path;
    if (QFileInfo(Path(path)) == QFileInfo(Path(project_->recoveryNoticePath_))) project_->recoveryNoticePath_.clear();
    const auto documents = project_->InstallDocumentUndoHistory(candidate.documentUndoHistory);
    prepared.diagnostics.insert(prepared.diagnostics.end(), documents.diagnostics.begin(), documents.diagnostics.end());
    RefreshProjectWatch();
    // 此时所有文档、导入、工程身份和编辑基线均已恢复，允许观察者读取最终状态。
    War3Map::QtProject::NotifyRestoredMapDataHistoryState(*project_);
    UpdateStatusBar();
    for (const auto& diagnostic : prepared.diagnostics)
        AddDiagnostic(diagnostic.severity == DiagnosticSeverity::Warning ? tr("警告") : tr("信息"), tr("工程"),
            ProjectText(diagnostic.code), ProjectText(diagnostic.message));
    statusBar()->showMessage(candidate.terrainJournalWarning.empty()
        ? tr("工程已恢复 · %1").arg(Path(path.filename())) : tr("工程草稿已恢复 · 水刷来源未恢复"),
        candidate.terrainJournalWarning.empty() ? 5000 : 15000);
    return true;
}

void MainWindow::SaveEditorProject() {
    if (!CheckPendingTerrainCommit(tr("保存工程"))) return;
    // 以前的版本能把工程存到恢复点那个文件上：那里不能再存，另外问一个位置
    if (!project_->projectFilePath_.empty() && !UsedForRecovery(*project_, project_->projectFilePath_)) {
        (void)SaveEditorProjectToPath(project_->projectFilePath_);
        return;
    }
    SaveEditorProjectAs();
}

void MainWindow::SaveEditorProjectAs() {
    if (!CheckPendingTerrainCommit(tr("另存工程"))) return;
    const auto suggested = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(
        "Audastra-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + ".forge");
    for (;;) {
        const auto path = QFileDialog::getSaveFileName(this, tr("另存编辑工程"), suggested, tr("Audastra 工程 (*.forge)"));
        if (path.isEmpty()) return;
        const std::filesystem::path target(path.toStdWString());
        if (!UsedForRecovery(*project_, target)) { (void)SaveEditorProjectToPath(target); return; }
        QMessageBox::warning(this, tr("另存编辑工程"), UsedForRecoveryText(target));
    }
}
void MainWindow::OpenEditorProject() {
    const auto path = QFileDialog::getOpenFileName(this, tr("打开编辑工程"), {}, tr("Audastra 工程 (*.forge)"));
    if (!path.isEmpty()) OpenEditorProjectPath(std::filesystem::path(path.toStdWString()));
}
void MainWindow::ScheduleRecovery() {
    War3Map::RunLog::SlowScope slowScope("主窗口：安排恢复点");
    UpdateWindowTitle();
    if (writingRecovery_) { recoveryRequested_ = true; return; }
    // 首次编辑启动周期；持续输入不重置倒计时，避免恢复被无限推迟。
    if (startupMode_ == StartupMode::Normal && autoRecoveryEnabled_ && !writingRecovery_ && project_->recoveryTimer_
        && !project_->projectRoot_.empty() && !project_->recoveryTimer_->isActive()) project_->recoveryTimer_->start();
}
void MainWindow::ApplyRecoveryPreferences(const War3Map::Agent::RecoveryPreferences& preferences) {
    autoRecoveryEnabled_ = preferences.enabled;
    if (!project_->recoveryTimer_) return;
    project_->recoveryTimer_->stop();
    const int minutes = War3Map::Agent::IsRecoveryIntervalValid(preferences.intervalMinutes)
        ? preferences.intervalMinutes : 5;
    project_->recoveryTimer_->setInterval(minutes * 60 * 1000);
    if (autoRecoveryEnabled_ && (project_->HasUnsavedMapChanges()
        || (triggersModule_ && triggersModule_->HasPendingCodeDraft()))) ScheduleRecovery();
}
void MainWindow::WriteRecovery() {
    if (!autoRecoveryEnabled_ || writingRecovery_ || project_->projectRoot_.empty()) return;
    if (project_->savingMap_ || project_->HasPendingTerrainCommit()) {
        project_->recoveryTimer_->start(); // 保存或待提交地形期间不写恢复点，稍后重试
        return;
    }
    // 提交待应用草稿会同步触发编辑通知；恢复本身不排重复的下一份快照。
    writingRecovery_ = true;
    recoveryObsolete_ = false;
    bool startupHandedOff = false;
    // 只防启动前准备异常留下latch；运行后的任务仍由原完成/退出链拥有。
    const auto resetUnpublished = qScopeGuard([this, &startupHandedOff] {
        if (!startupHandedOff) { writingRecovery_ = false; recoveryRequested_ = false; }
    });
    const auto retry = [this] {
        writingRecovery_ = false;
        recoveryRequested_ = false;
        if (startupMode_ == StartupMode::Normal && autoRecoveryEnabled_ && project_->recoveryTimer_)
            project_->recoveryTimer_->start();
    };
    if ((settingsModule_->HasPendingDraft() && !settingsModule_->ApplyDraft())
        || (soundsModule_->HasPendingDraft() && !soundsModule_->ApplyPendingDraft())
        || !triggersModule_->CommitPendingEdits()) { retry(); return; }
    if (!project_->HasUnsavedMapChanges()) { writingRecovery_ = false; recoveryRequested_ = false; return; }
    if (!QDir().mkpath(War3Map::QtProject::RecoveryFolder())) { retry(); return; }
    auto target = project_->recoveryPath_;
    std::optional<std::string> expected;
    if (!target.empty() && !project_->recoveryFileSha256_.empty()) expected = project_->recoveryFileSha256_;
    // 没有本会话可信回执的既存文件不能覆盖，写过的那份被别人清掉了就另起一份；SHA 的核验由 Store 在工作线程执行。
    if (target.empty() || expected.has_value() != QFileInfo::exists(Path(target))) {
        const auto map = project_->AuthorMapPath();
        target = War3Map::QtProject::NewRecoveryPoint(map.empty() ? project_->projectRoot_ : map);
        expected.reset();
    }
    auto prepared = [&] {
        // 界面线程上取快照：大图上若慢，运行日志和卡顿记录会写明是这一步。
        War3Map::RunLog::SlowScope slow("恢复副本：准备快照");
        return project_->PrepareProjectSave(target, true, expected);
    }();
    if (!prepared.Succeeded() || !prepared.value) {
        project_->AddDiagnostics(prepared.diagnostics); retry(); return;
    }
    std::shared_ptr<War3Map::QtProject::ProjectSaveJob> job;
    std::unique_ptr<QThread> workerOwner;
    QThread* worker = nullptr;
    std::array<QMetaObject::Connection, 4> ownedConnections{};
    std::size_t connectionCount = 0;
    bool startAttempted = false;
    try {
        job = std::shared_ptr<War3Map::QtProject::ProjectSaveJob>(std::move(*prepared.value));
        const auto cleanup = std::make_shared<Status>(Status::Ok());
        const auto handled = std::make_shared<bool>(false); // 仅在界面线程读写。
        const auto quitWaiting = std::make_shared<bool>(false);
        const QPointer<MainWindow> window(this);
        const auto startupStage = [this](int stage) {
            if (startupMode_ == StartupMode::HeadlessProbe && recoveryStartupStageHook_)
                recoveryStartupStageHook_(stage); // 自有回归只注入启动前异常，不运行作者代码。
        };
        startupStage(1);
        workerOwner.reset(QThread::create([job, cleanup] {
#ifdef _WIN32
            const bool backgroundMode = SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != FALSE;
            const auto restorePriority = qScopeGuard([backgroundMode] {
                if (backgroundMode) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
            });
#endif
            War3Map::QtProject::EditorProject::RunProjectSave(*job);
            if (job->Outcome().Succeeded() && job->ExpectedTargetSha256()) {
                try { *cleanup = War3Map::QtProject::CleanupConfirmedRecoveryBackup(
                    *job->Outcome().value, *job->ExpectedTargetSha256()); }
                catch (...) { *cleanup = Status::Failure("恢复", "RECOVERY_BACKUP_KEPT", "恢复已写出，上一恢复点因清理异常而保留。"); }
            }
        }));
        if (!workerOwner) throw std::runtime_error("Recovery worker allocation failed");
        worker = workerOwner.get();
        const auto keepConnection = [&](QMetaObject::Connection connection) {
            if (!connection || connectionCount >= ownedConnections.size()) {
                QObject::disconnect(connection);
                throw std::runtime_error("Recovery worker connection failed");
            }
            ownedConnections[connectionCount++] = connection;
            return connection;
        };
        const auto finish = [window, worker, job, cleanup, handled, target] {
            if (*handled) return;
            *handled = true;
            if (!window) return;
            bool changed = true;
            bool succeeded = false;
            const auto settle = qScopeGuard([&] {
                if (!window) return;
                if (window->recoveryWorker_ == worker) window->recoveryWorker_ = nullptr;
                if (window->recoveryJob_ == job) window->recoveryJob_.reset();
                window->writingRecovery_ = false;
                window->recoveryRequested_ = false;
                // 失败采用完整周期重试；持续编辑不使正在写出的冻结修订失效。
                if ((changed || !succeeded) && window->autoRecoveryEnabled_)
                    try { window->ScheduleRecovery(); } catch (...) {}
            });
            try {
                changed = window->project_->editRevision_.Generation() != job->Generation()
                    || window->project_->editRevision_.Revision() != job->Revision()
                    || window->project_->editRevision_.Current() != job->Scopes()
                    || window->recoveryRequested_;
                const auto written = window->project_->CommitProjectSave(*job);
                if (std::exchange(window->recoveryObsolete_, false)) {
                    // 写的时候已经存好或者换了图；没写成的话，这里是上一个
                    if (window->project_->restoredRecoveryPath_ != target) QFile::remove(Path(target));
                    if (window->project_->recoveryPath_ == target) {
                        window->project_->recoveryPath_.clear();
                        window->project_->recoveryFileSha256_.clear();
                    }
                    succeeded = true;
                    return;
                }
                if (job->Cancelled()) {
                    auto diagnostics = written.diagnostics;
                    QString retainedPath;
                    for (auto& diagnostic : diagnostics) {
                        if (diagnostic.code == "PROJECT_CANDIDATE_RETAINED") {
                            diagnostic.severity = DiagnosticSeverity::Warning;
                            if (diagnostic.origin) retainedPath = Path(diagnostic.origin->source);
                        } else if (diagnostic.code == War3Map::kProjectSaveCancelledCode) {
                            diagnostic.severity = DiagnosticSeverity::Info;
                        }
                    }
                    window->project_->AddDiagnostics(diagnostics);
                    window->statusBar()->showMessage(retainedPath.isEmpty()
                        ? tr("已取消本次恢复写入 · 上一份恢复点保留")
                        : tr("已取消本次恢复写入 · 上一份恢复点保留；临时候选保留：%1").arg(retainedPath), 8000);
                    return;
                }
                window->project_->AddDiagnostics(written.diagnostics);
                if (written.Succeeded()) {
                    window->project_->recoveryPath_ = written.value->path;
                    window->project_->recoveryFileSha256_ = written.value->sha256;
                    QSettings{}.setValue("project/latestRecovery", Path(written.value->path));
                    window->statusBar()->showMessage(tr("已保存恢复点"), 5000);
                    succeeded = true;
                }
                for (auto diagnostic : cleanup->diagnostics) {
                    diagnostic.severity = DiagnosticSeverity::Warning;
                    window->project_->AddDiagnostics({diagnostic});
                }
            } catch (...) {
                try { window->AddDiagnostic(tr("警告"), tr("恢复"), tr("RECOVERY_RECEIPT_FAILED"),
                    tr("恢复回执发布异常，当前编辑仍保留；已写文件可从恢复目录核对")); } catch (...) {}
            }
        };
        keepConnection(connect(worker, &QThread::finished, QCoreApplication::instance(), finish));
        keepConnection(connect(worker, &QThread::finished, worker, &QObject::deleteLater));
        startupStage(2);
        const QPointer<QThread> ownedWorker(worker);
        const auto quitting = keepConnection(connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
            QCoreApplication::instance(), [window, ownedWorker, job, finish, quitWaiting] {
                if (*quitWaiting || (window && window->recoveryExitWaiting_)) return;
                *quitWaiting = true;
                if (window) window->recoveryExitWaiting_ = true;
                const auto settleWait = qScopeGuard([&] {
                    *quitWaiting = false;
                    if (window) window->recoveryExitWaiting_ = false;
                });
                if (window && ownedWorker) {
                    (void)War3Map::QtApp::WaitForRecoveryExit(ownedWorker, [job] { return job->RequestCancellation(); }, window, false);
                }
                if (ownedWorker) ownedWorker->wait();
                finish();
            }));
        keepConnection(connect(worker, &QThread::finished, QCoreApplication::instance(), [quitting] { QObject::disconnect(quitting); }));
        QTimer::singleShot(5000, worker, [window, worker, job, finish, quitting] {
            if (worker->isRunning() || job->Completed()) return;
            if (!window) { QObject::disconnect(quitting); worker->deleteLater(); return; }
            if (!window->project_->CancelPreparedProjectSave(*job).Succeeded()) return;
            QObject::disconnect(quitting);
            finish();
            worker->deleteLater();
        });
        startupStage(3);
        // 所有可失败分配/接线先完成，只有就绪任务才发布到当前窗口。
        recoveryRequested_ = false;
        recoveryWorker_ = worker;
        recoveryJob_ = job;
        startupHandedOff = true;
        startAttempted = true;
        (void)workerOwner.release(); // start可能已被OS接受，后续异常不得删除活线程。
        worker->start(QThread::LowPriority);
        if (worker->isFinished() && !job->Completed()
            && project_->CancelPreparedProjectSave(*job).Succeeded()) {
            QObject::disconnect(quitting);
            finish();
            worker->deleteLater();
        }
    } catch (...) {
        if (startAttempted) {
            // 完成/退出/5秒Prepared确认连接均已就绪；保活原任务，不能强杀或虚报取消。
            try { AddDiagnostic(tr("警告"), tr("恢复"), tr("RECOVERY_WORKER_START_RECEIPT_FAILED"),
                tr("后台恢复启动回执发生异常，请等待任务完成，当前编辑仍保留")); } catch (...) {}
            return;
        }
        for (std::size_t index = 0; index < connectionCount; ++index)
            QObject::disconnect(ownedConnections[index]);
        auto* pending = job ? job.get() : prepared.value->get();
        if (pending) try { (void)project_->CancelPreparedProjectSave(*pending); } catch (...) {}
        if (recoveryWorker_ == worker) recoveryWorker_ = nullptr;
        if (recoveryJob_ == job) recoveryJob_.reset();
        workerOwner.reset(); // 只释放本次从未启动的线程，同时回收其singleShot。
        try { retry(); } catch (...) { writingRecovery_ = false; recoveryRequested_ = false; }
        try { AddDiagnostic(tr("警告"), tr("恢复"), tr("RECOVERY_WORKER_START_FAILED"),
            tr("未能启动后台恢复，当前编辑与上一恢复点保留")); } catch (...) {}
    }
}
// 这次编辑写下的恢复点：存好了、关掉了、换了图，都用不着了。留着的话一次一个，每个都和地图一样大，下次启动还会提示去恢复旧的。
// 打开时恢复的那一个要等存好了才删：没存就关掉的，下次还能再恢复。
void MainWindow::DropRecoveryPoints() {
    const auto drop = [](std::filesystem::path& point) { if (!point.empty()) QFile::remove(Path(std::exchange(point, {}))); };
    if (EditsSaved()) drop(project_->restoredRecoveryPath_);
    if (writingRecovery_) { recoveryObsolete_ = true; return; }
    drop(project_->recoveryPath_);
    project_->recoveryFileSha256_.clear();
}
bool MainWindow::EditsSaved() const {
    return project_->editTrackingReady_ && !project_->editTrackingFailed_ && !settingsModule_->HasPendingDraft()
        && !soundsModule_->HasPendingDraft() && !triggersModule_->HasPendingCodeDraft()
        && !project_->editRevision_.IsDirty(project_->projectFilePath_.empty() ? War3Map::EditSaveTarget::Map : War3Map::EditSaveTarget::Project);
}
bool MainWindow::WaitForRecoveryExit() {
    if (!writingRecovery_ || !recoveryWorker_) return true;
    if (recoveryExitWaiting_) return false;
    recoveryExitWaiting_ = true;
    const QPointer<MainWindow> window(this);
    const auto settleWait = qScopeGuard([window] { if (window) window->recoveryExitWaiting_ = false; });
    const auto job = recoveryJob_;
    return War3Map::QtApp::WaitForRecoveryExit(recoveryWorker_, [job] {
        return job && job->RequestCancellation();
    }, this);
}
void MainWindow::RestoreRecovery() {
    const auto latest = QSettings{}.value("project/latestRecovery").toString();
    const auto path = QFileDialog::getOpenFileName(this, tr("恢复编辑"),
        QFileInfo::exists(latest) ? latest : War3Map::QtProject::RecoveryFolder(), tr("Audastra 恢复工程 (*.forge)"));
    if (!path.isEmpty()) OpenEditorProjectPath(std::filesystem::path(path.toStdWString()));
}

void MainWindow::CheckGameBuild() {
    if (!project_->triggerDocument_ || !project_->uiCatalog_) {
        AddDiagnostic(tr("错误"), tr("构建"), tr("BUILD_TRIGGER_INPUT_MISSING"), tr("未载入触发器文档及匹配定义，无法重建地图脚本"));
    } else {
        const auto result = Trigger::ScriptBuildService::CheckGameBuild(*project_->triggerDocument_, *project_->uiCatalog_, Trigger::ScriptBackend::Jass, project_->mapDocument_.get());
        for (const auto& diagnostic : result.diagnostics)
            AddDiagnostic(diagnostic.severity == DiagnosticSeverity::Error ? tr("错误") : tr("警告"), tr("构建"), ProjectText(diagnostic.code), ProjectText(diagnostic.message));
    }
    if (auto* dock = findChild<QDockWidget*>("diagnosticsDock")) dock->show();
    statusBar()->showMessage(tr("构建未产出地图"), 8000);
}
void MainWindow::ShowCapabilities() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("功能状态")); dialog.resize(1020, 520);
    auto* layout = new QVBoxLayout(&dialog);
    auto* table = new QTableWidget(static_cast<int>(CapabilityRegistry::Modules().size()), 8);
    table->setHorizontalHeaderLabels({tr("模块"), tr("读取"), tr("编辑"), tr("往返"), tr("编译"), tr("原版验收"), tr("运行验收"), tr("待完成")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->verticalHeader()->hide();
    const auto state = [](CapabilityLevel level) { return level == CapabilityLevel::Supported ? QObject::tr("已支持") : level == CapabilityLevel::Partial ? QObject::tr("部分") : QObject::tr("未接通"); };
    int row = 0;
    for (const auto& module : CapabilityRegistry::Modules()) {
        const QStringList values{ProjectText(module.name), state(module.read), state(module.edit), state(module.roundtrip), state(module.compile), tr("未验收"), tr("未验收"), ProjectText(module.remaining)};
        for (int col = 0; col < values.size(); ++col) table->setItem(row, col, new QTableWidgetItem(values[col]));
        ++row;
    }
    table->resizeColumnsToContents(); table->horizontalHeader()->setStretchLastSection(true); layout->addWidget(table);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setText(tr("关闭"));
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons); dialog.exec();
}
