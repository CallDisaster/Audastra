#include "MainWindow.h"
#include "RoomController.h"
#include "War3MapCore/Services/LuaObjectSnapshot.h"
#include "AppHelpers.h"
#include "MapSettingsModule.h"
#include "MatchTestDialog.h"
#include "MatchTestRun.h"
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
#include "War3MapCore/Script/MapTestToolchain.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"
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

void MainWindow::TestMap() { (void)StartMapTest(true); }

void MainWindow::SweepLeftoverMapTestCopies() {
    // 上次编辑器先于游戏关掉时留下的测试副本。只删登记过、没人用、内容没变的；在后台做，不碰没有登记的旧副本。
    const std::vector<std::filesystem::path> directories{
        std::filesystem::path(QDir(QtCommon::InstallationRoot()).filePath(QStringLiteral("test-maps")).toStdWString()),
        std::filesystem::path(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
            .filePath(QStringLiteral("test-maps")).toStdWString())};
    auto* worker = QThread::create([directories] {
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

QString MainWindow::RunningMapTest(bool interactive) {
    if (!mapTestLease_ || !mapTestLease_->IsActive()) return {};
    if (matchTest_ && matchTest_->Playing()) {
        if (interactive) matchTest_->ShowWindow();
        return tr("多开测试还在进行，请先结束它。");
    }
    if (!mapTestLease_->Unseen()) return tr("上一轮测试游戏仍在运行，请先退出游戏再测试。");
    // 后台测试看不见，用户没法自己退出：点“测试”时问一下是否结束它。
    if (!interactive) return tr("上一轮后台测试仍在运行，请先用 map_test_stop 结束。");
    if (QMessageBox::question(this, tr("地图测试"), tr("Agent 的后台测试还在运行（不显示在屏幕上）。结束它，再开始本次测试？"))
        != QMessageBox::Yes) return tr("后台测试仍在运行。");
    if (const auto stopped = mapTestLease_->Stop(); !stopped.Succeeded()) return tr("后台测试没能结束，请稍后再试。");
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
    if (const auto running = RunningMapTest(interactive); !running.isEmpty()) return busy(running);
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
    luaRuntimeMailbox_.reset();
    luaFileReload_ = false; luaFileQueue_.clear(); luaFileBaseline_.clear();
    luaFileFrozenBaseline_.clear(); luaFileVmGeneration_ = 0;
    luaRuntimeDiagnosticSequence_ = 0; luaReloadLastStatus_.clear();
    if (luaReloadPoll_) luaReloadPoll_->stop();
    // 新一轮测试开始后，上一轮的场景结果不再作数；这一轮没启动成功时读结果也不会拿到旧结果。
    mapTestScenario_.reset();
    const auto gameRoot = settings.value(QStringLiteral("war3/gameRoot")).toString();
    const auto runtimeRoot = settings.value(QStringLiteral("mapTest/runtimeRoot")).toString().trimmed();
    const auto runtimeYdweRoot = settings.value(QStringLiteral("ui/dataRoot")).toString().trimmed();
    if (gameRoot.isEmpty()) return fail(tr("地图测试"), tr("请在应用设置中选择 Warcraft III 安装目录。"), false);
    if (match) // 存副本要一阵子，先看看游戏对不对；启动前还会核对整个文件
        if (const auto version = QtFeedback::FileVersion(std::filesystem::path(gameRoot.toStdWString()) / L"Game.dll"); !version.startsWith(QStringLiteral("1.27.")))
            return fail(tr("多开测试"), tr("多开测试只支持经典 1.27a，设置里选的游戏是 %1。").arg(version.isEmpty() ? tr("不认识的版本") : version), false);
    // 测试独占目录默认在安装目录的 test-maps。编辑器装在游戏或 YDWE 目录里时，测试服务不许独占目录落在那些
    // 安装内，改用本用户应用数据目录下的 test-maps；判定与准备测试共用同一条规则。
    const QDir testRoot = [&] {
        const QDir installed(QDir(QtCommon::InstallationRoot()).filePath(QStringLiteral("test-maps")));
        Services::MapTestRequest probe;
        probe.workspace = std::filesystem::path(installed.absolutePath().toStdWString());
        probe.gameRoot = std::filesystem::path(gameRoot.toStdWString());
        probe.runtimeRoot = std::filesystem::path(runtimeRoot.toStdWString());
        probe.runtimeYdweRoot = std::filesystem::path(runtimeYdweRoot.toStdWString());
        probe.useOwnedLuaRuntime = ownedLua;
        const auto located = Services::ResolveMapTestLocations(probe);
        if (located.Succeeded() || located.diagnostics.empty() || located.diagnostics.back().code != "MAP_TEST_WORKSPACE")
            return installed;
        return QDir(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("test-maps")));
    }();
    SweepLeftoverMapTestCopies();
    const auto runName = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto runDirectory = testRoot.filePath(runName);
    // 登记本轮副本的身份和用着它的进程：编辑器在游戏结束前关掉时，下次启动或测试时在后台清理。
    const std::filesystem::path copyRegistry(testRoot.absolutePath().toStdWString());
    const auto registerCopies = [copyRegistry, runName, runPath = std::filesystem::path(runDirectory.toStdWString())](
        Services::MapTestCopyKind kind, const std::filesystem::path& gameMapCopy, const std::vector<std::uint32_t>& processIds) {
        Services::MapTestCopyRegistration registration;
        registration.kind = kind;
        registration.roots.push_back(runPath);
        if (!gameMapCopy.empty()) registration.roots.push_back(gameMapCopy.parent_path());
        registration.processes.push_back(Services::CurrentMapTestProcess());
        for (const auto id : processIds) registration.processes.push_back(Services::DescribeMapTestProcess(id));
        const auto registered = Services::RegisterMapTestCopies(copyRegistry, runName.toStdString(), registration);
        if (!registered.Succeeded() && !registered.diagnostics.empty())
            War3Map::RunLog::Warning("测试", registered.diagnostics.front().message);
    };
    std::error_code directoryError;
    if (!QDir().mkpath(testRoot.absolutePath())
        || !std::filesystem::create_directory(std::filesystem::path(runDirectory.toStdWString()), directoryError)) {
        return fail(tr("地图测试"), tr("无法创建独立测试目录：%1").arg(runDirectory));
    }
    auto workspace = Services::FreezeMapTestWorkspace(std::filesystem::path(runDirectory.toStdWString()));
    if (!workspace.Succeeded()) {
        project_->AddDiagnostics(workspace.diagnostics);
        return fail(tr("地图测试"), tr("无法保护本次测试目录，请查看诊断。"));
    }
    const auto cleanupUnstarted = [this, files = *workspace.value](bool refresh) {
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
    const bool snapshot = hlua || scenario || omittedObjects > 0 || project_->HasUnsavedMapChanges() || project_->luaMapTarget_
        || settingsModule_->HasPendingDraft() || soundsModule_->HasPendingDraft();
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
        const auto inputDirectory = std::filesystem::path(testRoot.filePath(runName + QStringLiteral(".input")).toStdWString());
        if (!std::filesystem::create_directory(inputDirectory, directoryError)) {
            cleanupUnstarted(true);
            return fail(tr("地图测试"), tr("无法创建测试副本目录：%1").arg(QString::fromStdWString(inputDirectory.wstring())));
        }
        input = inputDirectory / L"input.w3x";
        project_->testScenario_ = pendingMapTestScenario_;
        project_->testOmitWarVKObjects_ = omittedObjects > 0;
        const auto firstDiagnostic = project_->diagnosticsModel_->rowCount();
        const bool saved = hlua ? BuildHLuaMap(input,War3Map::HLua::BuildTarget::Test) : RunMapSave(input, false, true, true, testHotReload,
            Services::TerrainMinimapSaveChoice::Automatic, false, Services::MapRuntimeSavePurpose::Normal,
            MinimapRiskSave::Decline);
        scenarioPlan = std::move(project_->testScenarioPlan_);
        project_->testScenario_.reset(); project_->testScenarioPlan_.reset();
        project_->testOmitWarVKObjects_ = false;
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
        scenarioResult = std::filesystem::path(gameRoot.toStdWString()) / std::filesystem::path(scenarioPlan->resultFile);
        std::error_code ignored;
        std::filesystem::create_directories(scenarioResult.parent_path(), ignored);
        std::filesystem::remove(scenarioResult, ignored);
    }
    Services::MapTestRequest request;
    request.inputMap = input;
    request.sourceMap = project_->sourceArchivePath_;
    request.gameRoot = std::filesystem::path(gameRoot.toStdWString());
    request.runtimeRoot = std::filesystem::path(runtimeRoot.toStdWString());
    request.externalDependenciesDirectory = Services::ExternalDependenciesDirectory(
        std::filesystem::path(QtCommon::InstallationRoot().toStdWString()),
        std::filesystem::path(settings.value(QStringLiteral("mapTest/externalDependenciesDirectory")).toString().trimmed().toStdWString()));
    request.runtimeYdweRoot = std::filesystem::path(runtimeYdweRoot.toStdWString());
    const QDir program(QCoreApplication::applicationDirPath());
    request.runtimeBridge = std::filesystem::path(program.filePath(QStringLiteral("audastra-warcraft-launcher.exe")).toStdWString());
    request.runtimeBootstrap = std::filesystem::path(program.filePath(QStringLiteral("audastra-warcraft-bootstrap.dll")).toStdWString());
    request.workspace = std::filesystem::path(QDir(runDirectory).filePath(QStringLiteral("prepared")).toStdWString());
    request.optimizeSlk = QtCommon::ReadExplicitLocalConsent(settings, QStringLiteral("mapTest/slkEnabled"));
    request.useOwnedLuaRuntime = ownedLua;
    request.enableLuaHotReload = testHotReload;
    // 作者手写 Lua（exec-lua 入口）由预检识别；这里只传设置中的运行环境偏好。
    request.handwrittenLuaEngine = settings.value("mapTest/luaEngine").toString() == QLatin1String("ydwe")
        ? Services::MapTestLuaEngine::Ydwe : Services::MapTestLuaEngine::Owned;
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
            + (snapshot ? "（含未保存修改，先生成测试副本）" : "") + "\n游戏目录 " + gameRoot.toStdString()
            + (version.isEmpty() ? std::string() : "（Game.dll " + version.toStdString() + "）")
            + "\nYDWE / KKWE 目录 " + (runtimeYdweRoot.isEmpty() ? std::string("未设置") : runtimeYdweRoot.toStdString())
            + "\n运行库目录 " + (runtimeRoot.isEmpty() ? std::string("未设置") : runtimeRoot.toStdString())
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
    std::optional<War3Map::Match::LocalMatch> opened;
    auto matchRequest = match ? MatchRequest(*match, request.gameRoot) : War3Map::Match::LocalMatchRequest{};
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
            workspaceReady = (*workspace.value)->Refresh();
            if (artifact.Succeeded() && workspaceReady.Succeeded()) {
                artifact.value->hiddenDesktop = hiddenDesktop;
                // 助手发起的测试没人看着窗口：失焦不暂停、后台不降速。
                artifact.value->backgroundPlay = !interactive;
                // 看不见的测试优先用隐身窗口（1.27a 上照常绘制、能截图），否则开在不可见桌面上。
                artifact.value->cloakedWindow = hiddenDesktop;
                artifact.value->display = display;
                artifact.value->gameEnvironment = prepareContext.environment;
                if (match) artifact.value->openMatch = [&](const Services::MapTestLaunchPlan& plan) -> Result<std::vector<War3Map::Runtime::MatchWindow>> {
                    matchRequest.map = plan.testMap;
                    matchRequest.gamePath = War3Map::IO::PathUtf8(plan.gameMapCopy.lexically_relative(plan.workingDirectory));
                    auto local = War3Map::Match::OpenLocalMatch(matchRequest);
                    if (!local.Succeeded()) return {std::nullopt, std::move(local.diagnostics)};
                    opened = std::move(*local.value);
                    return Result<std::vector<War3Map::Runtime::MatchWindow>>::Success(opened->windows);
                };
                // 启动前先登记准备好的副本：还没等到游戏起来编辑器就被结束时，下次也能清掉。起来后再补记游戏目录里的那份和进程。
                if (!prepareOnly) {
                    registerCopies(Services::MapTestCopyKind::Test, {}, {});
                    launched = Script::LaunchMapTest(*artifact.value, update);
                }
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
    if (!artifact.Succeeded() || !workspaceReady.Succeeded() || (!prepareOnly && !launched.Succeeded())) {
        const auto& diagnostics = !artifact.Succeeded() ? artifact.diagnostics
            : !workspaceReady.Succeeded() ? workspaceReady.diagnostics : launched.diagnostics;
        // 失败原因是第一条错误；附带的说明（如本次装入了哪个插件）排在它后面，不能顶替它。
        const auto reason = std::find_if(diagnostics.begin(), diagnostics.end(),
            [](const auto& diagnostic) { return diagnostic.severity == War3Map::DiagnosticSeverity::Error; });
        const auto detail = diagnostics.empty() ? tr("测试准备未通过，请查看诊断。")
            : QString::fromStdString((reason != diagnostics.end() ? *reason : diagnostics.front()).message);
        if (workspaceReady.Succeeded()) cleanupUnstarted(false);
        War3Map::RunLog::Error("测试", "未启动：" + detail.toStdString());
        return fail(tr("地图测试未启动"), detail + tr("\n原图和当前编辑均保留。"));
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
        liveLinkPreparedFiles_ = *workspace.value;
        registerCopies(Services::MapTestCopyKind::Prepared, {}, {});
        // 上一局的清理定时器认的是自己的租约：清掉旧租约，它不会把这次的联动当成自己那局结束掉。
        mapTestLease_.reset();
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
    mapTestLease_ = launched.value->lease;
    if (opened) FollowMatch(std::move(*opened));
    if (liveLink) StartWarVKLiveLink(std::move(liveLink->pipeName), omittedObjects);
    else {
        warvkLiveLink_.reset();
        SyncWarVKClipPlanes();
        statusLiveLink_->hide();
    }
    mapTestRunName_ = runName; mapTestCaptures_ = 0; mapTestGameShotRetryAt_ = 0;
    std::filesystem::path gameMapCopy;
    if (mapTestLease_)
        if (const auto state = mapTestLease_->InspectRetainedState(); state.Succeeded()) gameMapCopy = state.value->gameMapCopy;
    const auto registeredProcesses = std::make_shared<std::vector<std::uint32_t>>(
        mapTestLease_ ? mapTestLease_->ProcessIds() : std::vector<std::uint32_t>{});
    registerCopies(Services::MapTestCopyKind::Test, gameMapCopy, *registeredProcesses);
    PublishEvent(War3Map::Plugins::EventId::kTestStarted,
        {War3Map::Plugins::EventField::Text("run", runName.toStdString()),
            War3Map::Plugins::EventField::Text("map", War3Map::IO::PathUtf8(artifact.value->testMap)),
            War3Map::Plugins::EventField::Flag("interactive", interactive)});
    War3Map::RunLog::Info("测试", "已启动：启动器进程 " + std::to_string(launched.value->launcherProcessId)
        + "，测试地图 " + War3Map::IO::PathUtf8(artifact.value->testMap));
    if (scenarioPlan) mapTestScenario_ = MapTestScenarioRun{std::move(*scenarioPlan), scenarioResult};
    if (launched.value->luaMailbox) {
        luaRuntimeMailbox_ = launched.value->luaMailbox;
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
    auto* cleanup = new QTimer(this);
    cleanup->setInterval(2000);
    const auto lease = mapTestLease_;
    const auto files = *workspace.value;
    const bool fullscreen = display.windowMode == Services::MapTestWindowMode::Fullscreen;
    QElapsedTimer running; running.start();
    connect(cleanup, &QTimer::timeout, this, [this, cleanup, lease, files, interactive, runName, copyRegistry, registerCopies, gameMapCopy,
        registeredProcesses, fullscreen, running] {
        if (lease && lease->IsActive()) {
            // 启动器随后才起游戏进程：进程换了就补记，免得编辑器先关掉以后，下次启动把还在玩的那局的副本当成没人用。
            if (auto ids = lease->ProcessIds(); !ids.empty() && ids != *registeredProcesses) {
                *registeredProcesses = std::move(ids);
                registerCopies(Services::MapTestCopyKind::Test, gameMapCopy, *registeredProcesses);
            }
            return;
        }
        cleanup->stop();
        PublishEvent(War3Map::Plugins::EventId::kTestFinished, {War3Map::Plugins::EventField::Text("run", runName.toStdString())});
        // 清理绑定创建时的目录/文件身份，新增或变化的内容保留，不按路径递归删除。
        // 大地图的身份/SHA 核验不能在 GUI 线程执行；关闭窗口时工作线程仍只持有自己的租约。
        const auto result = std::make_shared<War3Map::Status>();
        auto* worker = QThread::create([files, lease, result, copyRegistry, run = runName.toStdString()] {
            try {
                // 运行日志：各进程退出码与启动器回执（装了哪些模块、失败在哪一步）。
                if (lease) {
                    std::string exits;
                    for (const auto& process : lease->ProcessExits())
                        exits += "\n进程 " + std::to_string(process.processId) + (process.game ? " 游戏 " : process.launcher ? " 启动器 " : " ") + process.program
                            + (process.known ? "，退出码 " + std::to_string(process.exitCode) : std::string("，退出码未知"));
                    War3Map::RunLog::Info("测试", "游戏已结束" + (exits.empty() ? std::string("（没有进程退出记录）") : exits));
                    if (const auto crash = lease->CrashReport()) War3Map::RunLog::Warning("测试", "游戏自己的出错报告：" + crash->Lines());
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
                    const auto ownFiles = files->Cleanup(true);
                    result->diagnostics.insert(result->diagnostics.end(), ownFiles.diagnostics.begin(), ownFiles.diagnostics.end());
                    std::error_code gone;
                    if (ownFiles.Succeeded() && !std::filesystem::exists(files->Root(), gone))
                        Services::ForgetMapTestCopies(copyRegistry, run);
                }
            } catch (...) {
                *result = War3Map::Status::Failure("Map.Test", "MAP_TEST_CLEANUP_EXCEPTION",
                    "测试副本清理未能完成，未确认的文件已保留。");
            }
        });
        // 全屏一启动就退出，多半是显卡或系统不接受游戏要的显示模式。
        const auto advice = fullscreen && running.elapsed() < 30000
            ? tr("\n\n全屏打不开时，可以在“设置 → 地图测试”把窗口方式改成“窗口化”或“无边框窗口化”。") : QString();
        connect(worker, &QThread::finished, this, [this, result, interactive, advice] {
            project_->AddDiagnostics(result->diagnostics);
            if (interactive) for (const auto& diagnostic : result->diagnostics) {
                if (diagnostic.code == "MAP_TEST_PROCESS_EXIT") {
                    QMessageBox::warning(this, tr("地图测试已退出"), QString::fromStdString(diagnostic.message) + advice);
                    break;
                }
            }
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        if (mapTestLease_ == lease) {
            // Starting时尚无game PID；启动失败也须停止本局轮询，不能留下永久初始化提示。
            if (luaRuntimeMailbox_) PollLuaTestReload();
            if (luaReloadPoll_) luaReloadPoll_->stop();
            luaRuntimeMailbox_.reset(); luaReloadController_.reset();
            luaFileReload_ = false; luaFileQueue_.clear();
            mapTestLease_.reset();
            EndWarVKLiveLink();
            if (luaReloadAction_) luaReloadAction_->setEnabled(false);
            UpdateLuaReloadPending();
        }
        // 末次诊断查询先完成，随后才允许清理持有生命周期锁核验大图。
        // 否则后台清理先获锁时，GUI上的邮箱归属查询会等待整图SHA。
        worker->start(QThread::LowPriority);
        cleanup->deleteLater();
    });
    cleanup->start();
    return {};
}
