#include "MainWindow.h"
#include "RoomController.h"
#include "War3MapCore/HLua/Build.h"
#include "ProjectLuaFolder.h"
#include "AppHelpers.h"
#include "../QtCommon/DiagnosticTimings.h"
#include "../QtCommon/OwnedWork.h"
#include "../QtFeedback/ErrorDialogUpload.h"
#include "CampaignModule.h"

#include "MapSaveJob.h"
#include "ProjectObjectCatalog.h"
#include "ProgramIssueReporter.h"
#include "War3MapCore/Services/ScriptSavePreparation.h"
#include "War3MapCore/Services/LuaTestReloadController.h"
#include "War3MapCore/Services/TerrainMinimapSave.h"
#include "ObjectModule.h"
#include "TriggerModule.h"
#include "MapSettingsModule.h"
#include "SoundsModule.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"

#include <QApplication>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFileDialog>
#include <QMetaObject>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPointer>
#include <QPushButton>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QThread>
#include <QTimer>
#include <QScopeGuard>

#include <memory>
#include <algorithm>

// 地图保存（WE 式）：Ctrl+S 写回打开的地图（原图移入备份目录），“另存地图为”写出新文件。
// 重建脚本与打包在工作线程执行，期间显示窗口模态的进度框；工程在此期间不接受修改。
using War3Map::QtProject::EditorProject;
using War3Map::QtProject::MapSaveJob;

namespace {
using AppDetail::DiagnosticLines;
// 有了新的结果，还开着的上一个报错就关掉；这不等于作者确认了它。
void CloseSaveNotice(QMainWindow& window) {
    auto* previous = window.findChild<QMessageBox*>(QStringLiteral("mapSaveResult"));
    if (!previous) return;
    previous->setProperty(War3Map::QtFeedback::ErrorDialogUploadFilter::kOptOutProperty, true);
    previous->close();
}
// 没存成时弹窗说明原因。存好了不弹窗，只在右下角说一声（见 RunMapSave 末尾）。
QMessageBox* SaveNotice(QMainWindow& window, bool interactive, const QString& summary, const QStringList& details,
    const QStringList& warnings = {}) {
    window.statusBar()->showMessage(summary); // 保留结果，不能一秒后悄然消失。
    if (!interactive) return nullptr;
    CloseSaveNotice(window);
    const auto text = AppDetail::FitNotice(summary, details, warnings);
    auto* result = new QMessageBox(QMessageBox::Warning, QObject::tr("地图保存结果"), text.title, QMessageBox::Ok, &window);
    result->setObjectName(QStringLiteral("mapSaveResult"));
    result->setAttribute(Qt::WA_DeleteOnClose);
    result->setTextFormat(Qt::PlainText);
    result->setInformativeText(text.body);
    if (!text.more.isEmpty()) result->setDetailedText(text.more);
    result->setWindowModality(Qt::NonModal);
    result->show();
    return result;
}
QString ChangedMembers(const MapSaveJob& job) {
    const std::pair<const char*, const char*> known[] = {
        {"war3map.w3u", "单位物编"}, {"war3map.w3t", "物品物编"}, {"war3map.w3b", "可破坏物物编"},
        {"war3map.w3d", "装饰物物编"}, {"war3map.w3a", "技能物编"}, {"war3map.w3h", "魔法效果物编"},
        {"war3map.w3q", "升级物编"}, {"war3map.wtg", "触发器与变量"}, {"war3map.wct", "自定义脚本"},
        {"war3map.w3i", "地图设置"}, {"war3map.w3s", "声音"}, {"war3map.w3r", "区域"},
        {"war3map.w3c", "镜头"}, {"war3mapUnits.doo", "单位与物品摆放"}, {"war3map.doo", "地物摆放"},
        {"war3map.w3e", "地形"}, {"war3map.wpm", "通行性"}, {"war3map.wts", "字符串表"},
        {"war3mapMap.blp", "地形小地图"}, {"war3map.shd", "阴影"}, {"war3map.mmp", "小地图图标"}};
    QStringList labels;
    for (const auto& [member, label] : known)
        if (std::any_of(job.replacements.begin(), job.replacements.end(), [member](const auto& r) { return r.name == member; }))
            labels << QObject::tr(label);
    // 导入文件、导入表、编辑器自有成员等；脚本在摘要里另有一行，不重复计数。
    const auto isScript = [](const std::string& name) {
        return name == "war3map.j" || name == "war3map.lua" || name == "scripts\\war3map.j" || name == "Scripts\\war3map.j";
    };
    const auto others = std::count_if(job.replacements.begin(), job.replacements.end(), [&](const auto& r) {
        return !isScript(r.name) && std::none_of(std::begin(known), std::end(known), [&](const auto& entry) { return r.name == entry.first; });
    });
    if (others) labels << QObject::tr("其他 %1 个文件（导入与资源）").arg(static_cast<qlonglong>(others));
    if (labels.isEmpty()) labels << QObject::tr("地图资源与归档内容");
    if (!job.removals.empty()) labels << QObject::tr("删除 %1 个归档成员").arg(job.removals.size());
    return labels.join(QStringLiteral("、"));
}
}

