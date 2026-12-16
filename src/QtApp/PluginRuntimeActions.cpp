// 第三方 Lua 插件在主窗口里的组装：建运行时、加载已确认的用户目录插件、“插件”菜单按钮的显示。
#include "MainWindow.h"

#include "EditorPlugins.h"
#include "PluginRuntime.h"
#include "TriggerModule.h"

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
    pluginRuntime_ = std::make_unique<War3Map::QtApp::PluginRuntime>(std::move(context), this);
    pluginRuntime_->AttachPluginsMenu(pluginsMenu_);
    pluginRuntime_->Load(War3Map::QtApp::ScanEditorPlugins());
    RegisterPluginAgentTools();
    if (pluginsButton_) pluginsButton_->setVisible(pluginRuntime_->HasPluginsMenuItems());
}
