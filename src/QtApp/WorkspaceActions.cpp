#include "MainWindow.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"
#include "AppHelpers.h"
#include "../QtCommon/DiagnosticTimings.h"
#include "../QtCommon/OwnedWork.h"
#include "../QtCommon/TemporaryFolders.h"
#include "AssetsModule.h"
#include "ObjectModule.h"
#include "TriggerModule.h"
#include "VariablesModule.h"
#include <QTemporaryDir>
#include "TriggerCommands.h"
#include "ProjectObjectCatalog.h"
#include "PreparedTriggerLoad.h"
#include "War3MapCore/Parallel.h"
#include <future>

#include "War3MapCore/CompatibilityProfile.h"
#include "War3MapCore/EditorSession.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/VerifiedFile.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerEditing.h"
#include "War3MapCore/Trigger/TriggerPresentation.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/Workspace.h"
#include "Icons/IconProvider.h"
#include "Widgets/LoadingCard.h"

#include <QAbstractItemView>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QScopeGuard>
#include <QShortcut>
#include <QSizePolicy>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QSortFilterProxyModel>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QTextDocument>
#include <QIcon>
#include <QPixmap>
#include <QToolBar>
#include <QTreeView>
#include <QUndoStack>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <future>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>

// 工作区生命周期：打开展开目录 / 地图归档、另存编辑副本、结构验证与旁路候选导出。

using namespace AppDetail;

namespace {
bool WithinOwnedTemporaryRoot(const std::filesystem::path& input, const QTemporaryDir* owner) {
    if (!owner || !owner->isValid()) return false;
    const auto root = QDir::cleanPath(QFileInfo(owner->path()).canonicalFilePath());
    const auto actual = QDir::cleanPath(QFileInfo(QString::fromStdWString(input.wstring())).canonicalFilePath());
    if (root.isEmpty() || actual.isEmpty() || root == QStringLiteral(".") || actual == QStringLiteral(".")) return false;
#ifdef _WIN32
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    return actual.compare(root, sensitivity) == 0 || actual.startsWith(root + QLatin1Char('/'), sensitivity);
}

// 打开地图的进度阶段；前三段在工作线程，后面在界面线程。
// 名字带 Stage 前缀：MainWindow 自己有 LoadMapData 等成员函数，成员函数里不加前缀会被当成成员。
enum OpenStage : int { StageReadArchive, StageExtractData, StageParseObjects, StageLoadTriggers, StageLoadMapData, StagePrepareViews, StageCount };

QStringList OpenStageNames() {
    return {QObject::tr("读取地图文件"), QObject::tr("提取地图数据"), QObject::tr("解析物体数据"),
        QObject::tr("载入触发器"), QObject::tr("载入地形与单位"), QObject::tr("准备编辑界面")};
}
}

void MainWindow::SetOpenStage(int stage) {
    if (openProgress_) openProgress_->SetStage(stage);
}

// 提取目录是编辑投影；模块收到数据就绪通知前，必须先绑定真实归档身份和基线。
struct MainWindow::ArchiveOpenBinding {
    std::filesystem::path sourcePath;
    std::unique_ptr<War3Map::MapArchiveSession> session;
    std::shared_ptr<const War3Map::MpqWorkspace> readOnly;
    std::array<std::unique_ptr<War3Map::ObjectData::NativeObjectDocument>, 7> nativeBaselines;
    std::unique_ptr<QTemporaryDir> workspace;
    War3Map::QtProject::PreparedProjectObjectCatalog catalog;
    // 工作线程写出 LNI 投影时顺手用同一份字节解析好；界面线程直接装上，不再读盘重解析。
    std::array<std::optional<War3Map::CodecParseResult>, 7> lniParsed;
    // 工作线程写完展开目录后做好的目录快照，以及预先读好的触发器；界面线程直接装上。
    std::optional<War3Map::Result<War3Map::DirectoryWorkspace>> directory;
    std::unique_ptr<War3Map::QtProject::PreparedTriggerLoad> triggers;
};