bool MainWindow::RunMapSave(const std::filesystem::path& target, bool inPlace, bool background, bool testSnapshot, bool testHotReload,
    War3Map::Services::TerrainMinimapSaveChoice minimapChoice, bool rebuildTerrainShadow,
    War3Map::Services::MapRuntimeSavePurpose runtimePurpose, MinimapRiskSave minimapRisk) {
    War3Map::QtCommon::DiagnosticTimingScope totalTiming("save-total");
    War3Map::QtCommon::DiagnosticTimingScope prepareTiming("save-prepare");
    saveCancelledByUser_ = false;
    // 运行日志：保存从开始到结果的全过程；失败原因同时进诊断，诊断也会记入日志。
    War3Map::RunLog::Scope runLog(testSnapshot ? "测试" : "保存", std::string(testSnapshot ? "生成测试副本 "
        : inPlace ? "保存 " : "另存为 ") + War3Map::IO::PathUtf8(inPlace ? project_->sourceArchivePath_ : target)
        + (background ? "（后台）" : ""));
    if (!CheckPendingTerrainCommit(testSnapshot ? tr("测试地图") : tr("保存地图"))) return false;
    // 测试快照绝不能进入原地保存分支，也不能把当前工程切换到测试副本。
    if ((testSnapshot && inPlace) || (testHotReload && !testSnapshot)) return false;
    if (rebuildTerrainShadow && (testSnapshot || testHotReload
        || (CurrentModule() == "campaign" && campaignModule_->Session()))) return false;
    if (runtimePurpose != War3Map::Services::MapRuntimeSavePurpose::Normal
        && (!testSnapshot || (runtimePurpose != War3Map::Services::MapRuntimeSavePurpose::InternalValidation
            && runtimePurpose != War3Map::Services::MapRuntimeSavePurpose::TestRun))) return false;
    if (project_->savingMap_) return false;
    if (writingRecovery_ && recoveryWorker_) {
        // 恢复 Store 持有来源保护句柄，Ctrl+S 要等它释放后才可替换原图。
        // 继续处理界面事件，并在等待结束后重新捕获草稿；不能提前回报保存成功。
        const auto generation = project_->editRevision_.Generation();
        const QPointer<MainWindow> window(this);
        project_->savingMap_ = true;
        statusBar()->showMessage(tr("正在等待后台恢复完成，然后保存地图…"));
        QEventLoop loop;
        QTimer poll;
        poll.setInterval(25);
        connect(&poll, &QTimer::timeout, &loop, [window, &loop] {
            if (!window || !window->writingRecovery_) loop.quit();
        });
        poll.start();
        loop.exec();
        if (!window) return false;
        project_->savingMap_ = false;
        if (generation != project_->editRevision_.Generation()) {
            AddDiagnostic(tr("警告"), tr("地图"), tr("MAP_SAVE_SESSION_CHANGED"), tr("等待恢复期间会话已切换，地图保存已取消"));
            return false;
        }
    }
    const auto firstDiagnostic = project_->diagnosticsModel_->rowCount();
    // 测试副本的结果由地图测试自己交代（界面弹说明，助手调用返回原因），这里只写状态栏。
    const bool notify = background && !testSnapshot;
    const auto reportFailure = [&](const QString& summary, const MapSaveJob* job = nullptr) {
        const auto errors = DiagnosticLines(*project_, firstDiagnostic, tr("错误"));
        // 日志里 30 秒内不重复记同一条诊断，原因要写在失败这一行上，不然看不出为什么没存成。
        runLog.Failed(summary.toStdString() + (job && !job->written.empty() ? "；已写出 " + War3Map::IO::PathUtf8(job->written) : std::string())
            + (errors.isEmpty() ? std::string() : "；" + errors.back().section(QLatin1Char('\n'), 0, 0).toStdString()));
        ReportProgramSaveFailures(firstDiagnostic);
        const auto warnings = DiagnosticLines(*project_, firstDiagnostic, tr("警告"));
        QStringList details{tr("目标：%1").arg(QString::fromStdWString((inPlace ? project_->sourceArchivePath_ : target).wstring()))};
        if (job && !job->written.empty()) {
            details << tr("已写出文件但未完成当前编辑的提交：%1").arg(QString::fromStdWString(job->written.wstring()));
            if (!job->backup.empty()) details << tr("原文件备份：%1").arg(QString::fromStdWString(job->backup.wstring()));
        }
        details.append(errors);
        if (details.size() == 1) details << tr("请查看当前模块中标出的无效值；编辑内容仍然保留。");
        // 标题取最后一条错误：它是中止保存的结论，前面的通常是不致命的来源提示。
        const auto failureSummary = job && !job->written.empty()
            ? tr("文件已写出，但保存结果未被接受；当前编辑仍未保存")
            : errors.isEmpty() ? summary : tr("地图未保存：%1").arg(errors.back().section(QLatin1Char('\n'), 0, 0));
        bool upgrade = false;
        for (int row = firstDiagnostic; row < project_->diagnosticsModel_->rowCount(); ++row)
            upgrade = upgrade || project_->diagnosticsModel_->index(row, 2).data().toString() == QLatin1String("RUNTIME_UPGRADE_REQUIRED");
        auto* notice = SaveNotice(*this, notify || (background && upgrade), failureSummary, details, warnings);
        if (notice && upgrade) ConfigureRuntimeUpgradeNotice(notice, [=, this] {
            if (testSnapshot) {
                if (RunMapSave(project_->sourceArchivePath_, true, true)) TestMap();
            } else RunMapSave(target, inPlace, background, false, false, minimapChoice, rebuildTerrainShadow, runtimePurpose, minimapRisk);
        });
    };
    // 只有小地图生成失败时由作者决定是否无视风险：其它修改照常写出，小地图保留原图。
    const auto confirmMinimapRisk = [&] {
        const auto errors = DiagnosticLines(*project_, firstDiagnostic, tr("错误"));
        QMessageBox box(QMessageBox::Warning, tr("小地图无法生成"),
            tr("保存时无法按当前地图内容重新生成小地图：\n%1\n\n"
               "可以无视这个问题继续保存：其它修改照常写入，小地图保留地图里原来的那张"
               "（原图没有小地图就不写），游戏里的小地图可能显示修改前的样子。")
                .arg(errors.isEmpty() ? tr("（详见问题列表）") : errors.back().section(QLatin1Char('\n'), 0, 0)),
            QMessageBox::NoButton, this);
        auto* proceed = box.addButton(tr("仍然保存"), QMessageBox::AcceptRole);
        box.addButton(tr("取消"), QMessageBox::RejectRole);
        box.setDefaultButton(proceed);
        box.exec();
        return box.clickedButton() == proceed;
    };
    const auto confirmStockFunctions = [&](const std::string& changes) {
        QMessageBox box(QMessageBox::Question, tr("换回暴雪原版函数"),
            tr("%1\n\n想保留 YDWE 的写法，请先在“设置 → YDWE / 触发器定义目录…”中选择它的安装目录，再保存。")
                .arg(QString::fromStdString(changes)), QMessageBox::NoButton, this);
        auto* proceed = box.addButton(tr("换回并保存"), QMessageBox::AcceptRole);
        box.setDefaultButton(box.addButton(tr("取消"), QMessageBox::RejectRole));
        box.exec();
        return box.clickedButton() == proceed;
    };
    if (minimapChoice != War3Map::Services::TerrainMinimapSaveChoice::Preserve
        && minimapChoice != War3Map::Services::TerrainMinimapSaveChoice::Automatic) {
        if ((minimapChoice != War3Map::Services::TerrainMinimapSaveChoice::GenerateMissingGroundOnly
                && minimapChoice != War3Map::Services::TerrainMinimapSaveChoice::GenerateMissingDeclaredGroundOnly)
            || inPlace || testSnapshot || testHotReload || (CurrentModule() == "campaign" && campaignModule_->Session())) {
            project_->AddDiagnostic(tr("错误"), tr("地图"), tr("MINIMAP_SAVE_TARGET"),
                tr("补建缺失的地形小地图仅用于本次正式另存，不支持原地、测试或战役保存。"));
            reportFailure(tr("小地图补建范围不支持")); return false;
        }
        if (settingsModule_->HasPendingDraft() || soundsModule_->HasPendingDraft() || triggersModule_->HasPendingCodeDraft()) {
            project_->AddDiagnostic(tr("错误"), tr("地图"), tr("MINIMAP_SAVE_DOMAIN"),
                tr("请先处理地图设置、声音或代码草稿，再单独另存纯高度修改。"));
            reportFailure(tr("小地图补建不能混入其它草稿")); return false;
        }
    }
    if (settingsModule_->HasPendingDraft() && !settingsModule_->ApplyDraft()) {
        reportFailure(tr("地图设置未通过校验，保存已取消"));
        return false;
    }
    if (soundsModule_->HasPendingDraft() && !soundsModule_->ApplyPendingDraft()) {
        reportFailure(tr("声音定义未通过校验，保存已取消"));
        return false;
    }
    if (!triggersModule_->CommitPendingEdits()) {
        reportFailure(tr("代码草稿未能提交，保存已取消；当前代码仍然保留"));
        return false;
    }
    // 测试副本不在这里收：别人写的代码要先问过作者才能运行，见 StartMapTest。
    if (room_ && !testSnapshot) room_->TakeInBefore(false);
    const auto sourceBeforeSave = project_->sourceArchivePath_;
    if (testHotReload && !testSnapshot) {
        project_->AddDiagnostic(tr("错误"), tr("测试"), tr("LUA_TEST_SAVE_REQUIRED"),
            tr("热重载必须使用测试快照，不能作为正式保存执行。"));
        reportFailure(tr("测试用途不支持")); return false;
    }
    if ((testSnapshot || testHotReload) && inPlace) {
        project_->AddDiagnostic(tr("错误"), tr("测试"), tr("RUNTIME_INTERNAL_COPY_REQUIRED"),
            tr("测试运行必须生成独立副本，不能写回当前地图。"));
        reportFailure(tr("测试副本路径不支持")); return false;
    }
    // 准备和提交也会等待纯计算worker。忙门必须覆盖整个保存，禁止重入保存、切图和关闭。
    project_->savingMap_ = true;
    UpdateExportAvailability();
    const QPointer<MainWindow> saveWindow(this);
    auto savingGuard = qScopeGuard([saveWindow] {
        if (!saveWindow) return;
        saveWindow->project_->savingMap_ = false;
        saveWindow->UpdateExportAvailability();
    });
    // 转发到事件总线：这里发 map.saving；成功的两处各自发 map.saved，其余出口由这个守卫补发“没成”。
    const std::filesystem::path eventTarget = inPlace ? project_->sourceArchivePath_ : target;
    const char* const eventKind = testSnapshot || testHotReload ? "test" : inPlace ? "save" : "saveAs";
    NoteMapSaving(eventTarget, eventKind);
    auto savedNotice = qScopeGuard([saveWindow, eventTarget, eventKind] {
        if (saveWindow) saveWindow->NoteMapSaved(eventTarget, eventKind, false);
    });
    War3Map::QtCommon::OwnedWorkScope ownedWork(background);
    const auto onDisk = inPlace ? AskAboutMapFile(background && project_->LuaSaveConsent().allowPrompt) : MapFileAnswer::Same;
    if (!saveWindow) return false;
    if (onDisk == MapFileAnswer::Refused) {
        reportFailure(tr("地图未保存"));
        return false;
    }
    if (onDisk == MapFileAnswer::Cancel || onDisk == MapFileAnswer::SaveAs) {
        saveCancelledByUser_ = true;
        runLog.Failed(onDisk == MapFileAnswer::SaveAs ? "地图文件被别的程序改过或占着，作者改为另存" : "作者取消：地图文件被别的程序改过或占着");
        statusBar()->clearMessage();
        if (onDisk == MapFileAnswer::Cancel) return false;
        project_->savingMap_ = false;
        savingGuard.dismiss();
        UpdateExportAvailability();
        savedNotice.dismiss();
        NoteMapSaved(eventTarget, eventKind, false);
        return SaveOpenMapAs(minimapChoice);
    }
    auto job = testSnapshot || testHotReload ? project_->PrepareMapTestCopy(target,
        runtimePurpose == War3Map::Services::MapRuntimeSavePurpose::Normal ? War3Map::Services::MapRuntimeSavePurpose::TestRun : runtimePurpose)
        : project_->PrepareMapSave(target, inPlace, minimapChoice);
    if (!job) {
        UpdateEditDirtyFlags();
        reportFailure(tr("地图未保存：保存准备未通过"));
        return false;
    }
    const auto luaDeletions = project_->LuaFolderSource().Deletions();
    if (!luaDeletions.Succeeded()) {
        project_->AddDiagnostics(luaDeletions.diagnostics);
        reportFailure(tr("Lua来源未通过检查")); return false;
    }
    if (!luaDeletions.value->first.empty()) {
        auto approval = project_->LuaSaveConsent().deletionSha256;
        if (approval != luaDeletions.value->second) {
            if (!project_->LuaSaveConsent().allowPrompt || !background) {
                project_->AddDiagnostic(tr("错误"), tr("Lua"), "LUA_FOLDER_DELETE_CONFIRM_REQUIRED",
                    tr("保存将删除地图Lua；请先审阅删除项并提供确认SHA：%1").arg(QString::fromStdString(luaDeletions.value->second)));
                return false;
            }
            QStringList files;
            for (const auto& file : luaDeletions.value->first) files.push_back(QString::fromStdString(file));
            QMessageBox question(QMessageBox::Warning, tr("确认删除地图Lua"),
                tr("文件夹中已没有下列Lua文件，保存地图时将删除：\n%1").arg(files.join('\n')),
                QMessageBox::Yes | QMessageBox::Cancel, this);
            question.setDefaultButton(QMessageBox::Cancel);
            if (question.exec() != QMessageBox::Yes) {
                saveCancelledByUser_ = true;
                runLog.Failed("作者取消：未确认删除地图 Lua");
                return false;
            }
            approval = luaDeletions.value->second;
        }
        job->luaFolderDeletionApproval = std::move(approval);
    }
    if (job->script && saveInProcessOnly_)
        job->script->toolchain.inProcessOnly = true;
    job->inPlaceOptions.replaceChanged = onDisk == MapFileAnswer::Replace;
    job->rebuildTerrainShadow = rebuildTerrainShadow;
    job->acceptMinimapRisk = !testSnapshot && minimapRisk == MinimapRiskSave::Accept;
    // 小地图策略尚未由worker执行；测试调用方明确要求保留时沿用该策略。
    if (testSnapshot && minimapChoice == War3Map::Services::TerrainMinimapSaveChoice::Preserve)
        job->minimapChoice = minimapChoice;
    if (testHotReload) {
        if (!job->script || !job->script->luaTarget) {
            project_->AddDiagnostic(tr("错误"), tr("测试"), QStringLiteral("LUA_RELOAD_PROFILE_REQUIRED"),
                tr("热重载需要当前地图明确的 Lua 保存档案，请先选择档案再测试。"));
            return false;
        }
        job->script->luaTestOptions.testHotReload = true;
    }
    prepareTiming.Finish();
    War3Map::QtProject::PreparedProjectObjectCatalog preparedCatalog;
    const auto execute = [reporter = programIssueReporter_, &preparedCatalog,
        gameRoot = project_->war3GameRoot_, strings = project_->CurrentWorldEditStrings(),
        prepareCatalog = !testSnapshot && !project_->campaignScope_](MapSaveJob& task) {
        const auto failed = [&](bool standardException) {
            task.succeeded = false;
            if (reporter) (void)reporter->UnhandledException(War3Map::QtFeedback::ExceptionBoundary::SaveWorker, standardException);
            try {
                task.diagnostics.push_back({War3Map::DiagnosticSeverity::Error, "地图",
                    standardException ? "SAVE_WORKER_CPP_EXCEPTION" : "SAVE_WORKER_NONSTANDARD_EXCEPTION",
                    "保存工作线程未能完成；当前编辑没有标记为保存成功，请核对目标文件状态。"});
            } catch (...) {
            }
        };
        try {
            EditorProject::RunMapSave(task);
            if (task.succeeded && task.nextSession) EditorProject::RememberDisplayMembers(*task.nextSession);
            if (prepareCatalog && task.succeeded && task.nextSession)
                preparedCatalog = War3Map::QtProject::PrepareProjectObjectCatalog(*task.nextSession, gameRoot, strings);
        }
        catch (const std::exception&) { failed(true); }
        catch (...) { failed(false); }
    };
    if (background) {
        QProgressDialog dialog(tr("正在准备保存…"), QString(), 0, 0, this);
        dialog.setWindowTitle(testSnapshot ? tr("准备测试地图") : inPlace ? tr("保存地图") : tr("另存地图"));
        dialog.setWindowModality(Qt::WindowModal);
        dialog.setCancelButton(nullptr);
        dialog.setMinimumDuration(0);
        dialog.setAutoClose(false);
        dialog.setAutoReset(false);
        dialog.setMinimumWidth(420);
        // 进度回调在工作线程调用：排队到界面线程更新。对话框在工作线程结束后才销毁，
        // 销毁时尚未处理的排队事件随之丢弃。
        auto* label = &dialog;
        job->progress = [label](const QString& text) {
            QMetaObject::invokeMethod(label, [label, text] { label->setLabelText(text); }, Qt::QueuedConnection);
        };
        auto* raw = job.get();
        std::unique_ptr<QThread> worker(QThread::create([raw, execute] { execute(*raw); }));
        QEventLoop loop;
        connect(worker.get(), &QThread::finished, &loop, &QEventLoop::quit);
        worker->start(QThread::LowPriority);
        dialog.show();
        loop.exec();
        worker->wait();
        job->progress = nullptr;
    } else {
        execute(*job);
    }
    if (testSnapshot) {
        project_->AddDiagnostics(job->diagnostics);
        const auto diagnosticCount = job->diagnostics.size();
        if (job->succeeded) War3Map::Services::FinalizeScriptWorkspace(*job);
        if (job->diagnostics.size() > diagnosticCount)
            project_->AddDiagnostics(std::vector<War3Map::Diagnostic>(job->diagnostics.begin() + diagnosticCount, job->diagnostics.end()));
        UpdateEditDirtyFlags();
        if (!job->succeeded) {
            reportFailure(tr("测试副本未能生成"), job.get());
            return false;
        }
        const bool initializationChanged = job->triggerChanges || std::any_of(job->replacements.begin(), job->replacements.end(), [](const auto& member) {
            // 地图设置、声音与预放对象参与游戏初始化。不能测试旧脚本对应的旧摆放。
            const auto name = QString::fromStdString(member.name).toLower();
            return name == QStringLiteral("war3map.w3i") || name == QStringLiteral("war3map.w3s")
                || name == QStringLiteral("war3map.w3r") || name == QStringLiteral("war3map.w3c")
                || name == QStringLiteral("war3mapunits.doo") || name == QStringLiteral("war3map.doo");
        });
        if (initializationChanged && !job->scriptRebuilt) {
            project_->AddDiagnostic(tr("错误"), tr("测试"), QStringLiteral("MAP_TEST_SCRIPT_NOT_REBUILT"),
                tr("触发器或地图初始化内容已修改，但游戏脚本未能重建。请配置编译工具链后重试；当前编辑和原图均保留。"));
            reportFailure(tr("测试已取消：游戏脚本未重建"), job.get());
            return false;
        }
        // 不调用 CommitMapSave：不改变 sourceArchivePath、编辑基线、dirty 或撤销栈。
        if (testHotReload) {
            luaTestGenerated_ = std::move(job->generatedLuaTestUnit);
            luaTestInstalledBindings_ = std::move(job->luaTestInstalledBindings);
            luaTestMapBinding_ = std::move(job->luaTestMapBinding);
        }
        runLog.Succeeded("；写出 " + ChangedMembers(*job).toStdString());
        savedNotice.dismiss();
        NoteMapSaved(eventTarget, eventKind, true);
        return true;
    }
    if (!job->succeeded && job->written.empty() && !job->stockFunctionsQuestion.empty() && background
        && project_->LuaSaveConsent().allowPrompt) {
        // 脚本要从 YDWE 的写法换回暴雪原版，还什么都没写。作者同意就再存一次，这次打开期间不再问。
        const auto changes = std::move(job->stockFunctionsQuestion);
        job.reset();
        if (!confirmStockFunctions(changes)) {
            saveCancelledByUser_ = true;
            UpdateEditDirtyFlags();
            runLog.Failed("作者取消：没有同意换回暴雪原版函数");
            return false;
        }
        project_->StockFunctionsAccepted() = true;
        project_->savingMap_ = false;
        savingGuard.dismiss();
        savedNotice.dismiss();
        NoteMapSaved(eventTarget, eventKind, false);
        return RunMapSave(target, inPlace, background, false, false, minimapChoice, rebuildTerrainShadow, runtimePurpose, minimapRisk);
    }
    if (!job->succeeded && job->written.empty() && inPlace && onDisk == MapFileAnswer::Same && !mapFileRechecked_
        && std::ranges::any_of(job->diagnostics, [](const auto& item) { return item.code == "SOURCE_REPLACED" || item.code == "SOURCE_CHANGED"; })) {
        // 编译脚本、打包的这一会儿里，别的程序正好存了它：什么都还没写，从头再来一次，先问作者。
        job.reset();
        project_->savingMap_ = false;
        savingGuard.dismiss();
        savedNotice.dismiss();
        NoteMapSaved(eventTarget, eventKind, false);
        mapFileRechecked_ = true;
        const auto recheck = qScopeGuard([saveWindow] { if (saveWindow) saveWindow->mapFileRechecked_ = false; });
        return RunMapSave(target, inPlace, background, false, false, minimapChoice, rebuildTerrainShadow, runtimePurpose, minimapRisk);
    }
    War3Map::QtCommon::DiagnosticTimingScope commitTiming("save-commit");
    War3Map::QtProject::StagePreparedProjectObjectCatalog(*project_, std::move(preparedCatalog));
    const auto saved = project_->CommitMapSave(*job);
    if (saved && !saved->inPlace) { // 另存为：接着编辑的是新文件，顶栏上的名字和路径跟着换
        const auto& now = project_->sourceArchivePath_;
        SetProjectTitle(QString::fromStdWString(now.filename().wstring()), QString::fromStdWString(now.wstring()));
        RefreshAgentMapContext(true);
    }
    UpdateEditDirtyFlags();
    if (!saved) {
        if (job->minimapRiskAvailable && job->written.empty()) {
            if (minimapRisk == MinimapRiskSave::Ask && confirmMinimapRisk()) {
                project_->savingMap_ = false;
                savingGuard.dismiss();
                // 这一次没存成；重试是另一次保存，自己发它的一对事件。
                savedNotice.dismiss();
                NoteMapSaved(eventTarget, eventKind, false);
                return RunMapSave(target, inPlace, background, false, false, minimapChoice, rebuildTerrainShadow,
                    runtimePurpose, MinimapRiskSave::Accept);
            }
            if (minimapRisk == MinimapRiskSave::Decline)
                project_->AddDiagnostic(tr("错误"), tr("地图"), QStringLiteral("MINIMAP_RISK_SAVE_AVAILABLE"),
                    tr("只有小地图无法按当前内容生成；可以无视风险继续保存（保留原小地图），Agent 保存时传 keep_original_minimap=true。"));
        }
        reportFailure(tr("地图保存未完成"), job.get());
        return false;
    }
    if (EditsSaved()) DropRecoveryPoints();
    // 先登记章节来源迁移，再显示可能进入嵌套事件循环的保存提示。
    campaignModule_->NoteChapterSaved(sourceBeforeSave, project_->sourceArchivePath_);
    mapDataAction_->setEnabled(project_->mapDocument_ != nullptr);
    objectsModule_->RefreshIcons();
    objectsModule_->EnsureObjectReferenceEntries(); // 提交时的通知已按新来源建好；没建成才在这里补。
    UpdateStatusBar();
    UpdateExportAvailability();
    savedNotice.dismiss();
    NoteMapSaved(saved->target, eventKind, true);
    const QString name = QString::fromStdWString(saved->target.wstring());
    const bool scriptBehind = !saved->scriptPreserved && !saved->scriptRebuilt && saved->savedTriggerChanges;
    const QString script = saved->scriptPreserved ? tr("改动不影响脚本，沿用原地图脚本")
        : saved->scriptRebuilt ? tr("脚本已重建并通过语法检查")
        : scriptBehind ? tr("脚本未重建（工具链未就绪，详见诊断）") : tr("脚本未变");
    const auto written = tr("已写入：%1").arg(ChangedMembers(*job));
    QStringList details{tr("文件：%1").arg(name), written, script}, notes; // notes：存好了，但作者要留意
    if (scriptBehind) notes << script;
    if (job->minimapSave && job->terrainReadbackStatus && job->terrainReadbackStatus->Succeeded()) {
        const auto actualRange = job->minimapSave->Manifest().rangePolicy;
        details << (job->minimapSave->ClassicManifest()
            ? tr("已按当前地图重建小地图，并核对保存后的图像文件。")
            : actualRange == War3Map::Render::TerrainMinimapRangePolicy::DeclaredW3iMarginsExteriorMapEdge
            ? tr("已按源图声明边距补建缺失的地形小地图；阴影和标记没有重建，仍需原版编辑器或游戏验证。")
            : tr("已补建源图缺失的地形小地图；阴影和标记没有重建，仍需原版编辑器或游戏验证。"));
    }
    if (!job->modelGameLimitWarnings.empty())
        notes << tr("%1 个模型的几何体超出游戏上限，游戏里这些几何体可能不显示，详见问题列表。")
            .arg(static_cast<qulonglong>(job->modelGameLimitWarnings.size()));
    if (job->strongSignatureDropped) notes << tr("原地图带官方签名，签名只对未改动的原图有效，保存的地图不再带签名。");
    for (const auto& note : std::as_const(notes)) if (!details.contains(note)) details << note;
    if (!saved->backup.empty()) details << (job->inPlaceOptions.keepBackups == 0
        ? tr("原文件备份：%1（不限保留数量）").arg(QString::fromStdWString(saved->backup.wstring()))
        : tr("原文件备份：%1（每张源图保留最近 %2 份）").arg(QString::fromStdWString(saved->backup.wstring()))
            .arg(static_cast<qulonglong>(job->inPlaceOptions.keepBackups)));
    const auto summary = (saved->inPlace ? tr("地图已保存 · %1 秒") : tr("地图已另存为 · %1 秒")).arg(saved->seconds, 0, 'f', 1);
    project_->AddDiagnostic(tr("信息"), tr("地图"), QStringLiteral("MAP_SAVE_COMPLETED"), details.join(QLatin1Char('\n')));
    runLog.Succeeded("；" + details.join(QStringLiteral("；")).toStdString());
    statusBar()->showMessage(summary);
    if (notify) {
        // 每存一次都要关一个窗口太打断人：右下角说一声，过一会儿自己消失。全文在错误列表的消息里。
        CloseSaveNotice(*this);
        War3Map::Plugins::NotificationPost post;
        post.source = "save";
        post.key = "save.done";
        post.level = notes.isEmpty() ? War3Map::Plugins::NotificationLevel::Info : War3Map::Plugins::NotificationLevel::Warning;
        post.title = summary.toStdString();
        post.text = (QStringList(written) + notes).join(QLatin1Char('\n')).toStdString();
        if (!notes.isEmpty()) post.actions = {{"view.diagnostics", tr("查看错误列表").toStdString()}};
        PostNotification(post);
    }
    if ((luaReloadController_ || luaFileReload_) && luaAutoReloadAction_ && luaAutoReloadAction_->isChecked())
        QTimer::singleShot(0, this, [this] { (void)LuaTestReload(true); });
    return true;
}

