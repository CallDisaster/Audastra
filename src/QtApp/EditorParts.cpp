#include "EditorParts.h"

#include "AssetsModule.h"
#include "CampaignModule.h"
#include "GameUiModule.h"
#include "ManagerModule.h"
#include "MapEntitiesModule.h"
#include "MapSettingsModule.h"
#include "SoundsModule.h"
#include "Modules/PlaceholderModule.h"
#include "ObjectModule.h"
#include "ObjectResourcePickerAdapter.h"
#include "TriggerModule.h"
#include "VariablesModule.h"
#include "War3MapCore/Plugins/CoreEvents.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "War3MapCore/Plugins/ServiceIds.h"
#include "WorldModule.h"
#include "WorldPickBroker.h"

#include <QCoreApplication>
#include <QTimer>
#include <QUndoStack>

namespace {

template <class Module>
Module* Add(War3Map::Shell::ModuleRegistry& registry, std::unique_ptr<Module> module) {
    Module* raw = module.get();
    registry.Register(std::move(module));
    return raw;
}

} // namespace

EditorParts::EditorParts(bool persistentSettings)
    : project_(std::make_unique<War3Map::QtProject::EditorProject>()) {
    // 插槽表先定义好，后面构造的模块和外壳才有地方登记。表写错是组装自己的错误，直接停下。
    if (const auto status = War3Map::Plugins::DefineCoreSlots(slots_); !status.Succeeded())
        qFatal("slot table: %s", status.diagnostics.empty() ? "definition failed" : status.diagnostics.front().message.c_str());
    // 事件的契约同样先定义好。
    for (const auto& status : {War3Map::Plugins::DefineCoreEvents(events_), selection_.DefineEvents()}) {
        if (!status.Succeeded())
            qFatal("event table: %s", status.diagnostics.empty() ? "definition failed" : status.diagnostics.front().message.c_str());
    }
    // 撤销栈归工程所有；模块与外壳只借用。
    project_->triggerUndoStack_ = new QUndoStack(project_.get());
    project_->triggerUndoStack_->setUndoLimit(64);
    for (auto& stack : project_->objectUndoStacks_) {
        stack = new QUndoStack(project_.get());
        stack->setUndoLimit(64);
    }
    if (persistentSettings) {
        shellSettings_ = std::make_unique<QSettings>();
    }
    // 登记顺序即顶栏切换器顺序。
    using War3Map::Shell::PlaceholderModule;
    const QString pending = QCoreApplication::translate("EditorParts", "原生模块尚未接通");
    const auto key = [](Qt::Key k) { return QKeySequence(Qt::ALT | k); };
    // 资源选择器的索引全工程共用一份：物编、界面编辑与触发器参数打开的是同一个缓存。
    const auto resourcePickers = War3Map::QtApp::MakeObjectResourcePickerFactory(*project_);
    triggersModule_ = Add(modules_, std::make_unique<War3Map::Modules::TriggerModule>(*project_));
    triggersModule_->SetResourcePickerFactory(resourcePickers);
    triggersModule_->SetSlotMenus(&slotMenus_);
    objectsModule_ = Add(modules_, std::make_unique<War3Map::Modules::ObjectModule>(*project_));
    objectsModule_->SetResourcePickerFactory(resourcePickers);
    objectsModule_->SetSlotMenus(&slotMenus_);
    variablesModule_ = Add(modules_, std::make_unique<War3Map::Modules::VariablesModule>(*project_));
    soundsModule_ = Add(modules_, std::make_unique<War3Map::Modules::SoundsModule>(*project_));
    assetsModule_ = Add(modules_, std::make_unique<War3Map::Modules::AssetsModule>(*project_));
    assetsModule_->SetSlotMenus(&slotMenus_);
    managerModule_ = Add(modules_, std::make_unique<War3Map::Modules::ManagerModule>(*project_));
    settingsModule_ = Add(modules_, std::make_unique<War3Map::Modules::MapSettingsModule>(*project_));
    entitiesModule_ = Add(modules_, std::make_unique<War3Map::Modules::MapEntitiesModule>(*project_));
    entitiesModule_->SetSlotMenus(&slotMenus_);
    campaignModule_ = Add(modules_, std::make_unique<War3Map::Modules::CampaignModule>(*project_));
    campaignModule_->SetSlotMenus(&slotMenus_);
    modules_.Register(std::make_unique<PlaceholderModule>("ai",
        QCoreApplication::translate("EditorParts", "AI"), "lucide/shield", key(Qt::Key_8), pending));
    worldModule_ = Add(modules_, std::make_unique<War3Map::Modules::WorldModule>(*project_));
    worldModule_->SetResourcePickerFactory(resourcePickers);
    worldModule_->SetSlotMenus(&slotMenus_);
    gameUiModule_ = Add(modules_, std::make_unique<War3Map::Modules::GameUiModule>(*project_));
    gameUiModule_->SetResourcePickerFactory(resourcePickers);
    gameUiModule_->SetSlotMenus(&slotMenus_);
    // 触发器参数的“在地图中选择”经由同一会话交给世界页点选；两个模块互不引用。
    worldPick_ = new War3Map::QtProject::WorldPickBroker(project_.get());
    worldModule_->SetWorldPick(worldPick_);
    triggersModule_->SetWorldPick(worldPick_);
    RegisterServices();
    // 打开地图（编辑基线重置）后稍等界面安定，再在后台建资源索引；启动探针与测试不预热。
    if (persistentSettings) {
        auto* project = project_.get();
        auto* prewarmDelay = new QTimer(project);
        prewarmDelay->setSingleShot(true); prewarmDelay->setInterval(1500);
        QObject::connect(prewarmDelay, &QTimer::timeout, project,
            [project, prewarm = War3Map::QtApp::MakeObjectResourcePrewarm(resourcePickers, project)] {
                if (project->archiveSession_ || project->directorySnapshot_) prewarm();
            });
        QObject::connect(project, &War3Map::QtProject::EditorProject::EditTrackingBaselineChanged,
            prewarmDelay, qOverload<>(&QTimer::start));
    }
}

