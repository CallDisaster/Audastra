// 第三方 Lua 插件在主窗口里的组装：建运行时、加载已确认的用户目录插件、“插件”菜单按钮的显示。
#include "MainWindow.h"

#include "EditorPlugins.h"
#include "PluginRuntime.h"
#include "TriggerModule.h"
#include "WorldModule.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"

#include <QDockWidget>
#include <QStatusBar>
#include <QStringList>
#include <QMenu>
#include <QToolButton>
#include <QUndoStack>

#include <algorithm>

void MainWindow::LoadUserPlugins() {
    War3Map::QtApp::PluginRuntime::Context context;
    context.window = this;
    context.project = project_.get();
    context.commands = &commandRegistry_;
    context.menus = &slotMenus_;
    context.events = &events_;
    context.selection = &selection_;
    context.mapTestPrepare = &mapTestPrepare_;
    context.problem = [this](const QString& code, const QString& message) {
        project_->AddDiagnostic(tr("警告"), tr("插件"), code, message);
    };
    context.notify = [this](const War3Map::Plugins::NotificationPost& post) { PostNotification(post); };
    // 与助手工具改完文档以后同一套刷新。
    context.afterEdit = [this]() {
        triggersModule_->RefreshAfterUndo();
        UpdateEditDirtyFlags();
        UpdateExportAvailability();
        ScheduleRecovery();
    };
    context.beforeWrite = [this]() {
        if (project_->savingMap_) return false;
        return triggersModule_->CommitPendingEdits();
    };
    context.undoStacks = [this]() {
        QList<QUndoStack*> stacks{project_->triggerUndoStack_};
        for (auto* stack : project_->objectUndoStacks_) stacks.push_back(stack);
        for (auto* stack : project_->MapDataUndoStacks()) stacks.push_back(stack);
        return stacks;
    };
    context.worldDock = [this](QDockWidget* dock, Qt::DockWidgetArea area) {
        if (worldModule_) { worldModule_->AddPluginDock(dock, area); return; }
        addDockWidget(area, dock);
        dock->show();
    };
    context.worldPick = worldPick_;
    context.showWorld = [this] { ActivateModule("world"); };
    context.worldMarkers = [this](const QString& pluginId, std::vector<War3Map::Plugins::WorldMarker> markers) {
        if (worldModule_) worldModule_->SetPluginMarkers(pluginId, std::move(markers));
    };
    pluginRuntime_ = std::make_unique<War3Map::QtApp::PluginRuntime>(std::move(context), this);
    pluginRuntime_->AttachPluginsMenu(pluginsMenu_);
    const auto records = War3Map::QtApp::ScanEditorPlugins();
    pluginRuntime_->Load(records);
    // 插件清单声明的自有成员登记进运行时成员表（停用也算在场，数据通路照常）；加载成功的第三方插件登记成在场，
    // 它们自己的地图成员（地图设置等）这才可以改。
    std::vector<War3Map::Plugins::PluginManifest> manifests;
    for (const auto& record : records) {
        using State = War3Map::Plugins::PluginState;
        if (record.manifest && record.state != State::Incompatible && record.state != State::Invalid && record.state != State::Duplicate)
            manifests.push_back(*record.manifest);
    }
    // 先登记要在保存时运行的插件：脚本段和它们读的成员在下一步一起进登记表。
    War3Map::Plugins::SetLoadedPluginSavePackages(pluginRuntime_->LoadedSavePackages());
    for (const auto& problem : War3Map::Plugins::SetRuntimePluginManifests(manifests))
        War3Map::RunLog::Warning("插件", problem.message);
    War3Map::Plugins::SetLoadedThirdPartyPlugins(pluginRuntime_->LoadedPluginIds());
    War3Map::Plugins::SetLoadedPluginMapSettings(pluginRuntime_->LoadedMapSettings());
    War3Map::Plugins::SetLoadedPluginAssetChecks(pluginRuntime_->LoadedAssetChecks());
    RegisterPluginAgentTools();
    if (pluginsButton_) pluginsButton_->setVisible(pluginRuntime_->HasPluginsMenuItems());
    // 官方插件和第三方插件的 hook 都挂完了：冻结，运行中不再变。
    mapTestPrepare_.Freeze();
    // 常驻标记（平台设计 §8.4、§8.5 第 5 条）：本次运行加载了改动编辑器底层的第三方插件时，状态栏常驻一个按钮，
    // 点开插件页。由内核直接放进状态栏，不经过能被插件替换或 hook 的服务。
    QStringList internals;
    const auto loadedIds = pluginRuntime_->LoadedPluginIds();
    for (const auto& record : records)
        if (record.manifest && War3Map::Plugins::ChangesEditorInternals(*record.manifest)
            && std::find(loadedIds.begin(), loadedIds.end(), record.id) != loadedIds.end())
            internals << QString::fromStdString(record.name.empty() ? record.id : record.name);
    if (!internals.isEmpty() && statusBar()) {
        auto* marker = new QToolButton(statusBar());
        marker->setObjectName(QStringLiteral("statusUnsafePlugins"));
        marker->setAutoRaise(true);
        marker->setText(tr("底层改动 %1").arg(internals.size()));
        marker->setToolTip(tr("本次运行装了改动编辑器底层的插件：%1。点开插件页查看它们挂了哪些地方。").arg(internals.join(QStringLiteral("、"))));
        connect(marker, &QToolButton::clicked, this, [this] { (void)commandRegistry_.Execute("settings.application"); });
        AddStatusWidget(marker);
    }
}