void MainWindow::OpenWorkspace() {
    const QString selected = QFileDialog::getExistingDirectory(
        this,
        tr("选择展开地图目录"),
        project_->projectRoot_.empty()
            ? QString{}
            : QString::fromStdWString(project_->projectRoot_.wstring()),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (selected.isEmpty()) {
        return;
    }

    (void)OpenWorkspacePath(std::filesystem::path(selected.toStdWString()));
}

void MainWindow::OpenMapArchive() {
    const QString selected = QFileDialog::getOpenFileName(
        this,
        tr("打开 Warcraft III 地图"),
        project_->projectRoot_.empty()
            ? QString{}
            : QString::fromStdWString(project_->projectRoot_.wstring()),
        tr("Warcraft III 地图与战役 (*.w3x *.w3m *.w3n);;所有文件 (*.*)"));
    if (selected.isEmpty()) {
        return;
    }
    (void)OpenUserMapArchivePath(std::filesystem::path(selected.toStdWString()));
}

bool MainWindow::OpenUserMapArchivePath(const std::filesystem::path& archivePath) {
    if (QString::fromStdWString(archivePath.extension().wstring()).compare(".w3n", Qt::CaseInsensitive) == 0)
        return OpenCampaignPath(archivePath);
    const QPointer<MainWindow> liveWindow(this);
    const QPointer<War3Map::QtProject::EditorProject> liveProject(project_.get());
    const bool opened = OpenMapArchivePath(archivePath);
    if (!liveWindow || !liveProject || liveWindow->project_.get() != liveProject.data()) return false;
    if (opened && startupMode_ == StartupMode::Normal) RecordUserMap(archivePath);
    return opened;
}

MainWindow::FileWorkHold::FileWorkHold(MainWindow* window) : window_(window) {
    window->setCursor(Qt::WaitCursor);
    window->project_->savingMap_ = true;
}

void MainWindow::FileWorkHold::Release() {
    if (!window_) return;
    window_->project_->savingMap_ = false;
    window_->unsetCursor();
    window_.clear();
}

bool MainWindow::OpenMapArchivePath(const std::filesystem::path& archivePath, const QString& shownName) {
    OpenNotice openNotice(this);
    ++project_->mapOpening_;
    const QPointer<War3Map::QtProject::EditorProject> openingProject(project_.get());
    const auto openingGuard = qScopeGuard([openingProject] { if (openingProject) --openingProject->mapOpening_; });
    War3Map::QtCommon::DiagnosticTimingScope totalTiming("open-total");
    std::error_code sizeError;
    const auto archiveSize = std::filesystem::file_size(archivePath, sizeError);
    War3Map::RunLog::Scope runLog("打开", War3Map::IO::PathUtf8(archivePath)
        + (sizeError ? std::string("（无法读取大小）") : "（" + std::to_string(archiveSize) + " 字节）"));
    if (QString::fromStdWString(archivePath.extension().wstring()).compare(".w3n", Qt::CaseInsensitive) == 0)
        return OpenCampaignPath(archivePath);
    if (project_->savingMap_ || changesChecking_) {
        statusBar()->showMessage(tr("保存或检查进行中，完成后再打开地图"), 5000);
        return false;
    }
    if (WithinOwnedTemporaryRoot(archivePath, project_->mapWorkspace_.get())
        || WithinOwnedTemporaryRoot(archivePath, project_->restoredFiles_.get())) {
        AddDiagnostic(tr("错误"), tr("地图"), tr("MAP_MANAGED_SOURCE_REOPEN"),
            tr("此文件属于当前会话的临时工作目录。请打开原地图或工程文件；当前编辑保持不变。"));
        return false;
    }
    const QPointer<MainWindow> intakeWindow(this);
    FileWorkHold hold(this);
    // 进度卡只在窗口可见时出现；打开很快（不到 0.2 秒）时不出现。
    std::unique_ptr<War3Map::UiKit::LoadingCard> progressCard;
    if (isVisible()) {
        progressCard = std::make_unique<War3Map::UiKit::LoadingCard>(this,
            (mapReload_ == MapReload::None ? tr("正在打开 %1") : tr("正在重新载入 %1"))
                .arg(shownName.isEmpty() ? QString::fromStdWString(archivePath.filename().wstring()) : shownName), OpenStageNames());
        openProgress_ = progressCard.get();
    }
    const auto progressGuard = qScopeGuard([intakeWindow] {
        if (intakeWindow) intakeWindow->openProgress_ = nullptr;
    });
    const auto stageSink = progressCard ? progressCard->StageSink() : std::make_shared<std::atomic<int>>(0);
    War3Map::QtCommon::OwnedWorkScope ownedWork(true);
    // 触发器目录只依赖数据根：在界面线程读好启用设置，工作线程一开始就和读地图同时载入。
    // 展开目录自带 ui/config 时数据根不同，界面线程会当场重读（见 LoadTriggers）。
    const auto triggerUiRoot = War3Map::QtProject::EditorProject::HasUiCatalogConfig(project_->uiDataRoot_)
        ? project_->uiDataRoot_ : project_->GameUiRoot();
    auto triggerSettings = triggerUiRoot.empty() ? War3Map::UiLibrary::GlobalSettings{}
        : War3Map::QtProject::EditorProject::ReadUiLibrarySettings(triggerUiRoot);
    struct Intake {
        ArchiveOpenBinding binding;
        std::vector<War3Map::Diagnostic> diagnostics;
        bool ready = false;
    };
    // 文件路径按值捕获；归档、投影、物编和诊断全部由worker创建并独占。
    // 这里不读取project、控件或设置；join后才装回UI。
    auto intake = War3Map::QtCommon::RunOwnedWork([archivePath, gameRoot = project_->war3GameRoot_,
        strings = project_->CurrentWorldEditStrings(), prepareCatalog = !project_->campaignScope_, stageSink,
        triggerUiRoot, triggerSettings = std::move(triggerSettings)]() mutable -> Intake {
        Intake result;
        std::future<War3Map::QtProject::PreparedTriggerLoad> triggerCatalog;
        if (!triggerUiRoot.empty())
            triggerCatalog = std::async(std::launch::async, [triggerUiRoot, strings, settings = std::move(triggerSettings)]() mutable {
                War3Map::QtCommon::DiagnosticTimingScope timing("open-trigger-catalog");
                return War3Map::QtProject::PrepareTriggerCatalog(triggerUiRoot, strings, std::move(settings), {});
            });
        // 提前返回时也要等后台任务结束，它只用自己按值拿到的数据。
        const auto waitTriggerCatalog = qScopeGuard([&triggerCatalog] { if (triggerCatalog.valid()) triggerCatalog.wait(); });
        War3Map::QtCommon::DiagnosticTimingScope snapshotTiming("open-archive-snapshot");
        War3Map::MapArchiveSession::OpenObserver observer;
        if (War3Map::QtCommon::DiagnosticTimingsEnabled())
            observer = [](std::string_view event) { War3Map::QtCommon::DiagnosticTimingEvent(event); };
        // 整份读进内存，以后图里的文件都从内存取，不占着地图：别的编辑器照常存得进去。
        auto snapshot = War3Map::MapArchiveSession::OpenForEditing(archivePath, observer);
        snapshotTiming.Finish();
        std::optional<War3Map::MpqWorkspace> readOnly; // 建不了会话的图只能看
        const auto openReadOnly = [&]() -> bool {
            War3Map::QtCommon::DiagnosticTimingScope workspaceTiming("open-readonly-workspace");
            auto opened = War3Map::MpqWorkspace::OpenReadOnly(archivePath);
            if (opened.Succeeded() && opened.value) { readOnly.emplace(std::move(*opened.value)); return true; }
            result.diagnostics = std::move(opened.diagnostics);
            for (auto& diagnostic : result.diagnostics) diagnostic.severity = War3Map::DiagnosticSeverity::Error;
            result.diagnostics.push_back({War3Map::DiagnosticSeverity::Error, "地图", "MPQ_OPEN_FAILED",
                "无法解析地图归档，可能不是有效的 w3x/w3m。"});
            return false;
        };
        if (snapshot.Succeeded() && snapshot.value) {
            War3Map::QtProject::EditorProject::RememberDisplayMembers(*snapshot.value);
        } else if (std::ranges::any_of(snapshot.diagnostics, [](const auto& item) { return item.code == "SOURCE_BEING_WRITTEN"; })) {
            // 别的程序正在写：不是图有问题，不能当成只能看的打开。
            result.diagnostics = std::move(snapshot.diagnostics);
            return result;
        } else if (!openReadOnly()) return result;

        // 源归档只读：提取到临时工作目录后走标准目录管线。
        auto workspace = std::make_unique<QTemporaryDir>(War3Map::QtCommon::TemporaryFolderTemplate(War3Map::QtCommon::kMapFolderPrefix));
        if (!workspace->isValid()) {
            result.diagnostics.push_back({War3Map::DiagnosticSeverity::Error, "地图", "MAP_WORKSPACE_CREATE_FAILED",
                "无法创建独立地图工作目录，当前编辑保持不变：" + workspace->errorString().toStdString()});
            return result;
        }
        const std::filesystem::path workDir(workspace->path().toStdWString());
        stageSink->store(StageExtractData, std::memory_order_relaxed);
        War3Map::QtCommon::DiagnosticTimingScope extractTiming("open-extract-map-data");
        auto extractStatus = readOnly ? readOnly->ExtractMapData(workDir)
            : War3Map::MpqWorkspace::ExtractMapData(*snapshot.value, workDir);
        if (!readOnly && !extractStatus.Succeeded()) {
            // 清单里没写的文件读不出来：改了会盖掉它，所以只能看。
            snapshot = {std::nullopt, std::move(extractStatus.diagnostics)};
            if (!openReadOnly()) return result;
            extractStatus = readOnly->ExtractMapData(workDir);
        }
        extractTiming.Finish();
        if (!extractStatus.Succeeded()) {
            result.diagnostics = extractStatus.diagnostics;
            return result;
        }

        stageSink->store(StageParseObjects, std::memory_order_relaxed);
        War3Map::QtCommon::DiagnosticTimingScope objectsTiming("open-native-objects");
        // 将提取的 native 物体文件转换为 LNI 工作格式，供物体编辑器消费。
        // 同时保留 native 基线文档：另存为时把 LNI 编辑差异回灌写回。
        // 触发器：WTG/WCT 在这里按顺序读好（不与下面的物编目录准备同时用会话），解析放到后台，和物编、目录快照同时进行。
        std::future<std::unique_ptr<War3Map::QtProject::PreparedTriggerLoad>> triggerParse;
        if (triggerCatalog.valid() && !War3Map::QtProject::EditorProject::HasUiCatalogConfig(workDir)) {
            auto triggerSource = War3Map::QtProject::EditorProject::ReadArchiveTriggerSource(workDir,
                readOnly ? nullptr : &*snapshot.value, readOnly ? &*readOnly : nullptr);
            triggerParse = std::async(std::launch::async, [&triggerCatalog, source = std::move(triggerSource)]() mutable {
                auto prepared = std::make_unique<War3Map::QtProject::PreparedTriggerLoad>(triggerCatalog.get());
                War3Map::QtCommon::DiagnosticTimingScope timing("open-trigger-parse");
                War3Map::QtProject::PrepareTriggerParse(*prepared, std::move(source));
                return prepared;
            });
        }
        const auto waitTriggerParse = qScopeGuard([&triggerParse] { if (triggerParse.valid()) triggerParse.wait(); });

        // 七类物编彼此独立：分给全部硬件线程，诊断仍按类别顺序汇总。
        std::array<std::vector<War3Map::Diagnostic>, 7> typeDiagnostics;
        std::array<std::unique_ptr<War3Map::ObjectData::NativeObjectDocument>, 7> nativeBaselines;
        std::array<std::optional<War3Map::CodecParseResult>, 7> lniParsed;
        {
            std::error_code directoryError;
            std::filesystem::create_directories(workDir / "table", directoryError);
        }
        War3Map::ParallelForIndex(kObjectTypes.size(), [&](std::size_t index) {
            const auto type = kObjectTypes[index];
            auto& diagnostics = typeDiagnostics[index];
            const std::filesystem::path nativePath =
                workDir / "map" / std::string(War3Map::ObjectData::NativeFileName(type));
            std::error_code fileError;
            if (!std::filesystem::is_regular_file(nativePath, fileError) || fileError) {
                return;
            }
            const std::vector<std::byte> nativeBytes = ReadBytes(nativePath);
            // 解析 native 并保留基线文档。
            War3Map::ObjectData::NativeObjectCodec nativeCodec(type);
            auto nativeParsed = nativeCodec.Parse(nativeBytes);
            diagnostics.insert(diagnostics.end(), nativeParsed.diagnostics.begin(), nativeParsed.diagnostics.end());
            if (!nativeParsed.Succeeded() || nativeParsed.document == nullptr) {
                return;
            }
            auto* nativeDoc = dynamic_cast<War3Map::ObjectData::NativeObjectDocument*>(
                nativeParsed.document.get());
            if (nativeDoc == nullptr) {
                return;
            }
            nativeParsed.document.release();
            nativeBaselines[index].reset(nativeDoc);
            // 渲染为 LNI 写入工作区 table/。
            auto rendered = War3Map::ObjectData::RenderObjectRecordsToLni(
                type, nativeBaselines[index]->Objects());
            diagnostics.insert(diagnostics.end(), rendered.diagnostics.begin(), rendered.diagnostics.end());
            if (!rendered.Succeeded() || !rendered.value.has_value()) {
                return;
            }
            const std::filesystem::path lniPath =
                workDir / "table" / std::string(War3Map::ObjectData::LniFileName(type));
            std::filesystem::create_directories(lniPath.parent_path(), fileError);
            std::ofstream lniOut(lniPath, std::ios::binary);
            if (lniOut) {
                lniOut.write(
                    reinterpret_cast<const char*>(rendered.value->data()),
                    static_cast<std::streamsize>(rendered.value->size()));
                lniOut.close();
                // 只有写盘成功才预解析：写失败时界面线程照旧读盘并报告缺文件。
                if (!lniOut.fail()) lniParsed[index] = War3Map::ObjectData::LniObjectCodec(type).Parse(*rendered.value);
            }
        });
        std::vector<War3Map::Diagnostic> importDiagnostics;
        for (auto& diagnostics : typeDiagnostics)
            importDiagnostics.insert(importDiagnostics.end(), diagnostics.begin(), diagnostics.end());

        objectsTiming.Finish();
        ArchiveOpenBinding binding{archivePath, {}, {}, std::move(nativeBaselines), std::move(workspace)};
        binding.lniParsed = std::move(lniParsed);
        // 展开目录到这里已全部写完（LNI 投影在上面）：快照（逐文件散列，多线程）也在工作线程里做。
        {
            War3Map::QtCommon::DiagnosticTimingScope directoryTiming("open-directory-snapshot");
            binding.directory.emplace(War3Map::DirectoryWorkspace::Open(workDir));
        }
        if (!readOnly)
            binding.session = std::make_unique<War3Map::MapArchiveSession>(std::move(*snapshot.value));
        else {
            binding.readOnly = std::make_shared<const War3Map::MpqWorkspace>(std::move(*readOnly));
            // 里面的文件认不全（例如没有文件清单）：能看能改，但存不了也测不了。打开时就说，不等改完保存才发现。
            const auto reason = std::ranges::find(snapshot.diagnostics, War3Map::DiagnosticSeverity::Error, &War3Map::Diagnostic::severity);
            if (reason != snapshot.diagnostics.end()) {
                std::erase_if(extractStatus.diagnostics, [&](const auto& item) { return item.message == reason->message; }); // 同一个文件不说两遍
                reason->message = "这张图只能看，不能保存，也不能测试：" + reason->message;
            }
        }
        if (binding.session && prepareCatalog)
            binding.catalog = War3Map::QtProject::PrepareProjectObjectCatalog(*binding.session, gameRoot, strings);
        else if (binding.readOnly && prepareCatalog)
            binding.catalog = War3Map::QtProject::PrepareProjectObjectCatalog(*binding.readOnly, gameRoot, strings);
        if (triggerParse.valid()) {
            War3Map::QtCommon::DiagnosticTimingScope triggerWait("open-trigger-wait");
            binding.triggers = triggerParse.get();
        }
        result.binding = std::move(binding);
        result.diagnostics = std::move(snapshot.diagnostics);
        result.diagnostics.insert(result.diagnostics.end(), extractStatus.diagnostics.begin(), extractStatus.diagnostics.end());
        result.diagnostics.insert(result.diagnostics.end(), importDiagnostics.begin(), importDiagnostics.end());
        result.ready = true;
        return result;
    });
    if (!intakeWindow) return false;
    hold.Release();
    if (!intake.ready) {
        project_->AddDiagnostics(intake.diagnostics);
        return false;
    }
    auto& binding = intake.binding;
    const std::filesystem::path workDir(binding.workspace->path().toStdWString());
    const QPointer<MainWindow> liveWindow(this);
    const QPointer<War3Map::QtProject::EditorProject> liveProject(project_.get());
    War3Map::QtCommon::DiagnosticTimingScope bindTiming("open-bind-workspace");
    const bool openedOk = OpenWorkspacePathImpl(workDir, &binding);
    bindTiming.Finish();
    War3Map::QtCommon::DiagnosticTimingScope refreshTiming("open-final-refresh");
    if (!liveWindow || !liveProject || liveWindow->project_.get() != liveProject.data()) return false;
    if (openedOk) {
        SetProjectTitle(QString::fromStdWString(archivePath.filename().wstring()),
            QString::fromStdWString(archivePath.wstring()));
        {
            War3Map::QtCommon::DiagnosticTimingScope step("open-final-icons");
            objectsModule_->RefreshIcons();
            objectsModule_->EnsureObjectReferenceEntries();
        }
        {
            War3Map::QtCommon::DiagnosticTimingScope step("open-final-imports");
            project_->NotifyImportsChanged();
            UpdateExportAvailability();
        }
        {
            War3Map::QtCommon::DiagnosticTimingScope step("open-final-watch");
            RefreshProjectWatch();
        }
        if (!liveWindow || !liveProject || liveWindow->project_.get() != liveProject.data()) return false;
        War3Map::QtCommon::DiagnosticTimingScope trackingTiming("open-final-edit-tracking");
        ResetEditTracking();
        if (!liveWindow || !liveProject || liveWindow->project_.get() != liveProject.data()) return false;
    }

    // OpenWorkspacePath 会清空诊断，因此提取/导入诊断在其后追加。
    if (openedOk && project_->archiveSession_ && project_->archiveSession_->HasOpaqueMembers()) {
        const auto& session = *project_->archiveSession_;
        // 清单里连地图自己的文件都没写：改了存不回去，打开时就说。
        const bool viewOnly = !session.HasMember("war3map.w3i") && !session.OpenedDirectoryLacks("war3map.w3i");
        AddDiagnostic(viewOnly ? tr("错误") : tr("信息"), tr("地图文件"), tr("MPQ_OPAQUE_MEMBERS_PRESERVED"),
            (viewOnly ? tr("这张图只能看，改了存不回去：图里的文件清单没有写地图自己的文件，多半是做过保护。一共有 %1 个文件认不出名字。")
                : tr("有 %1 个文件认不出名字（文件清单里没写，或者名字用的是旧的中文编码），保存时原样留着。"))
                .arg(session.OpaqueMemberCount()));
    }
    for (const auto& diagnostic : intake.diagnostics)
        AddDiagnostic(DiagnosticLevel(diagnostic.severity), Utf8(diagnostic.subsystem), Utf8(diagnostic.code), Utf8(diagnostic.message));
    if (openedOk) {
        runLog.Succeeded();
        statusBar()->showMessage(
            tr("已打开 %1").arg(QString::fromStdWString(archivePath.filename().wstring())),
            8000);
    } else {
        runLog.Failed("详见诊断");
    }
    return openedOk;
}

void MainWindow::SaveAsMap() {
    if (project_->sourceArchivePath_.empty()) {
        QMessageBox::information(
            this, tr("另存为地图"),
            tr("当前工作区不是从 w3x/w3m 打开的，无法重打包。请先用“打开地图”打开一个地图归档。"));
        return;
    }
    (void)SaveAsMapArchive();
}

bool MainWindow::OpenWorkspacePath(const std::filesystem::path& path) {
    return OpenWorkspacePathImpl(path, nullptr);
}

bool MainWindow::OpenWorkspacePathImpl(const std::filesystem::path& path, ArchiveOpenBinding* archive) {
    OpenNotice openNotice(this);
    ++project_->mapOpening_;
    const QPointer<War3Map::QtProject::EditorProject> openingProject(project_.get());
    const auto openingGuard = qScopeGuard([openingProject] { if (openingProject) --openingProject->mapOpening_; });
    if (!archive) War3Map::RunLog::Info("打开", "目录 " + War3Map::IO::PathUtf8(path));
    War3Map::QtCommon::DiagnosticTimingScope directoryTiming("open-bind-directory-snapshot");
    const QPointer<MainWindow> liveWindow(this);
    const QPointer<War3Map::QtProject::EditorProject> liveProject(project_.get());
    if (project_->savingMap_ || changesChecking_) return false;
    if (WithinOwnedTemporaryRoot(path, project_->mapWorkspace_.get())
        || WithinOwnedTemporaryRoot(path, project_->restoredFiles_.get())) {
        AddDiagnostic(tr("错误"), tr("工程"), tr("WORKSPACE_MANAGED_SOURCE_REOPEN"),
            tr("此目录属于当前会话的临时工作目录。请打开原地图或工程文件；当前编辑保持不变。"));
        return false;
    }
    auto snapshot = archive && archive->directory ? std::move(*archive->directory) : War3Map::DirectoryWorkspace::Open(path);
    directoryTiming.Finish();
    if (!snapshot.Succeeded() || !snapshot.value) {
        AddDiagnostic(tr("错误"), tr("工程"), tr("WORKSPACE_SNAPSHOT_FAILED"), tr("不能完整读取工作区，当前编辑保持不变"));
        return false;
    }
    const bool savedHLua=archive && archive->session && HLuaOutputAdoptionCurrent(archive->sourcePath,archive->session->SourceSha256());
    if (openProgress_) openProgress_->Suspend();
    // 自己重新载入时不弹窗问：读图的这一会儿里又有了没存的修改，就不换了。
    const auto stillFree = [this] {
        (void)triggersModule_->CommitPendingEdits();
        return ObserveEditState("重新载入前核对") && WhyKeepMap().isEmpty();
    };
    const bool discardConfirmed = savedHLua || (mapReload_ == MapReload::ByItself ? stillFree()
        : MayCloseMap(mapReload_ == MapReload::Asked ? tr("重新载入") : tr("打开其他项目")));
    if (!liveWindow) return false;
    if (openProgress_) openProgress_->Resume();
    if (!discardConfirmed) {
        return false;
    }
    if (!liveWindow || !liveProject || liveWindow->project_.get() != liveProject.data()) return false;
    setCursor(Qt::WaitCursor);
    War3Map::QtCommon::DiagnosticTimingScope resetTiming("open-bind-reset");
    ResetProjectState();
    resetTiming.Finish();
    if (!liveWindow || !liveProject || liveWindow->project_.get() != liveProject.data()) return false;
    if (archive) {
        project_->mapWorkspace_ = std::move(archive->workspace);
        project_->sourceArchivePath_ = archive->sourcePath;
        project_->archiveSession_ = std::move(archive->session);
        project_->readOnlyArchive_ = std::move(archive->readOnly);
        project_->nativeObjectDocuments_ = std::move(archive->nativeBaselines);
        War3Map::QtCommon::DiagnosticTimingScope iconTiming("open-bind-icons");
        if (project_->archiveSession_) project_->iconProvider_->SetMapSession(project_->archiveSession_);
        else if (const auto& view = project_->readOnlyArchive_) project_->iconProvider_->SetMapArchive({view, &view->Archive()});
    }
    project_->directorySnapshot_ = std::make_unique<War3Map::DirectoryWorkspace>(std::move(*snapshot.value));
    project_->diagnosticsModel_->removeRows(0, project_->diagnosticsModel_->rowCount());
    project_->projectRoot_ = path;
    if (archive) War3Map::QtProject::StagePreparedProjectObjectCatalog(*project_, std::move(archive->catalog));
    project_->iconProvider_->SetMapResourceDirectory(project_->projectRoot_ / "resource");
    const QString selected = QString::fromStdWString(project_->projectRoot_.wstring());
    const War3Map::CompatibilityProfile profile = War3Map::CompatibilityProfile::Default();
    const War3Map::Status profileStatus = profile.Validate();
    if (!profileStatus.Succeeded()) {
        AddDiagnostic(
            tr("错误"), tr("配置"), tr("PROFILE_INVALID"), tr("内置兼容配置校验失败。"));
        SetProjectTitle(tr("打开失败"), {});
        unsetCursor();
        return false;
    }

    War3Map::QtCommon::DiagnosticTimingScope objectsTiming("open-bind-lni");
    std::size_t objectCount = 0;
    std::size_t loadedTypes = 0;
    for (std::size_t index = 0; index < kObjectTypes.size(); ++index) {
        const auto type = kObjectTypes[index];
        const std::filesystem::path relative =
            std::filesystem::path("table") /
            std::string(War3Map::ObjectData::LniFileName(type));
        const std::filesystem::path absolute = project_->projectRoot_ / relative;
        std::error_code fileError;
        const auto fileStatus = std::filesystem::status(absolute, fileError);
        if (!std::filesystem::is_regular_file(fileStatus) || fileError) {
            // 原图没有该类覆盖时，缺少投影 LNI 属正常情况；不隐藏解析失败或来源不可信的诊断。
            if (fileStatus.type() == std::filesystem::file_type::not_found && project_->archiveSession_
                && !project_->archiveSession_->HasMember(War3Map::ObjectData::NativeFileName(type))) continue;
            AddDiagnostic(
                tr("警告"),
                tr("物体数据"),
                tr("LNI_FILE_MISSING"),
                tr("未找到 %1；该类型保持不可用。").arg(QString::fromStdWString(relative.wstring())));
            continue;
        }

        // 打开归档时工作线程已用写盘的同一份字节解析过；打开目录或没有预解析时照旧读盘解析。
        War3Map::CodecParseResult parsed = archive && archive->lniParsed[index]
            ? std::move(*archive->lniParsed[index])
            : War3Map::ObjectData::LniObjectCodec(type).Parse(ReadBytes(absolute));
        for (const auto& diagnostic : parsed.diagnostics) {
            AddDiagnostic(
                parsed.Succeeded() ? tr("警告") : tr("错误"),
                Utf8(diagnostic.subsystem),
                Utf8(diagnostic.code),
                Utf8(diagnostic.message));
        }
        if (!parsed.Succeeded() || parsed.document == nullptr) {
            continue;
        }
        War3Map::CodecDocument* rawDocument = parsed.document.release();
        auto* typed = dynamic_cast<War3Map::ObjectData::LniObjectDocument*>(rawDocument);
        if (typed == nullptr) {
            delete rawDocument;
            AddDiagnostic(
                tr("错误"), tr("物体数据"), tr("DOCUMENT_TYPE_MISMATCH"),
                tr("%1 的解析结果类型不正确。").arg(QString::fromStdWString(relative.wstring())));
            continue;
        }
        project_->objectDocuments_[index].reset(typed);
        objectCount += typed->Objects().size();
        ++loadedTypes;
    }

    objectsTiming.Finish();
    SetProjectTitle(QFileInfo(selected).fileName(), QDir::toNativeSeparators(selected));
    AddDiagnostic(
        tr("信息"),
        tr("项目"),
        tr("WORKSPACE_OPENED"),
        tr("已只读打开工作区；载入 %1/7 类 LNI，共 %2 个对象。")
            .arg(loadedTypes)
            .arg(objectCount));
    SetOpenStage(StageLoadTriggers);
    War3Map::QtCommon::DiagnosticTimingScope triggersTiming("open-bind-triggers");
    project_->LoadTriggers(archive ? archive->triggers.get() : nullptr);
    triggersTiming.Finish();
    UpdateExportAvailability();
    SetOpenStage(StageLoadMapData);
    War3Map::QtCommon::DiagnosticTimingScope mapTiming("open-bind-map-data");
    LoadMapData();
    mapTiming.Finish();
    SetOpenStage(StagePrepareViews);
    War3Map::QtCommon::DiagnosticTimingScope viewsTiming("open-bind-views");
    // 重新载入时停在原来那一页，浮动窗口也不抢到前面来。
    if (mapReload_ == MapReload::None) ActivateModule(project_->triggerDocument_ != nullptr ? "triggers" : "objects");
    // 主窗口没显示（自检、截图、无界面验收）时没有“第一次显示”可等，照旧当场排好。
    if (isVisible()) objectsModule_->SelectFirstTypeWhenShown();
    else objectsModule_->SelectFirstType();
    objectsModule_->EnsureObjectReferenceEntries();
    RefreshVariablesPage();
    if (project_->triggerDocument_ != nullptr) {
        const War3Map::Trigger::TriggerInspection inspection =
            War3Map::Trigger::WtgWctCodec{}.Inspect(*project_->triggerDocument_);
        statusBar()->showMessage(
            tr("已打开 · %1 个触发器 · %2 个 ECA · %3 个对象")
                .arg(inspection.triggerCount)
                .arg(inspection.ecaCount)
                .arg(objectCount));
    } else {
        statusBar()->showMessage(
            tr("已打开 · %1 个对象 · 触发器未就绪").arg(objectCount));
    }
    unsetCursor();
    UpdateBreadcrumb();
    viewsTiming.Finish();
    // 打开归档地图时，OpenMapArchivePath 装完图标与引用后会统一刷新监视并建立修订基线；这里不重复做（各要一次整图指纹）。
    if (!archive) {
        War3Map::QtCommon::DiagnosticTimingScope watchTiming("open-bind-watch");
        RefreshProjectWatch();
        watchTiming.Finish();
        if (!liveWindow || !liveProject || liveWindow->project_.get() != liveProject.data()) return false;
        War3Map::QtCommon::DiagnosticTimingScope trackingTiming("open-bind-edit-tracking");
        ResetEditTracking();
        trackingTiming.Finish();
        if (!liveWindow || !liveProject || liveWindow->project_.get() != liveProject.data()) return false;
    }
    UpdateStatusBar();
    UpdateExportAvailability();
    openNotice.opened = true;
    return true;
}

void MainWindow::ValidateWorkspace() {
    const auto summary = project_->ValidateDocuments();
    if (!summary.opened) {
        return;
    }
    if (summary.Passed()) {
        statusBar()->showMessage(summary.triggersValidated
            ? tr("LNI 与 WTG/WCT 结构验证通过") : tr("LNI 结构验证通过；触发器未就绪"));
    } else {
        statusBar()->showMessage(tr("结构验证失败，请查看诊断"));
    }
}

void MainWindow::ExportCandidate() {
    if (!project_->HasPendingCandidateEdits()) {
        AddDiagnostic(tr("警告"), tr("导出"), tr("NO_PENDING_EDIT"), tr("当前没有可导出的事务修改。"));
        return;
    }
    const QString parentDirectory = QFileDialog::getExistingDirectory(this, tr("选择候选输出的父目录"),
        QString::fromStdWString(project_->projectRoot_.parent_path().wstring()),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (parentDirectory.isEmpty()) {
        return;
    }
    bool accepted = false;
    const QString defaultName = QStringLiteral("war3-candidate-%1")
        .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString candidateName = QInputDialog::getText(this, tr("候选目录名称"), tr("新目录名称："),
        QLineEdit::Normal, defaultName, &accepted).trimmed();
    if (!accepted || candidateName.isEmpty()) {
        return;
    }
    if (candidateName == QStringLiteral(".") || candidateName == QStringLiteral("..") ||
        candidateName.contains('/') || candidateName.contains('\\') || candidateName.contains(':')) {
        AddDiagnostic(tr("错误"), tr("导出"), tr("CANDIDATE_NAME_INVALID"),
            tr("候选名称必须是单个安全目录名，不能包含路径分隔符或冒号。"));
        return;
    }
    const std::filesystem::path outputPath =
        std::filesystem::path(parentDirectory.toStdWString()) / candidateName.toStdWString();
    const auto dirtyCount = std::count(project_->objectDirty_.begin(), project_->objectDirty_.end(), true);
    if (QMessageBox::question(this, tr("导出旁路候选"),
            tr("将导出：%1 类物编修改%2\n\n输出目录：\n%3\n\n源目录不会被覆盖。")
                .arg(dirtyCount)
                .arg(project_->triggerDirty_ ? tr("，以及 WTG/WCT 触发器修改") : QString{})
                .arg(QString::fromStdWString(outputPath.wstring()))) != QMessageBox::Yes) {
        return;
    }
    setCursor(Qt::WaitCursor);
    const bool exported = project_->ExportCandidate(outputPath);
    unsetCursor();
    UpdateExportAvailability();
    if (exported) {
        statusBar()->showMessage(tr("旁路候选导出完成 · 源目录未修改"));
    }
}