bool MainWindow::WaitForTerrain(bool AfterTerrain::* next) {
    const bool pending = project_->HasPendingTerrainCommit();
    const auto generation = project_->editRevision_.Generation();
    if (pending && (!afterTerrain_ || afterTerrain_->generation != generation)) afterTerrain_ = AfterTerrain{generation, false, false};
    if (afterTerrain_) (*afterTerrain_).*next = pending; // 不用等的现在就做，之前记下的同一件不再做一遍
    if (!pending) return false;
    statusBar()->showMessage(!afterTerrain_->test ? tr("还有地形没画完，画完就接着保存。")
        : !afterTerrain_->save ? tr("还有地形没画完，画完就接着测试。") : tr("还有地形没画完，画完就接着保存，再测试。"));
    return true;
}

void MainWindow::ContinueAfterTerrain() {
    if (!afterTerrain_ || project_->HasPendingTerrainCommit()) return; // 又画起来了：等下一次放开
    if (afterTerrain_->generation != project_->editRevision_.Generation()) { afterTerrain_.reset(); statusBar()->clearMessage(); return; } // 已经换了图
    // 有窗口在等作者回答，或者别的保存还没完：等它过去
    if (QApplication::activeModalWidget() || project_->savingMap_) { QTimer::singleShot(100, this, &MainWindow::ContinueAfterTerrain); return; }
    // 先清掉：这一次存没存成，以后再画完一笔都不会自己又存一次
    const auto asked = *std::exchange(afterTerrain_, std::nullopt);
    // 没存成就先看原因，不接着测试
    if ((!asked.save || SaveOpenMap()) && asked.test) TestMap();
}

