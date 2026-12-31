#include "MainWindow.h"
#include "RoomController.h"
#include "War3MapCore/Services/LuaObjectSnapshot.h"
#include "AppHelpers.h"
#include "MapSettingsModule.h"
#include "MapTestFolder.h"
#include "MatchIntake.h"
#include "MatchTestDialog.h"
#include "MatchTestRun.h"
#include "RoomFolder.h"
#include "RoomMatchGame.h"
#include "SoundsModule.h"
#include "TriggerModule.h"
#include "ProgramIssueReporter.h"
#include "../QtCommon/ApplicationPaths.h"
#include "../QtCommon/LocalConsentPreference.h"
#include "../QtCommon/MapTestDisplayPreference.h"
#include "../QtCommon/PluginEditorSettings.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/HLua/Test.h"
#include "War3MapCore/Services/MapTestCopyRegistry.h"
#include "War3MapCore/Services/MapTestWorkspace.h"
#include "War3MapCore/Script/MapScriptBuild.h"
#include "War3MapCore/Script/MapTestToolchain.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/IO/FileVersion.h"
#include "War3MapCore/Plugins/CoreEvents.h"
#include "War3MapCore/PluginEntries.h"
#include "ErrorReportEnvironment.h"

#include <QDir>
#include <QAction>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QMessageBox>
#include <QProgressDialog>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <algorithm>

using War3Map::Result;
using War3Map::Sha256File;
namespace Services = War3Map::Services;
namespace Script = War3Map::Script;
namespace QtCommon = War3Map::QtCommon;
namespace QtFeedback = War3Map::QtFeedback;
namespace {
QString TestStage(std::string_view stage) {
    if (stage == "copy") return QObject::tr("正在准备独立测试副本…");
    if (stage == "slk") return QObject::tr("正在转换测试副本为 SLK…");
    if (stage == "freeze") return QObject::tr("正在冻结测试副本的文件身份…");
    if (stage == "read-scripts") return QObject::tr("正在读取地图脚本和地图信息…");
    if (stage == "check-script") return QObject::tr("正在检查已保存脚本的结构和调用…");
    if (stage == "check-runtime") return QObject::tr("正在检查所需游戏运行库…");
    if (stage == "check-lua") return QObject::tr("正在检查地图里的 Lua 文件…");
    if (stage == "launch") return QObject::tr("正在复制游戏测试地图并启动…");
    return QObject::tr("正在核对冻结的测试副本…");
}
}

void MainWindow::TestMap() { if (!WaitForTerrain(&AfterTerrain::test)) (void)StartMapTest(true); }