// 服务表的组装点。登记不上说明组装写错了（id 重复、用了内核保留的名字），直接停下，不带着半张表运行。
void EditorParts::RegisterServices() {
    using War3Map::Plugins::ServiceRecord;
    using War3Map::Plugins::ServiceReplace;
    namespace Id = War3Map::Plugins::ServiceId;
    const auto require = [](const War3Map::Status& status) {
        if (!status.Succeeded())
            qFatal("service table: %s", status.diagnostics.empty() ? "registration failed" : status.diagnostics.front().message.c_str());
    };
    require(services_.Register<War3Map::Shell::ModuleRegistry>(
        {std::string(Id::kShellModules), "1.0.0", "core", "Shell::ModuleRegistry", ServiceReplace::RestrictedLua, false}, &modules_));
    require(services_.Register<War3Map::Services::CommandRegistry>(
        {std::string(Id::kShellCommands), "1.0.0", "core", "Services::CommandRegistry", ServiceReplace::No, true}, &commandRegistry_));
    require(services_.Register<War3Map::QtPlugins::SlotMenus>(
        {std::string(Id::kShellMenus), "1.0.0", "core", "QtPlugins::SlotMenus", ServiceReplace::No, false}, &slotMenus_));
    require(services_.Describe({std::string(Id::kShellContextMenus), "1.0.0", "core",
        "QtPlugins::SlotMenus, the same host as shell.menus", ServiceReplace::No, false}));
    require(services_.Describe({std::string(Id::kShellToolbars), "1.0.0", "core",
        "QtPlugins::SlotLayout, one per page, over the slot table held by shell.menus", ServiceReplace::No, false}));
    require(services_.Describe({std::string(Id::kShellStatus), "1.0.0", "core",
        "QStatusBar of the shell window; its items are still built by hand", ServiceReplace::No, false}));
    require(services_.Register<War3Map::Plugins::EventBus>(
        {std::string(Id::kShellEvents), "1.0.0", "core", "Plugins::EventBus", ServiceReplace::No, true}, &events_));
    require(services_.Register<War3Map::Plugins::SelectionBroadcast>(
        {std::string(Id::kShellSelection), "1.0.0", "core", "Plugins::SelectionBroadcast", ServiceReplace::No, false}, &selection_));
    require(services_.Register<War3Map::Plugins::NotificationQueue>(
        {std::string(Id::kShellNotifications), "1.0.0", "core", "Plugins::NotificationQueue", ServiceReplace::No, false}, &notifications_));
    require(services_.Register<War3Map::QtProject::EditorProject>(
        {std::string(Id::kProjectDocument), "1.0.0", "core", "QtProject::EditorProject", ServiceReplace::No, true}, project_.get()));
    // 撤销栈每类文档一个，归工程所有，外壳的撤销组按前台模块路由；这里只登记一行指过去。
    require(services_.Describe({std::string(Id::kProjectUndo), "1.0.0", "core", "QUndoStack per document, owned by QtProject::EditorProject",
        ServiceReplace::No, true}));
    require(services_.Describe({std::string(Id::kSaveParticipants), "1.0.0", "core", "Services::SaveParticipantRegistry", ServiceReplace::No, false}));
    require(services_.Describe({std::string(Id::kScriptSections), "1.0.0", "core", "ScriptSectionRegistry", ServiceReplace::No, false}));
    require(services_.Describe({std::string(Id::kWorldRenderBackend), "2.0.0", "core", "War3RenderV2", ServiceReplace::Native, false}));
    require(services_.Describe({std::string(Id::kWorldLighting), "1.0.0", "core", "AudastraLightingV1 (WorldLightingProvider)",
        ServiceReplace::Native, false}));
    require(services_.Describe({std::string(Id::kAgentTools), "1.0.0", "core", "LiveEditorTools and the standalone MCP tool list", ServiceReplace::No, false}));
    require(services_.Register<War3Map::QtApp::MapTestPrepareChain>(
        {std::string(Id::kMapTestPrepare), "1.0.0", "core", "MainWindow::StartMapTest, before hooks only", ServiceReplace::Unsafe, true},
        &mapTestPrepare_));
}

EditorParts::~EditorParts() = default;