void MainWindow::SaveMapInPlace() {
    // 战役文件和地形无关，不用等
    if (!HasHLuaProject() && CurrentModule() == "campaign" && campaignModule_->Session()) (void)campaignModule_->Save();
    else (void)SaveOpenMap();
}

bool MainWindow::SaveOpenMap() {
    if (WaitForTerrain(&AfterTerrain::save)) return false;
    if (HasHLuaProject()) return SaveHLuaMap(false);
    if (project_->archiveSession_ == nullptr) {
        // 从展开目录打开时没有地图归档，Ctrl+S 保存工程。
        if (!project_->projectRoot_.empty()) { SaveEditorProject(); return EditsSaved(); }
        SaveNotice(*this, true, tr("没有可保存的地图"), {tr("请先打开地图，或使用另存为指定输出路径。")});
        return false;
    }
    if (project_->MapSourceIsRecoveryCopy()) {
        SaveNotice(*this, true, tr("原地图已变化或找不到，不能直接写回"),
            {tr("当前编辑来自恢复工程，打开的是临时副本。请在接下来的窗口中选择保存位置；当前编辑保持不变。")});
        return SaveOpenMapAs(War3Map::Services::TerrainMinimapSaveChoice::Automatic);
    }
    // 草稿验证和失败反馈统一交给 RunMapSave，不能在这里静默返回。
    if (settingsModule_->HasPendingDraft() || soundsModule_->HasPendingDraft() || triggersModule_->HasPendingCodeDraft())
        return RunMapSave({}, true, true, false, false, War3Map::Services::TerrainMinimapSaveChoice::Automatic, false,
            War3Map::Services::MapRuntimeSavePurpose::Normal, MinimapRiskSave::Ask);
    if (!triggersModule_->CommitPendingEdits()) {
        SaveNotice(*this, true, tr("代码草稿未能提交，地图未保存"), {tr("请查看触发器模块中的诊断；当前编辑仍然保留。")});
        return false;
    }
    project_->LuaFolderSource().Refresh();
    // 没有修改也照常保存（和 WE 一样）：重建并检查游戏脚本、重新打包、写回并备份。
    // 作者反馈：想先确认这张图能用本编辑器保存，再动手改，免得改完才发现存不了。
    project_->rebuildUnchangedMap_ = !project_->HasUnsavedMapChanges() && !project_->luaMapTarget_;
    const auto rebuildOnce = qScopeGuard([this] { project_->rebuildUnchangedMap_ = false; });
    return RunMapSave({}, true, true, false, false, War3Map::Services::TerrainMinimapSaveChoice::Automatic, false,
        War3Map::Services::MapRuntimeSavePurpose::Normal, MinimapRiskSave::Ask);
}