void MainWindow::SweepLeftoverMapTestCopies() {
    // 上次编辑器先于游戏关掉时留下的测试副本。只删登记过、没人用、内容没变的；在后台做，不碰没有登记的旧副本。
    // 一起测试时从房间里收来、没来得及删的也在这时收走。
    const std::vector<std::filesystem::path> directories{
        std::filesystem::path(QDir(QtCommon::InstallationRoot()).filePath(QStringLiteral("test-maps")).toStdWString()),
        std::filesystem::path(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
            .filePath(QStringLiteral("test-maps")).toStdWString())};
    auto* worker = QThread::create([directories, library = std::filesystem::path(War3Map::QtCollab::RoomFolder::LibraryRoot().toStdWString())] {
        War3Map::QtCollab::SweepMatchFiles(library);
        Services::MapTestCopySweep total;
        for (const auto& directory : directories) {
            const auto swept = Services::SweepMapTestCopies(directory);
            total.removedRuns += swept.removedRuns; total.removedFiles += swept.removedFiles;
            total.removedBytes += swept.removedBytes; total.inUse += swept.inUse; total.changed += swept.changed;
        }
        if (total.removedFiles || total.changed)
            War3Map::RunLog::Info("测试", "清理以前留下的测试副本：删除 " + std::to_string(total.removedFiles) + " 个文件（"
                + std::to_string(total.removedBytes / (1024 * 1024)) + " MB）；还在使用 " + std::to_string(total.inUse)
                + " 份，内容有变化而保留 " + std::to_string(total.changed) + " 份");
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowestPriority);
}

bool MainWindow::MapTestSlot::Playing() const {
    return lease && lease->IsActive();
}

void MainWindow::MapTestSlot::DropScenario() {
    std::error_code ignored;
    if (scenario) std::filesystem::remove(scenario->resultPath, ignored);
    scenario.reset();
}

QString MainWindow::RunningMapTest(bool interactive, bool unseen) {
    // 开着它就不能再开别的：热重载连着它（一次只连得上一局），或者游戏里要接的地方认不出、没法和别的魔兽并排。
    const auto alone = [this](const MapTestSlot& test) {
        return test.Playing() && (luaTestLease_ == test.lease || (test.lease->Unseen() && !test.lease->BesideOthers()));
    };
    if (unseen && alone(shownTest_)) return tr("用了 Lua 的地图一次只能开一局测试，屏幕上那一局还开着，请先退出游戏。");
    if (!unseen && shownTest_.Playing()) {
        if (matchTest_ && matchTest_->Playing()) {
            if (interactive) matchTest_->ShowWindow();
            return tr("多开测试还在进行，请先结束它。");
        }
        return interactive ? tr("上一轮测试游戏仍在运行，请先退出游戏再测试。")
            : tr("屏幕上的那一局测试还开着，请先退出游戏。不带 visible 的后台测试可以和它同时开着。");
    }
    if (!(unseen ? unseenTest_.Playing() : alone(unseenTest_))) return {};
    // 后台测试看不见，用户没法自己退出：点“测试”时问一下是否结束它。
    if (!interactive) return tr("上一轮后台测试仍在运行，请先用 map_test_stop 结束。");
    if (QMessageBox::question(this, tr("地图测试"), tr("Agent 的后台测试还在运行（不显示在屏幕上）。结束它，再开始本次测试？"))
        != QMessageBox::Yes) return tr("后台测试仍在运行。");
    if (const auto stopped = unseenTest_.lease->Stop(); !stopped.Succeeded()) return tr("后台测试没能结束，请稍后再试。");
    return tr("已结束后台测试，请再点一次“测试”。");
}

QString MainWindow::StartMapTest(bool interactive, bool hiddenDesktop, WarVKLiveLinkPreparedTest* prepareOnly,
    const War3Map::QtApp::MatchTestChoice* match) {
    // 界面启动时弹出说明；助手调用时只返回原因，不出现需要点击的窗口。
    const auto fail = [this, interactive](const QString& title, const QString& text, bool warning = true) {
        if (interactive) {
            if (warning) QMessageBox::warning(this, title, text);
            else QMessageBox::information(this, title, text);
        }
        return text;
    };
    const auto busy = [this](const QString& text) { ShowStatusMessage(text); return text; };
    if (project_->savingMap_) return tr("保存或测试准备正在进行，请稍后再试。");
    // 联动只连得上一个游戏：只准备联动测试时，两格都得空着。
    if (prepareOnly && (shownTest_.Playing() || unseenTest_.Playing())) return busy(tr("还有测试游戏在运行，请先退出它再准备联动测试。"));
    if (const auto running = RunningMapTest(interactive, hiddenDesktop); !running.isEmpty()) return busy(running);
    if (!project_->archiveSession_ || project_->sourceArchivePath_.empty()) return busy(tr("请先打开一张地图，再运行测试。"));
    if (const auto linked = LiveLinkPreparedBusy(); !linked.isEmpty()) return busy(linked);
    if (room_) room_->TakeInBefore(true); // 先收进来再问：测试的就是问过的这些
    if (const auto refused = RefuseReceivedPrograms(interactive); !refused.isEmpty()) return busy(refused);
    QSettings settings;
    const bool hlua=HasHLuaProject();
    const bool ownedLua = project_->luaMapTarget_
        && project_->luaMapTarget_->dialect == Script::LuaMapSaveDialect::Classic127YDWE;
    // 只准备的联动测试由别处启动游戏，用不上编辑器的 Lua 邮箱与热重载；Lua 地图也写不出 WarVK 初始化。
    if (prepareOnly && (hlua || project_->luaMapTarget_))
        return tr("WarVK 联动测试的准备只支持 JASS 地图。");
    // 几个窗口打一局时不热重载：只改到其中一个，这一局就不同步了。
    const bool testHotReload = ownedLua && !match && settings.value("mapTest/hotReloadEnabled", true).toBool();
    luaTestGenerated_.reset(); luaTestMapBinding_.clear(); luaReloadController_.reset();
    luaTestInstalledBindings_.reset();
    luaRuntimeMailbox_.reset(); luaTestLease_.reset();
    luaFileReload_ = false; luaFileQueue_.clear(); luaFileBaseline_.clear();
    luaFileFrozenBaseline_.clear(); luaFileVmGeneration_ = 0;
    luaRuntimeDiagnosticSequence_ = 0; luaReloadLastStatus_.clear();
    if (luaReloadPoll_) luaReloadPoll_->stop();
    // 新一轮测试开始后，这一格上一轮的结果和怎么结束的都不再作数；这一轮没启动成功时也不会拿旧的充数。
    auto& slot = hiddenDesktop ? unseenTest_ : shownTest_;
    slot.DropScenario(); slot.run.clear(); slot.ended.clear();
    if (interactive) AuthorTookShownTest();
    else toolTest_ = &slot;
    auto request = War3Map::QtApp::ReadMapTestSettings();
    if (request.gameRoot.empty()) return fail(tr("地图测试"), tr("请在应用设置中选择 Warcraft III 安装目录。"), false);
    request.useOwnedLuaRuntime = ownedLua;
    SweepLeftoverMapTestCopies();
    auto opened = War3Map::QtApp::OpenMapTestFolder(request);
    if (!opened.Succeeded()) {
        project_->AddDiagnostics(opened.diagnostics);
        return fail(tr("地图测试"), QString::fromStdString(opened.diagnostics.back().message));
    }
    const auto folder = std::move(*opened.value);
    const auto cleanupUnstarted = [this, files = folder.files](bool refresh) {
        const auto result = std::make_shared<War3Map::Status>();
        auto* worker = QThread::create([files, result, refresh] {
            try {
                if (refresh) *result = files->Refresh();
                if (result->Succeeded()) *result = files->Cleanup(true);
            } catch (...) {
                *result = War3Map::Status::Failure("Map.Test", "MAP_TEST_CLEANUP_EXCEPTION", "未启动的测试目录清理失败，未确认内容已保留。");
            }
        });
        connect(worker, &QThread::finished, this, [this, result] { project_->AddDiagnostics(result->diagnostics); });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start(QThread::LowPriority);
    };
    // 草稿进入当前编辑事务，但绝不提交为已保存。无修改时直接使用已保存地图的冻结输入。
    if (!triggersModule_->CommitPendingEdits()) {
        cleanupUnstarted(false);
        return fail(tr("地图测试未启动"), tr("代码草稿未能提交，请查看触发器模块中的诊断。原图和当前编辑均保留。"));
    }
    // mapTest.prepare 的 hook 链（MapTestPrepare.h）：hook 往上下文里写自己前缀下的环境变量和状态行备注。
    // WarVK 的联动配对就挂在这里（RegisterFirstPartyMapTestHooks）。hook 报错时不启动测试。
    War3Map::QtApp::MapTestPrepareContext prepareContext{interactive, prepareOnly != nullptr, hlua, match != nullptr, {}, {}};
    warvkPrepared_.reset();
    if (const auto hooked = mapTestPrepare_.Call(prepareContext, [](War3Map::QtApp::MapTestPrepareContext&) { return War3Map::Status::Ok(); });
        !hooked.Succeeded()) {
        warvkPrepared_.reset();
        project_->AddDiagnostics(hooked.diagnostics);
        cleanupUnstarted(false);
        return fail(tr("地图测试未启动"), tr("插件在测试准备时报错，请查看问题列表。原图和当前编辑均保留。"));
    }
    std::optional<Services::WarVKLiveLinkPairing> liveLink;
    std::size_t omittedObjects = 0;
    if (warvkPrepared_) {
        liveLink = std::move(warvkPrepared_->pairing);
        omittedObjects = warvkPrepared_->omittedObjects;
        warvkPrepared_.reset();
    }
    if (prepareOnly && !liveLink) {
        cleanupUnstarted(false);
        return tr("WarVK 联动配对没有建立，未准备测试副本；请查看问题列表。");
    }
    const bool scenario = pendingMapTestScenario_.has_value();
    const bool changed = hlua || scenario || omittedObjects > 0 || project_->HasUnsavedMapChanges() || project_->luaMapTarget_
        || settingsModule_->HasPendingDraft() || soundsModule_->HasPendingDraft();
    // 图里没有能开局的脚本时，原样测试一定进不去：触发器读得出来就给测试副本重建一份，原图不动。
    const bool rebuildScript = !changed && project_->triggerDocument_ && project_->uiCatalog_ && !Script::HasEntryFunctions(*project_->archiveSession_);
    // 文件已经不是打开时的那一份（别的程序存过、移走了）：测试的是编辑器里的内容，不是磁盘上那张。
    const bool snapshot = changed || rebuildScript || !MapFileIsAsOpened();
    if (!snapshot) project_->ReportObjectProblems(); // 直接测试磁盘上的图；另存测试副本时，存图那一步会查
    auto input = project_->sourceArchivePath_;
    std::optional<Services::MapTestScenarioPlan> scenarioPlan;
    // 测试副本写在测试目录旁的“.input”目录：候选写出锁住目标的每一级祖先且不共享删除，与持有删除权限的
    // 测试目录租约互斥。写完后单独冻结，准备阶段读完即按租约删除。
    std::shared_ptr<Services::MapTestWorkspaceLease> inputLease;
    const auto cleanupInput = [this, &inputLease] {
        if (!inputLease) return;
        const auto result = std::make_shared<War3Map::Status>();
        auto* worker = QThread::create([files = std::move(inputLease), result] {
            try {
                *result = files->Cleanup(true);
            } catch (...) {
                *result = War3Map::Status::Failure("Map.Test", "MAP_TEST_CLEANUP_EXCEPTION", "测试副本目录清理失败，未确认内容已保留。");
            }
        });
        connect(worker, &QThread::finished, this, [this, result] { project_->AddDiagnostics(result->diagnostics); });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start(QThread::LowPriority);
    };
    if (snapshot) {
        const auto inputDirectory = folder.registry / (folder.run + ".input");
        if (std::error_code error; !std::filesystem::create_directory(inputDirectory, error)) {
            cleanupUnstarted(true);
            return fail(tr("地图测试"), tr("无法创建测试副本目录：%1").arg(QString::fromStdWString(inputDirectory.wstring())));
        }
        input = inputDirectory / L"input.w3x";
        project_->testScenario_ = pendingMapTestScenario_;
        project_->testOmitWarVKObjects_ = omittedObjects > 0;
        project_->testRebuildScript_ = rebuildScript;
        const auto firstDiagnostic = project_->diagnosticsModel_->rowCount();
        const bool saved = hlua ? BuildHLuaMap(input,War3Map::HLua::BuildTarget::Test) : RunMapSave(input, false, true, true, testHotReload,
            Services::TerrainMinimapSaveChoice::Automatic, false, Services::MapRuntimeSavePurpose::Normal,
            MinimapRiskSave::Decline);
        scenarioPlan = std::move(project_->testScenarioPlan_);
        project_->testScenario_.reset(); project_->testScenarioPlan_.reset();
        project_->testOmitWarVKObjects_ = false;
        project_->testRebuildScript_ = false;
        auto frozen = Services::FreezeMapTestWorkspace(inputDirectory);
        if (frozen.Succeeded() && frozen.value) inputLease = std::move(*frozen.value);
        else project_->AddDiagnostics(frozen.diagnostics);
        const auto failed = [&](const QString& summary) {
            cleanupInput(); cleanupUnstarted(true);
            // 写原因：先列错误；没有错误时列警告（如地形操作尚未提交）；都没有时只写结论，不留空的冒号。
            auto reasons = AppDetail::DiagnosticLines(*project_, firstDiagnostic, tr("错误"));
            if (reasons.isEmpty()) reasons = AppDetail::DiagnosticLines(*project_, firstDiagnostic, tr("警告"));
            return fail(tr("地图测试未启动"), reasons.isEmpty() ? summary
                : summary + QStringLiteral("：\n") + reasons.join(QLatin1Char('\n')));
        };
        if (!saved && saveCancelledByUser_) {
            cleanupInput(); cleanupUnstarted(true);
            return busy(tr("已取消测试。"));
        }
        if (!saved || !inputLease) return failed(tr("测试副本保存失败"));
        if (scenario && !scenarioPlan) return failed(tr("测试场景没有编进测试副本"));
    }
    // 场景结果由游戏写到游戏目录下；目录须先存在，上一轮的结果文件不留给本轮误读。
    std::filesystem::path scenarioResult;
    if (scenarioPlan) {
        scenarioResult = request.gameRoot / std::filesystem::path(scenarioPlan->resultFile);
        std::error_code ignored;
        std::filesystem::create_directories(scenarioResult.parent_path(), ignored);
        std::filesystem::remove(scenarioResult, ignored);
    }
    request.inputMap = input;
    request.sourceMap = project_->sourceArchivePath_;
    request.workspace = folder.Path() / L"prepared";
    request.optimizeSlk = QtCommon::ReadExplicitLocalConsent(settings, QStringLiteral("mapTest/slkEnabled"));
    request.enableLuaHotReload = testHotReload;
    request.handwrittenLuaHotReload = !match && settings.value("mapTest/hotReloadEnabled", true).toBool();
    // 窗口方式、限制鼠标与渲染方式只用于作者自己按的测试；助手的后台测试一律普通窗口、不抢鼠标。
    auto display = interactive ? QtCommon::ReadMapTestDisplay(settings) : Services::MapTestDisplay{};
    if (match) display = {.renderer = display.renderer}; // 几个窗口排在一起，只能是普通窗口
    if (!snapshot) request.expectedInputSha256 = project_->archiveSession_->SourceSha256();
    {
        std::string statusNotes;
        for (const auto& note : prepareContext.statusNotes) statusNotes += "；" + note;
        // 运行日志：本次测试用到的全部目录与选项，出问题时不必再问作者怎么配置的。
        const auto version = QtFeedback::FileVersion(request.gameRoot / L"Game.dll");
        War3Map::RunLog::Info("测试", "开始准备：" + War3Map::IO::PathUtf8(project_->sourceArchivePath_)
            + (rebuildScript ? "（图里没有能开局的脚本，测试副本重建一份）" : snapshot ? "（含未保存修改，先生成测试副本）" : "") + "\n游戏目录 " + War3Map::IO::PathUtf8(request.gameRoot)
            // 版本单独一行：上报时清掉路径，会把同一行后面的字一起清掉。
            + "\nGame.dll " + (version.isEmpty() ? std::string("没有版本信息") : version.toStdString())
            + "\nYDWE / KKWE 目录 " + (request.runtimeYdweRoot.empty() ? std::string("未设置") : War3Map::IO::PathUtf8(request.runtimeYdweRoot))
            + "\n运行库目录 " + (request.runtimeRoot.empty() ? std::string("未设置") : War3Map::IO::PathUtf8(request.runtimeRoot))
            + "\n外部依赖目录 " + War3Map::IO::PathUtf8(request.externalDependenciesDirectory)
            + "\nLua：" + (ownedLua ? "经典 Lua 地图" : request.handwrittenLuaEngine == Services::MapTestLuaEngine::Ydwe
                ? "手写 Lua 用 YDWE 引擎" : "手写 Lua 用自带环境") + (testHotReload ? "，热重载" : "")
            + "；SLK 优化 " + (request.optimizeSlk ? "开" : "关") + (interactive ? "" : "；助手后台测试")
            + (hiddenDesktop ? "；不可见" : "")
            + (match ? "；多开 " + War3Map::Match::WriteChoices(match->seats) + "，主窗口是第 " + std::to_string(match->main + 1) + " 个位子"
                + (match->GraphicsOnlyMain() ? "，只有它带光影" : "") : "")
            + "\n窗口 " + std::string(Services::MapTestWindowModeName(display.windowMode))
            + "，渲染 " + std::string(Services::MapTestRendererName(display.renderer))
            + (display.cursorLock ? "，鼠标限制在窗口内" : "") + statusNotes);
    }

    QProgressDialog dialog(tr("正在准备测试地图…"), QString(), 0, 0, this);
    dialog.setWindowTitle(tr("地图测试"));
    dialog.setWindowModality(Qt::WindowModal);
    dialog.setCancelButton(nullptr);
    dialog.setMinimumDuration(0);
    dialog.setAutoClose(false);
    dialog.setAutoReset(false);
    dialog.setMinimumWidth(420);
    QScopedValueRollback<bool> saving(project_->savingMap_, true);
    Result<Services::MapTestArtifact> artifact;
    Result<Script::MapTestLaunchReceipt> launched;
    std::optional<War3Map::Match::LocalMatch> localMatch;
    auto matchRequest = match ? MatchRequest(*match, request.gameRoot) : War3Map::Match::LocalMatchRequest{};
    // 和房间里的人一起：这里只把测试地图做好，大家答应、收到以后才开游戏，见 RoomMatchGame。
    const bool together = match && match->Together();
    Result<War3Map::QtApp::RoomMatchFacts> facts;
    auto workspaceReady = War3Map::Status::Failure("Map.Test", "MAP_TEST_WORKSPACE_UNFROZEN", "测试目录内容尚未冻结，目录保留。");
    auto* progress = &dialog;
    const auto update = [progress](std::string_view stage) {
        const auto text = TestStage(stage);
        QMetaObject::invokeMethod(progress, [progress, text] { progress->setLabelText(text); }, Qt::QueuedConnection);
    };
    auto worker = std::unique_ptr<QThread>(QThread::create([&, reporter = programIssueReporter_] {
        try {
            if (request.expectedInputSha256.empty()) {
                const auto sha = Sha256File(request.inputMap);
                if (!sha.Succeeded()) artifact.diagnostics = sha.diagnostics;
                else request.expectedInputSha256 = *sha.value;
            }
            if (!request.expectedInputSha256.empty())
            {
                const auto permitted=hlua?War3Map::HLua::ValidateTestEngineSources(request.inputMap,request.expectedInputSha256,request.handwrittenLuaEngine):War3Map::Status::Ok();
                if(!permitted.Succeeded())artifact.diagnostics=permitted.diagnostics;
                else artifact = Services::PrepareLuaAwareMapTest(request, Script::OptimizeMapTestSlk, update);
            }
            update("freeze");
            workspaceReady = folder.files->Refresh();
            if (artifact.Succeeded() && workspaceReady.Succeeded()) {
                artifact.value->hiddenDesktop = hiddenDesktop;
                // 助手发起的测试没人看着窗口：失焦不暂停、后台不降速。
                artifact.value->backgroundPlay = !interactive;
                // 看不见的测试用隐身窗口：照常绘制、能截图。接不上所选的游戏时说明原因，不改用不可见的桌面。
                artifact.value->cloakedWindow = hiddenDesktop;
                artifact.value->display = display;
                artifact.value->gameEnvironment = prepareContext.environment;
                // 先登记准备好的副本：还没等到游戏起来编辑器就被结束时，下次也能清掉。起来后再补记游戏目录里的那份和进程。
                if (!prepareOnly) folder.Register(Services::MapTestCopyKind::Test);
                if (together) {
                    update("verify");
                    facts = War3Map::QtApp::RoomMatchGame::Study(*artifact.value, match->seats, match->offered);
                } else if (match) artifact.value->openMatch = [&](const Services::MapTestLaunchPlan& plan) -> Result<std::vector<War3Map::Runtime::MatchWindow>> {
                    matchRequest.map = plan.testMap;
                    matchRequest.gamePath = War3Map::IO::PathUtf8(plan.gameMapCopy.lexically_relative(plan.workingDirectory));
                    auto local = War3Map::Match::OpenLocalMatch(matchRequest);
                    if (!local.Succeeded()) return {std::nullopt, std::move(local.diagnostics)};
                    localMatch = std::move(*local.value);
                    return Result<std::vector<War3Map::Runtime::MatchWindow>>::Success(localMatch->windows);
                };
                if (!prepareOnly && !together) launched = Script::LaunchMapTest(*artifact.value, update);
            }
        } catch (const std::exception&) {
            if (reporter) (void)reporter->UnhandledException(QtFeedback::ExceptionBoundary::SaveWorker, true);
            artifact = Result<Services::MapTestArtifact>::Failure("Map.Test", "MAP_TEST_CPP_EXCEPTION", "测试准备未能完成；原图和当前编辑均保留。");
        } catch (...) {
            if (reporter) (void)reporter->UnhandledException(QtFeedback::ExceptionBoundary::SaveWorker, false);
            artifact = Result<Services::MapTestArtifact>::Failure("Map.Test", "MAP_TEST_UNKNOWN_EXCEPTION", "测试准备未能完成；原图和当前编辑均保留。");
        }
    }));
    QEventLoop loop;
    connect(worker.get(), &QThread::finished, &loop, &QEventLoop::quit);
    worker->start(QThread::LowPriority);
    dialog.show();
    loop.exec();
    worker->wait();
    dialog.hide();
    cleanupInput();
    project_->AddDiagnostics(artifact.diagnostics);
    project_->AddDiagnostics(workspaceReady.diagnostics);
    project_->AddDiagnostics(launched.diagnostics);
    project_->AddDiagnostics(facts.diagnostics);
    const auto* failed = !artifact.Succeeded() ? &artifact.diagnostics : !workspaceReady.Succeeded() ? &workspaceReady.diagnostics : nullptr;
    if (!failed && together) failed = facts.Succeeded() ? nullptr : &facts.diagnostics;
    else if (!failed && !prepareOnly && !launched.Succeeded()) failed = &launched.diagnostics;
    if (failed) {
        const auto& diagnostics = *failed;
        // 失败原因是第一条错误；附带的说明（如本次装入了哪个插件）排在它后面，不能顶替它。
        const auto reason = std::find_if(diagnostics.begin(), diagnostics.end(),
            [](const auto& diagnostic) { return diagnostic.severity == War3Map::DiagnosticSeverity::Error; });
        const auto detail = diagnostics.empty() ? tr("测试准备未通过，请查看诊断。")
            : QString::fromStdString((reason != diagnostics.end() ? *reason : diagnostics.front()).message);
        if (workspaceReady.Succeeded()) cleanupUnstarted(false);
        War3Map::RunLog::Error("测试", "未启动：" + detail.toStdString());
        return fail(tr("地图测试未启动"), detail + tr("\n原图和当前编辑均保留。"));
    }
    if (together) {
        project_->savingMap_ = false;
        UpdateExportAvailability();
        OfferRoomMatch(*match, folder, std::move(*artifact.value), std::move(*facts.value));
        return {};
    }
    // 新一局测试接管联动：上一次只准备的副本不再需要。
    ReleaseLiveLinkPreparedFiles();
    if (prepareOnly) {
        // 只准备：副本与目录留到联动结束，游戏由调用方带着配对的环境变量在别处启动。
        const auto& prepared = *artifact.value;
        prepareOnly->testMap = prepared.testMap;
        prepareOnly->testMapSha256 = prepared.testMapSha256;
        prepareOnly->gameRoot = prepared.gameRoot;
        prepareOnly->environment = prepareContext.environment;
        prepareOnly->omittedObjects = omittedObjects;
        // 与启动计划判断是否经过启动器的条件一致（显示方式另算，不属于地图的需要）。
        if (prepared.useOwnedLuaRuntime) prepareOnly->launcherNeeds << tr("自带 Lua 运行环境");
        if (!prepared.runtimeRoot.empty())
            prepareOnly->launcherNeeds << tr("扩展运行库 %1").arg(QString::fromStdWString(prepared.runtimeRoot.wstring()));
        for (const auto& file : prepared.externalDependencyFiles)
            prepareOnly->launcherNeeds << tr("外部依赖 %1").arg(QString::fromStdWString(file.path.filename().wstring()));
        for (const auto& file : prepared.legacyPluginFiles)
            prepareOnly->launcherNeeds << tr("旧平台插件 %1").arg(QString::fromStdWString(file.path.filename().wstring()));
        liveLinkPreparedFiles_ = folder.files;
        folder.Register(Services::MapTestCopyKind::Prepared);
        // 上一局的清理定时器认的是自己的租约：清掉旧租约，它不会把这次的联动当成自己那局结束掉。
        shownTest_.lease.reset(); unseenTest_.lease.reset();
        StartWarVKLiveLink(std::move(liveLink->pipeName), omittedObjects);
        if (auto* link = warvkLiveLink_.get()) {
            connect(link, &War3Map::QtApp::WarVKLiveLinkController::StatusChanged, this,
                [this, link, files = liveLinkPreparedFiles_] {
                    if (link->CurrentState() == War3Map::QtApp::WarVKLiveLinkController::State::Ended && liveLinkPreparedFiles_ == files)
                        ReleaseLiveLinkPreparedFiles();
                });
        } else {
            ReleaseLiveLinkPreparedFiles();
            return tr("WarVK 联动没能开始等待连接，测试副本已清理；请查看问题列表。");
        }
        War3Map::RunLog::Info("测试", "已准备 WarVK 联动测试副本，不启动游戏：" + War3Map::IO::PathUtf8(prepared.testMap)
            + "（SHA-256 " + prepared.testMapSha256 + "）" + (prepareOnly->launcherNeeds.isEmpty() ? std::string()
                : "；正常测试需要启动器装入：" + prepareOnly->launcherNeeds.join(QStringLiteral("、")).toStdString()));
        project_->savingMap_ = false;
        UpdateExportAvailability();
        ShowStatusMessage(tr("已准备 WarVK 联动测试副本 · 等游戏连接 · 原图与当前编辑保留"));
        return {};
    }
    // 仅用户点击测试时发起游戏；预检、SHA与复制均在低优先级worker完成。
    slot.lease = launched.value->lease;
    if (localMatch) FollowMatch(std::move(*localMatch));
    if (liveLink) StartWarVKLiveLink(std::move(liveLink->pipeName), omittedObjects);
    else if (!hiddenDesktop || !shownTest_.Playing()) { // 联动连着的是屏幕上那一局，后台另开一局时不动它
        warvkLiveLink_.reset();
        SyncWarVKClipPlanes();
        statusLiveLink_->hide();
    }
    slot.run = QString::fromStdString(folder.run); slot.captures = 0; slot.gameShotRetryAt = 0;
    std::string modules; // 游戏出错时，先要知道是哪个版本的魔兽、换没换过 d3d9.dll
    for (const auto* module : {"Game.dll", "d3d9.dll"})
        if (const auto version = War3Map::IO::ReadFileVersion(artifact.value->gameRoot / module))
            modules += std::string("，") + module + " " + War3Map::IO::VersionText(*version);
    War3Map::RunLog::Info("测试", "已启动：启动器进程 " + std::to_string(launched.value->launcherProcessId)
        + "，测试地图 " + War3Map::IO::PathUtf8(artifact.value->testMap) + modules);
    if (scenarioPlan) slot.scenario = MapTestSlot::Scenario{std::move(*scenarioPlan), scenarioResult};
    if (launched.value->luaMailbox) {
        luaRuntimeMailbox_ = launched.value->luaMailbox;
        luaTestLease_ = slot.lease;
        luaTestGeneration_ = project_->editRevision_.Generation();
        luaTestSource_ = project_->sourceArchivePath_;
    }
    const bool handwrittenLua = !ownedLua && launched.value->luaMailbox && !launched.value->luaEntryModules.empty();
    if (handwrittenLua && launched.value->luaHotReload) {
        luaFileReload_ = true;
        SnapshotLuaFileBaseline(artifact.value->testMap);
    }
    if (testHotReload && launched.value->luaMailbox && luaTestGenerated_ && !luaTestMapBinding_.empty()) {
        luaReloadController_ = std::make_shared<Services::LuaTestReloadController>(launched.value->luaMailbox,
            std::move(*luaTestGenerated_), std::move(luaTestMapBinding_), std::move(luaTestInstalledBindings_));
        luaTestGenerated_.reset(); luaTestGeneration_ = project_->editRevision_.Generation();
    }
    if (luaRuntimeMailbox_) {
        if (!luaReloadPoll_) {
            luaReloadPoll_ = new QTimer(this); luaReloadPoll_->setInterval(100);
            connect(luaReloadPoll_, &QTimer::timeout, this, &MainWindow::PollLuaTestReload);
        }
        luaReloadPoll_->start();
    }
    // 游戏已启动，准备阶段到此结束：先解除准备锁再刷新按钮，否则“测试”“热重载”会一直灰着。
    project_->savingMap_ = false;
    UpdateExportAvailability();
    const auto luaNote = handwrittenLua ? (luaFileReload_ ? tr(" · 自带 Lua 环境，可热重载") : tr(" · 自带 Lua 环境"))
        : !launched.value->luaEntryModules.empty() ? tr(" · YDWE Lua 引擎") : QString{};
    if (match) ShowStatusMessage(tr("已启动多开测试 · 独立副本 · 原图与当前编辑保留"));
    else ShowStatusMessage((request.optimizeSlk ? tr("已启动地图测试 · SLK 测试副本 · 原图与当前编辑保留")
        : tr("已启动地图测试 · 独立副本 · 原图与当前编辑保留")) + luaNote);
    WatchMapTest(slot, folder, artifact.value->testMap, interactive, display.windowMode == Services::MapTestWindowMode::Fullscreen, liveLink.has_value());
    return {};
}

void MainWindow::WatchMapTest(MapTestSlot& slot, const War3Map::QtApp::MapTestFolder& folder, const std::filesystem::path& testMap,
    bool interactive, bool fullscreen, bool linked) {
    const auto lease = slot.lease;
    slot.settled = false; slot.ended.clear();
    const auto registeredProcesses = std::make_shared<std::vector<std::uint32_t>>(lease ? lease->ProcessIds() : std::vector<std::uint32_t>{});
    if (lease) folder.Register(*lease);
    PublishEvent(War3Map::Plugins::EventId::kTestStarted,
        {War3Map::Plugins::EventField::Text("run", folder.run),
            War3Map::Plugins::EventField::Text("map", War3Map::IO::PathUtf8(testMap)),
            War3Map::Plugins::EventField::Flag("interactive", interactive)});
    auto* cleanup = new QTimer(this);
    cleanup->setInterval(2000);
    QElapsedTimer running; running.start();
    connect(cleanup, &QTimer::timeout, this, [this, &slot, cleanup, lease, folder, interactive, registeredProcesses, fullscreen, running, linked] {
        if (lease && lease->IsActive()) {
            // 启动器随后才起游戏进程：进程换了就补记，免得编辑器先关掉以后，下次启动把还在玩的那局的副本当成没人用。
            if (auto ids = lease->ProcessIds(); !ids.empty() && ids != *registeredProcesses) {
                *registeredProcesses = std::move(ids);
                folder.Register(*lease);
            }
            return;
        }
        cleanup->stop();
        PublishEvent(War3Map::Plugins::EventId::kTestFinished, {War3Map::Plugins::EventField::Text("run", folder.run)});
        // 清理绑定创建时的目录/文件身份，新增或变化的内容保留，不按路径递归删除。
        // 大地图的身份/SHA 核验不能在 GUI 线程执行；关闭窗口时工作线程仍只持有自己的租约。
        const auto result = std::make_shared<War3Map::Status>();
        const auto lasted = running.elapsed() / 1000;
        auto* worker = QThread::create([folder, lease, result, lasted] {
            try {
                // 运行日志：各进程退出码与启动器回执（装了哪些模块、失败在哪一步）。
                if (lease) {
                    std::string exits;
                    for (const auto& process : lease->ProcessExits())
                        exits += "\n进程 " + std::to_string(process.processId) + (process.game ? " 游戏 " : process.launcher ? " 启动器 " : " ") + process.program
                            + (process.known ? "，退出码 " + std::to_string(process.exitCode) : std::string("，退出码未知"));
                    War3Map::RunLog::Info("测试", "游戏已结束，开了约 " + std::to_string(lasted) + " 秒" + (exits.empty() ? std::string("（没有进程退出记录）") : exits));
                    if (const auto crash = lease->CrashReport()) War3Map::RunLog::Warning("测试", "游戏的出错报告：" + crash->Lines());
                    if (const auto state = lease->InspectRetainedState(); state.Succeeded())
                        for (const auto& file : state.value->launcherReceipts)
                            if (const auto receipt = War3Map::IO::ReadFileBytes(file, 256 * 1024); receipt.Succeeded())
                                War3Map::RunLog::Info("测试", "启动器回执：" + std::string(reinterpret_cast<const char*>(receipt.value->data()), receipt.value->size()));
                }
                *result = lease ? lease->Cleanup() : War3Map::Status::Ok();
                const bool unknownTree = std::any_of(result->diagnostics.begin(), result->diagnostics.end(), [](const auto& diagnostic) {
                    return diagnostic.code == "MAP_TEST_LIFETIME_UNCONFIRMED";
                });
                if (!unknownTree) {
                    const auto ownFiles = folder.files->Cleanup(true);
                    result->diagnostics.insert(result->diagnostics.end(), ownFiles.diagnostics.begin(), ownFiles.diagnostics.end());
                    std::error_code gone;
                    if (ownFiles.Succeeded() && !std::filesystem::exists(folder.files->Root(), gone))
                        Services::ForgetMapTestCopies(folder.registry, folder.run);
                }
            } catch (...) {
                *result = War3Map::Status::Failure("Map.Test", "MAP_TEST_CLEANUP_EXCEPTION",
                    "测试副本清理未能完成，未确认的文件已保留。");
            }
        });
        // 全屏一启动就退出，多半是显卡或系统不接受游戏要的显示模式。
        const auto advice = fullscreen && running.elapsed() < 30000
            ? tr("\n\n全屏打不开时，可以在“设置 → 地图测试”把窗口方式改成“窗口化”或“无边框窗口化”。") : QString();
        connect(worker, &QThread::finished, this, [this, &slot, run = QString::fromStdString(folder.run), result, interactive, advice] {
            project_->AddDiagnostics(result->diagnostics);
            const auto ending = std::ranges::find(result->diagnostics, "MAP_TEST_PROCESS_EXIT", &War3Map::Diagnostic::code);
            const auto message = ending == result->diagnostics.end() ? QString() : QString::fromStdString(ending->message);
            const bool crashed = !message.isEmpty() && ending->severity == War3Map::DiagnosticSeverity::Error;
            if (slot.run == run) { slot.ended = message; slot.crashed = crashed; slot.settled = true; }
            if (!interactive || message.isEmpty()) return;
            // 多半是作者自己中途结束的：写在状态栏和诊断里就够了，不弹窗。
            if (crashed || !advice.isEmpty()) QMessageBox::warning(this, tr("地图测试已退出"), message + advice);
            else statusBar()->showMessage(message, 10000);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        if (lease && luaTestLease_ == lease) {
            // Starting时尚无game PID；启动失败也须停止本局轮询，不能留下永久初始化提示。
            if (luaRuntimeMailbox_) PollLuaTestReload();
            if (luaReloadPoll_) luaReloadPoll_->stop();
            luaRuntimeMailbox_.reset(); luaReloadController_.reset(); luaTestLease_.reset();
            luaFileReload_ = false; luaFileQueue_.clear();
            if (luaReloadAction_) luaReloadAction_->setEnabled(false);
            UpdateLuaReloadPending();
        }
        if (slot.lease == lease) { // 这一格还没有开下一局
            slot.lease.reset();
            if (linked) EndWarVKLiveLink();
        }
        // 末次诊断查询先完成，随后才允许清理持有生命周期锁核验大图。
        // 否则后台清理先获锁时，GUI上的邮箱归属查询会等待整图SHA。
        worker->start(QThread::LowPriority);
        cleanup->deleteLater();
    });
    cleanup->start();
}
