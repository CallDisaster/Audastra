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
#include <QMenu>
#include <QToolButton>
#include <QUndoStack>

void MainWindow::LoadUserPlugins() {
    War3Map::QtApp::PluginRuntime::Context context;
    context.window = this;
    context.project = project_.get();
    context.commands = &commandRegistry_;
    context.menus = &slotMenus_;
    context.events = &events_;
    context.selection = &selection_;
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
    for (const auto& problem : War3Map::Plugins::SetRuntimePluginManifests(manifests))
        War3Map::RunLog::Warning("插件", problem.message);
    War3Map::Plugins::SetLoadedThirdPartyPlugins(pluginRuntime_->LoadedPluginIds());
    War3Map::Plugins::SetLoadedPluginMapSettings(pluginRuntime_->LoadedMapSettings());
    War3Map::Plugins::SetLoadedPluginAssetChecks(pluginRuntime_->LoadedAssetChecks());
    RegisterPluginAgentTools();
    if (pluginsButton_) pluginsButton_->setVisible(pluginRuntime_->HasPluginsMenuItems());
}
