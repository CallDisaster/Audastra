#pragma once

#include "EditorProject.h"
#include "MapTestPrepare.h"
#include "Modules/ModuleRegistry.h"
#include "SlotMenus.h"
#include "War3MapCore/Plugins/EventBus.h"
#include "War3MapCore/Plugins/NotificationQueue.h"
#include "War3MapCore/Plugins/SelectionBroadcast.h"
#include "War3MapCore/Plugins/ServiceTable.h"
#include "War3MapCore/Plugins/SlotRegistry.h"
#include "War3MapCore/Services/CommandRegistry.h"

#include <QSettings>

#include <memory>

namespace War3Map::Modules {
class AssetsModule;
class CampaignModule;
class GameUiModule;
class ManagerModule;
class MapSettingsModule;
class MapEntitiesModule;
class SoundsModule;
class ObjectModule;
class TriggerModule;
class VariablesModule;
class WorldModule;
} // namespace War3Map::Modules
namespace War3Map::QtProject { class WorldPickBroker; }

// 组装顺序：工程 → 撤销栈 → 模块注册表，都必须先于主窗口外壳构造（外壳构造时读取注册表并载入布局）。
// 析构顺序相反：外壳先交还模块控件，然后模块释放控件，最后释放工程文档。
struct EditorParts {
    explicit EditorParts(bool persistentSettings);
    ~EditorParts();
    EditorParts(const EditorParts&) = delete;
    EditorParts& operator=(const EditorParts&) = delete;

    void RegisterServices();

    // 插槽登记表和按它建菜单的宿主：先于模块构造，模块和外壳都往里登记自己的菜单项（来源 core）。
    War3Map::Plugins::SlotRegistry slots_;
    War3Map::QtPlugins::SlotMenus slotMenus_{slots_};
    // 事件总线和选中广播：外壳把已有的时刻转发到总线，模块经 ModuleHost 报选中。先于工程构造、晚于工程析构。
    War3Map::Plugins::EventBus events_;
    War3Map::Plugins::SelectionBroadcast selection_{events_};
    // 通知队列（shell.notifications）：右下角通知浮窗的内容。探针和测试里只排队，不建浮窗。
    War3Map::Plugins::NotificationQueue notifications_;
    std::unique_ptr<War3Map::QtProject::EditorProject> project_;
    // 本机布局设置；启动探针与测试不读写用户设置。
    std::unique_ptr<QSettings> shellSettings_;
    War3Map::Shell::ModuleRegistry modules_;
    // 命令表：命令面板、菜单和快捷键共用。
    War3Map::Services::CommandRegistry commandRegistry_;
    // 注册表拥有模块；这里只保留具体类型的访问入口。
    War3Map::Modules::TriggerModule* triggersModule_ = nullptr;
    War3Map::Modules::ObjectModule* objectsModule_ = nullptr;
    War3Map::Modules::VariablesModule* variablesModule_ = nullptr;
    War3Map::Modules::AssetsModule* assetsModule_ = nullptr;
    War3Map::Modules::CampaignModule* campaignModule_ = nullptr;
    War3Map::Modules::ManagerModule* managerModule_ = nullptr;
    War3Map::Modules::MapSettingsModule* settingsModule_ = nullptr;
    War3Map::Modules::MapEntitiesModule* entitiesModule_ = nullptr;
    War3Map::Modules::SoundsModule* soundsModule_ = nullptr;
    War3Map::Modules::WorldModule* worldModule_ = nullptr;
    War3Map::Modules::GameUiModule* gameUiModule_ = nullptr;
    // “在地图中选择”的跨模块会话：归工程所有，晚于模块释放。
    War3Map::QtProject::WorldPickBroker* worldPick_ = nullptr;
    // 服务表：上面这些骨架部件按 id 登记在这里（提供者 core）。组装只在构造函数里做一次，之后不变。
    War3Map::Plugins::ServiceTable services_;
    // mapTest.prepare 的 hook 链（MapTestPrepare.h）：官方插件和危险层插件在启动时挂上，挂完冻结。
    War3Map::QtApp::MapTestPrepareChain mapTestPrepare_{"mapTest.prepare"};
};