bool MainWindow::SaveAsMapArchive(War3Map::Services::TerrainMinimapSaveChoice minimapChoice) {
    if(HasHLuaProject())return SaveHLuaMap(true);
    if (CurrentModule() == "campaign" && campaignModule_->Session()) {
        if (minimapChoice != War3Map::Services::TerrainMinimapSaveChoice::Preserve
            && minimapChoice != War3Map::Services::TerrainMinimapSaveChoice::Automatic) return false;
        return campaignModule_->Save(true);
    }
    return SaveOpenMapAs(minimapChoice);
}

bool MainWindow::SaveOpenMapAs(War3Map::Services::TerrainMinimapSaveChoice minimapChoice) {
    if (!CheckPendingTerrainCommit(tr("另存地图"))) return false;
    // 先完成路径选择；取消时不读取、回灌或修改任何会话文档。
    // 恢复副本不提示临时目录；放在作者原图旁边，文件名加“恢复”避免与原图重名（另存为不覆盖已有文件）。
    auto suggested = project_->sourceArchivePath_;
    if (project_->MapSourceIsRecoveryCopy() && !project_->recordedSourceMapPath_.empty()) {
        const auto& original = project_->recordedSourceMapPath_;
        suggested = original.parent_path() / (original.stem().wstring() + L" (恢复)" + original.extension().wstring());
    }
    const QString target = QFileDialog::getSaveFileName(
        this, tr("另存地图为"), QString::fromStdWString(suggested.wstring()),
        tr("Warcraft III 地图 (*.w3x);;所有文件 (*.*)"));
    return !target.isEmpty() && RunMapSave(std::filesystem::path(target.toStdWString()), false, true, false, false, minimapChoice,
        false, War3Map::Services::MapRuntimeSavePurpose::Normal, MinimapRiskSave::Ask);
}

bool MainWindow::SaveMapArchiveToPath(const std::filesystem::path& outputPath,
    War3Map::Services::TerrainMinimapSaveChoice minimapChoice) {
    if(HasHLuaProject()) {
        if(outputPath.empty()){project_->AddDiagnostic(tr("错误"),"HLua","HLUA_OUTPUT_PATH",tr("h-lua保存需要明确的输出地图路径，未默认覆盖底图。"));return false;}
        return BuildHLuaMap(outputPath,War3Map::HLua::BuildTarget::Build,true);
    }
    // 同步执行（无界面探针与测试使用），不显示模态窗口。
    return RunMapSave(outputPath, false, false, false, false, minimapChoice);
}
