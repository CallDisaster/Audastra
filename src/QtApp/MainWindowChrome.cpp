#include "MainWindow.h"
#include "TriggerLuaScripts.h"
#include "ProjectLuaFolder.h"
#include "AudastraVersion.generated.h"
#include "MapSettingsModule.h"
#include "SoundsModule.h"

#include "AssetsModule.h"
#include "Brand/ApplicationBrand.h"
#include "Icons/SvgIcons.h"
#include "ObjectModule.h"
#include "Shell/HeaderBar.h"
#include "TriggerModule.h"
#include "VariablesModule.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "Widgets/BackgroundTasks.h"
#include "Widgets/PopoverSurface.h"
#include "Widgets/ProblemList.h"
#include "Widgets/SearchField.h"
#include "HelpDialog.h"

#include <QAction>
#include <QTimer>
#include <QActionGroup>
#include <QColor>
#include <QCoreApplication>
#include <QDockWidget>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>

#include <string>
#include <string_view>
#include <utility>

// 外壳上的应用操作：顶栏（文件 / 保存 / 撤销重做 / 地图 / 布局 / 设置）、状态栏与诊断面板，
// 以及模块信号到工程生命周期的连接。没有侧栏与菜单栏，所有入口都在一行顶栏里。
namespace {

constexpr char kThemeKey[] = "ui/theme";

QAction* MenuAction(QObject* parent, const QString& icon, const QString& text, const QString& tip = {}) {
    auto* action = new QAction(War3Map::UiKit::SvgIcon(icon), text, parent);
    action->setToolTip(tip.isEmpty() ? text : tip);
    return action;
}

// 顶栏下拉菜单的登记：菜单项不直接加进 QMenu，而是登记到它的插槽（来源 core），全部登记完由 Fill() 按插槽清单一次填进去；
// 分隔线由分组决定。组内顺序按登记的先后给（10、20、30……），所以下面写的先后就是菜单里的先后。
class MenuSlot final {
public:
    MenuSlot(War3Map::QtPlugins::SlotMenus& menus, std::string_view slot, QMenu* menu, std::string_view firstGroup)
        : menus_(menus), slot_(slot), menu_(menu), group_(firstGroup) {}

    // 换到下一个分组（原来菜单里的一条分隔线）。
    void Group(std::string_view group) {
        group_ = std::string(group);
        next_ = 10;
    }

    // 建一个还没进菜单的项，父对象是菜单本身（和 QMenu::addAction 建出来的一样）。设好名字、快捷键后用 Command 或 Item 登记。
    [[nodiscard]] QAction* New(const QString& text) { return new QAction(text, menu_); }
    template <class Receiver, class Callable>
    [[nodiscard]] QAction* New(const QString& text, Receiver* receiver, Callable&& callable) {
        auto* action = New(text);
        QObject::connect(action, &QAction::triggered, receiver, std::forward<Callable>(callable));
        return action;
    }
    template <class Receiver, class Callable>
    [[nodiscard]] QAction* New(const QIcon& icon, const QString& text, Receiver* receiver, Callable&& callable) {
        auto* action = New(text, receiver, std::forward<Callable>(callable));
        action->setIcon(icon);
        return action;
    }

    // 登记一项命令：贡献 id 就是命令 id。标题和 objectName 取登记这一刻动作上的值。
    QAction* Command(std::string_view commandId, QAction* action) { return Add(std::string(commandId), action, commandId); }
    // 登记一项不在命令表里的（勾选项、子菜单的 menuAction）。
    QAction* Item(std::string_view id, QAction* action) { return Add(std::string(id), action, {}); }

    void Fill() { (void)menus_.Populate(*menu_, slot_); }

private:
    QAction* Add(std::string id, QAction* action, std::string_view command) {
        const auto status = menus_.AddAction(slot_, group_, next_, std::move(id), action, command);
        // 内置菜单登记不上是这张表自己写错了（id 重复、分组名不对），启动即暴露。
        if (!status.Succeeded())
            qFatal("menu slot %s: %s", slot_.c_str(), status.diagnostics.empty() ? "registration failed" : status.diagnostics.front().message.c_str());
        next_ += 10;
        return action;
    }

    War3Map::QtPlugins::SlotMenus& menus_;
    std::string slot_;
    QMenu* menu_;
    std::string group_;
    int next_ = 10;
};

} // namespace

void MainWindow::ConnectModules() {
    connect(settingsModule_, &War3Map::Modules::MapSettingsModule::DraftChanged, this, &MainWindow::UpdateWindowTitle);
    connect(soundsModule_, &War3Map::Modules::SoundsModule::DraftChanged, this, &MainWindow::UpdateWindowTitle);
    connect(settingsModule_, &War3Map::Modules::MapSettingsModule::SettingsEdited, this, [this]() {
        UpdateEditDirtyFlags();
        ScheduleRecovery();
        UpdateExportAvailability();
    });
    connect(triggersModule_, &War3Map::Modules::TriggerModule::DraftEdited, this, &MainWindow::ScheduleRecovery);
    connect(triggersModule_->LuaScripts(), &War3Map::Modules::TriggerLuaScripts::DraftEdited,
        this, &MainWindow::UpdateLuaReloadPending);
    connect(triggersModule_->LuaScripts(), &War3Map::Modules::TriggerLuaScripts::HLuaActionRequested,
        this, &MainWindow::HLuaAction);
    connect(triggersModule_, &War3Map::Modules::TriggerModule::UiRootRequested, this, &MainWindow::SelectUiDataRoot);
    connect(objectsModule_, &War3Map::Modules::ObjectModule::DocumentEdited, this, [this]() {
        UpdateEditDirtyFlags();
        ScheduleRecovery();
        UpdateExportAvailability();
    });
    connect(objectsModule_, &War3Map::Modules::ObjectModule::DocumentsChanged, this, [this]() {
        UpdateExportAvailability();
        UpdateStatusBar();
    });
    connect(objectsModule_, &War3Map::Modules::ObjectModule::GameRootRequested, this, &MainWindow::SelectGameRoot);
    connect(objectsModule_, &War3Map::Modules::ObjectModule::ContextChanged, this, &MainWindow::UpdateBreadcrumb);
    connect(project_.get(), &War3Map::QtProject::EditorProject::ImportsEdited, this, &MainWindow::ScheduleRecovery);
    connect(project_.get(), &War3Map::QtProject::EditorProject::PendingTerrainCommitStateChanged, this, [this](bool pending) {
        // 信号在提交收尾的中途发出，让那一步走完再接着做
        if (!pending && afterTerrain_) QTimer::singleShot(0, this, &MainWindow::ContinueAfterTerrain);
    });
    connect(project_.get(), &War3Map::QtProject::EditorProject::ImportsChanged, this, &MainWindow::UpdateLuaReloadPending);
    connect(project_.get(), &War3Map::QtProject::EditorProject::LuaSourceChanged, this, [this] {
          UpdateEditDirtyFlags();
        luaFileDiffRevision_.reset();
        UpdateLuaReloadPending();
        if (project_->LuaFolderSource().Missing()) ShowStatusMessage(tr("外部文件夹不存在，使用地图内Lua"));
        if (luaFileReload_ && luaAutoReloadAction_ && luaAutoReloadAction_->isChecked()
              && !triggersModule_->LuaScripts()->HasPendingDraft()) {
              luaFileAutoReloadPending_ = true;
              if (luaReloadPoll_ && !luaReloadPoll_->isActive()) luaReloadPoll_->start();
          }
    });
    connect(this, &ShellWindow::CurrentModuleChanged, this, [this](const War3Map::Shell::ModuleId& id) {
        UpdateBreadcrumb();
        if (id == "variables") RefreshVariablesPage();
    });
}

void MainWindow::BuildHeader() {
    auto* header = Header();

    globalSearch_ = new QLineEdit;
    globalSearch_->setObjectName("globalSearch");
    globalSearch_->setPlaceholderText(tr("搜索工程…"));
    globalSearch_->setClearButtonEnabled(true);
    War3Map::UiKit::InstallSearchIcon(globalSearch_);
    globalSearch_->setMinimumWidth(130);
    globalSearch_->setMaximumWidth(230);
    globalSearch_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    // 停止输入 200 毫秒后再筛选：物编与触发器目录每次筛选都要过一遍全部行，逐字筛选在大图上会卡住输入。
    auto* searchDelay = new QTimer(globalSearch_);
    searchDelay->setSingleShot(true);
    searchDelay->setInterval(200);
    connect(searchDelay, &QTimer::timeout, this, [this] {
        const QString text = globalSearch_->text();
        objectsModule_->SetSearchText(text);
        triggersModule_->SetSearchText(text);
    });
    connect(globalSearch_, &QLineEdit::textChanged, searchDelay, [searchDelay] { searchDelay->start(); });
    header->AddWidget(globalSearch_);
    header->AddSeparator();

    // 文件：打开 / 保存 / 另存 / 构建。
    auto* fileMenu = new QMenu(this);
    fileMenu->setObjectName(QStringLiteral("applicationFileMenu"));
    namespace SlotId = War3Map::Plugins::SlotId;
    namespace SlotGroup = War3Map::Plugins::SlotGroup;
    MenuSlot fileItems(slotMenus_, SlotId::kMenuFile, fileMenu, SlotGroup::kFileOpen);
    auto* newMap = fileItems.New(tr("新建地图…"), this, &MainWindow::CreateNewMap);
    newMap->setObjectName("createMapAction");
    newMap->setShortcut(QKeySequence::New);
    RegisterCommandAction("file.new.map", newMap, tr("工程"));
    fileItems.Command("file.new.map", newMap);
    auto* luaTutorial = fileItems.New(tr("新建 Lua 教程地图…"), this, &MainWindow::CreateLuaTutorialMap);
    luaTutorial->setObjectName("createLuaTutorialMapAction");
    luaTutorial->setToolTip(tr("生成一张带分课 Lua 脚本和 exec-lua 入口的示例地图，按 F9 即可试玩与热重载"));
    RegisterCommandAction("file.new.lua-tutorial", luaTutorial, tr("工程"));
    fileItems.Command("file.new.lua-tutorial", luaTutorial);
    auto* openMap = fileItems.New(War3Map::UiKit::SvgIcon("lucide/folder-open"), tr("打开地图…"), this, &MainWindow::OpenMapArchive);
    openMap->setObjectName(QStringLiteral("openMapAction"));
    openMap->setShortcut(QKeySequence::Open);
    openMap->setToolTip(tr("直接打开 Warcraft III 地图归档（*.w3x / *.w3m）"));
    RegisterCommandAction("file.open.map", openMap, tr("工程"));
    fileItems.Command("file.open.map", openMap);
    SetupRecentMapsMenu(fileMenu);
    fileItems.Item("file.recent", recentMapsMenu_->menuAction());
    RegisterCommandAction("file.open.workspace", fileItems.Command("file.open.workspace",
        fileItems.New(War3Map::UiKit::SvgIcon("lucide/folder"), tr("打开展开目录…"), this, &MainWindow::OpenWorkspace)), tr("工程"));
    RegisterCommandAction("file.open.project", fileItems.Command("file.open.project",
        fileItems.New(tr("打开工程…"), this, &MainWindow::OpenEditorProject)), tr("工程"));
    RegisterCommandAction("file.restore", fileItems.Command("file.restore",
        fileItems.New(tr("恢复编辑…"), this, &MainWindow::RestoreRecovery)), tr("工程"));
    fileItems.Group(SlotGroup::kFileMap);
    // 与 WE 一致：Ctrl+S 保存地图（重建脚本、重新打包、写回原图并备份）；工程文件是次要的编辑状态存档。
    saveMapInPlaceAction_ = MenuAction(this, "lucide/save", tr("保存地图"), tr("保存地图 · Ctrl+S"));
    saveMapInPlaceAction_->setObjectName("saveMapAction");
    saveMapInPlaceAction_->setShortcut(QKeySequence::Save);
    saveMapInPlaceAction_->setShortcutContext(Qt::ApplicationShortcut);
    saveMapInPlaceAction_->setToolTip(tr("重建并检查游戏脚本，重新打包后写回打开的地图；备份目录和保留数量可在应用设置中调整"));
    saveMapInPlaceAction_->setEnabled(false);
    connect(saveMapInPlaceAction_, &QAction::triggered, this, &MainWindow::SaveMapInPlace);
    fileItems.Command("file.save.map", saveMapInPlaceAction_);
    saveMapAction_ = fileItems.New(tr("另存地图为…"), this, &MainWindow::SaveAsMap);
    saveMapAction_->setObjectName("saveMapCopyAction");
    saveMapAction_->setShortcut(QKeySequence::SaveAs);
    saveMapAction_->setToolTip(tr("重建并检查游戏脚本后写出新的地图文件"));
    saveMapAction_->setEnabled(false);
    fileItems.Command("file.save.map.copy", saveMapAction_);
    RegisterCommandAction("file.save.map", saveMapInPlaceAction_, tr("工程"));
    RegisterCommandAction("file.save.map.copy", saveMapAction_, tr("工程"));
    auto* calculateShadows = fileItems.New(tr("计算阴影并保存"));
    calculateShadows->setObjectName("calculateTerrainShadowsAction");
    calculateShadows->setToolTip(tr("按当前地形和装饰物模型重新计算静态阴影，然后保存地图"));
    calculateShadows->setEnabled(false);
    connect(calculateShadows, &QAction::triggered, this, [this] {
        (void)RunMapSave({}, true, true, false, false, War3Map::Services::TerrainMinimapSaveChoice::Automatic, true,
            War3Map::Services::MapRuntimeSavePurpose::Normal, MinimapRiskSave::Ask);
    });
    RegisterCommandAction("map.terrain.shadows", calculateShadows, tr("地形"));
    fileItems.Command("map.terrain.shadows", calculateShadows);
    testMapAction_ = MenuAction(this, "lucide/play", tr("测试"), tr("测试地图 · F9"));
    testMapAction_->setObjectName(QStringLiteral("testMapAction"));
    testMapAction_->setShortcut(QKeySequence(Qt::Key_F9));
    testMapAction_->setShortcutContext(Qt::ApplicationShortcut);
    testMapAction_->setToolTip(tr("用当前内容生成独立测试副本并启动 Warcraft III；保留原图和未保存编辑"));
    testMapAction_->setEnabled(false);
    connect(testMapAction_, &QAction::triggered, this, &MainWindow::TestMap);
    fileItems.Command("map.test", testMapAction_);
    RegisterCommandAction("map.test", testMapAction_, tr("地图"));
    matchTestAction_ = fileItems.New(tr("多开测试…"), this, &MainWindow::TestMatch);
    matchTestAction_->setObjectName(QStringLiteral("matchTestAction"));
    matchTestAction_->setToolTip(tr("在这台电脑上开几个游戏窗口，一起打一局"));
    matchTestAction_->setEnabled(false);
    fileItems.Command("map.test.match", matchTestAction_);
    RegisterCommandAction("map.test.match", matchTestAction_, tr("地图"));
    luaReloadAction_ = MenuAction(this, "lucide/rotate-ccw", tr("热重载"), tr("热重载当前 Lua 测试"));
    luaReloadAction_->setObjectName("luaTestReloadAction"); luaReloadAction_->setEnabled(false);
    connect(luaReloadAction_, &QAction::triggered, this, [this] { (void)LuaTestReload(true); });
    fileItems.Command("map.test.lua.reload", luaReloadAction_);
    RegisterCommandAction("map.test.lua.reload", luaReloadAction_, tr("地图"));
    luaAutoReloadAction_ = fileItems.New(tr("保存后自动热重载"));
    luaAutoReloadAction_->setObjectName("luaTestAutoReloadAction"); luaAutoReloadAction_->setCheckable(true);
    fileItems.Item("mapTest.autoHotReload", luaAutoReloadAction_);
    luaAutoReloadAction_->setChecked(QSettings{}.value("mapTest/autoHotReload", false).toBool());
    connect(luaAutoReloadAction_, &QAction::toggled, this, [](bool enabled) { QSettings{}.setValue("mapTest/autoHotReload", enabled); });
    auto* enableReload = fileItems.Item("mapTest.hotReloadEnabled", fileItems.New(tr("Lua 测试启用热重载")));
    enableReload->setCheckable(true); enableReload->setChecked(QSettings{}.value("mapTest/hotReloadEnabled", true).toBool());
    connect(enableReload, &QAction::toggled, this, [](bool enabled) { QSettings{}.setValue("mapTest/hotReloadEnabled", enabled); });
    // 手写 Lua（exec-lua 入口）地图的测试运行环境：自带环境可热重载；YDWE 引擎提供 jass.japi 等扩展模块。
    auto* ydweLua = fileItems.New(tr("Lua 测试使用 YDWE 引擎"));
    ydweLua->setObjectName("luaTestYdweEngineAction"); ydweLua->setCheckable(true);
    fileItems.Item("mapTest.luaEngine.ydwe", ydweLua);
    ydweLua->setToolTip(tr("默认使用 Audastra 自带 Lua 环境（可热重载）；地图需要 jass.japi 等 YDWE 模块时勾选"));
    ydweLua->setChecked(QSettings{}.value("mapTest/luaEngine").toString() == QLatin1String("ydwe"));
    connect(ydweLua, &QAction::toggled, this, [](bool enabled) {
        QSettings{}.setValue("mapTest/luaEngine", enabled ? QStringLiteral("ydwe") : QStringLiteral("owned"));
    });
    fileItems.Group(SlotGroup::kFileProject);
    saveProjectAction_ = MenuAction(this, "lucide/save", tr("保存工程"), tr("保存工程（编辑状态存档）"));
    saveProjectAction_->setObjectName("saveEditorProjectAction");
    saveProjectAction_->setEnabled(false);
    connect(saveProjectAction_, &QAction::triggered, this, &MainWindow::SaveEditorProject);
    fileItems.Command("file.save.project", saveProjectAction_);
    RegisterCommandAction("file.save.project", saveProjectAction_, tr("工程"));
    auto* saveAs = fileItems.New(tr("另存工程…"), this, &MainWindow::SaveEditorProjectAs);
    saveAs->setObjectName("saveEditorProjectAsAction");
    RegisterCommandAction("file.save.project.copy", saveAs, tr("工程"));
    fileItems.Command("file.save.project.copy", saveAs);
    fileItems.Group(SlotGroup::kFileBuild);
    buildMapAction_ = fileItems.New(tr("构建地图"), this, &MainWindow::CheckGameBuild);
    buildMapAction_->setObjectName("buildGameMapAction");
    buildMapAction_->setEnabled(false);
    fileItems.Command("project.build", buildMapAction_);
    exportAction_ = fileItems.New(tr("导出旁路候选"), this, &MainWindow::ExportCandidate);
    exportAction_->setObjectName("exportCandidateAction");
    exportAction_->setEnabled(false);
    fileItems.Command("project.export.candidate", exportAction_);
    RegisterCommandAction("project.build", buildMapAction_, tr("检查"));
    RegisterCommandAction("project.export.candidate", exportAction_, tr("工程"));
    fileItems.Fill();
    // 窗口级快捷键：和原来一样，先进菜单、再挂到窗口上。
    addAction(newMap);
    fileMenu->setToolTipsVisible(true);
    auto* file = MenuAction(this, "lucide/file", tr("文件"));
    file->setMenu(fileMenu);
    header->AddAction(file)->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    auto* saveButton = header->AddAction(saveMapInPlaceAction_);
    saveButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    saveButton->setProperty("headerKeepIcon", true);
    auto* testButton = header->AddAction(testMapAction_);
    testButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    testButton->setProperty("headerKeepIcon", true);
    // 与 ApplyLuaReloadButtonState 一致：始终带文字，窄窗口由顶栏统一收成图标。
    header->AddAction(luaReloadAction_)->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    addAction(openMap);
    addAction(saveAs);
    header->AddSeparator();
    BackAction()->setIcon(War3Map::UiKit::SvgIcon("lucide/arrow-left"));
    ForwardAction()->setIcon(War3Map::UiKit::SvgIcon("lucide/arrow-right"));
    BackAction()->setToolTip(tr("后退 · Alt+← · 鼠标后退键"));
    ForwardAction()->setToolTip(tr("前进 · Alt+→ · 鼠标前进键"));
    header->AddAction(BackAction());
    header->AddAction(ForwardAction());
    header->AddAction(UndoAction());
    header->AddAction(RedoAction());
    header->AddSeparator();

    // 地图：地图数据与检查（原版“高级”菜单的地图级操作后续在此补齐）。
    auto* mapMenu = new QMenu(this);
    MenuSlot mapItems(slotMenus_, SlotId::kMenuMap, mapMenu, SlotGroup::kMapMain);
    mapDataAction_ = mapItems.New(tr("地图数据"), this, &MainWindow::ShowMapData);
    mapDataAction_->setObjectName("mapDataAction");
    mapDataAction_->setEnabled(false);
    RegisterCommandAction("map.data", mapDataAction_, tr("地图"));
    mapItems.Command("map.data", mapDataAction_);
    auto* mapSize = mapItems.New(tr("地图体积分析…"), this, &MainWindow::ShowMapSizeAnalysis);
    mapSize->setObjectName("mapSizeAnalysisAction");
    mapSize->setToolTip(tr("只统计会话中的命名成员与资源修改；显示逻辑字节大小和覆盖范围"));
    RegisterCommandAction("map.size-analysis", mapSize, tr("地图"));
    mapItems.Command("map.size-analysis", mapSize);
    // 这两项只是切到对应模块，执行的是模块自己的命令。
    mapItems.Command("module.map-settings", mapItems.New(tr("地图设置"), this,
        [this]() { ExecuteCommand("module.map-settings"); }));
    mapItems.Command("module.entities", mapItems.New(tr("地图实例、区域与镜头"), this,
        [this]() { ExecuteCommand("module.entities"); }));
    RegisterCommandAction("map.lua-target", mapItems.Command("map.lua-target", mapItems.New(tr("选择 Lua 保存档案…"),
        this, &MainWindow::SelectLuaMapTarget)), tr("地图"));
    RegisterCommandAction("map.lua-target.clear", mapItems.Command("map.lua-target.clear", mapItems.New(tr("清除 Lua 保存档案"),
        this, &MainWindow::ClearLuaMapTarget)), tr("地图"));
    RegisterCommandAction("project.validate", mapItems.Command("project.validate",
        mapItems.New(tr("验证工作区"), this, &MainWindow::ValidateWorkspace)), tr("检查"));
    mapItems.Fill();
    auto* map = MenuAction(this, "lucide/map", tr("地图"));
    map->setMenu(mapMenu);
    header->AddAction(map)->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    header->AddAction(LayoutAction());
    // 专注模式（F11）由外壳提供：命令面板里也能找到。
    RegisterCommandAction("view.focus", FocusAction(), tr("视图"));

    // 设置：本机资源目录与主题。
    auto* settingsMenu = new QMenu(this);
    MenuSlot settingsItems(slotMenus_, SlotId::kMenuSettings, settingsMenu, SlotGroup::kSettingsApplication);
    auto* applicationSettings = settingsItems.New(tr("应用设置…"), this, &MainWindow::ShowApplicationSettings);
    applicationSettings->setObjectName("applicationSettingsAction");
    RegisterCommandAction("settings.application", applicationSettings, tr("设置"));
    settingsItems.Command("settings.application", applicationSettings);
    auto* updates = settingsItems.New(tr("检查更新…"), this, &MainWindow::ShowUpdates);
    updates->setObjectName(QStringLiteral("applicationUpdatesAction"));
    RegisterCommandAction("settings.updates", updates, tr("设置"));
    settingsItems.Command("settings.updates", updates);
    settingsItems.Group(SlotGroup::kSettingsPaths);
    RegisterCommandAction("settings.game", settingsItems.Command("settings.game",
        settingsItems.New(tr("Warcraft III 安装目录…"), this, &MainWindow::SelectGameRoot)), tr("设置"));
    RegisterCommandAction("settings.resources", settingsItems.Command("settings.resources",
        settingsItems.New(tr("扩展资源目录…"), this, &MainWindow::SelectExtraIconDir)), tr("设置"));
    RegisterCommandAction("settings.triggers", settingsItems.Command("settings.triggers",
        settingsItems.New(tr("YDWE / 触发器定义目录…"), this, &MainWindow::SelectUiDataRoot)), tr("设置"));
    settingsItems.Group(SlotGroup::kSettingsAppearance);
    // 主题子菜单的内容是主题清单，不是插槽；这里只登记子菜单这一项。
    auto* themeMenu = new QMenu(tr("主题"), settingsMenu);
    settingsItems.Item("settings.theme", themeMenu->menuAction());
    auto* themes = new QActionGroup(themeMenu);
    for (const QString& id : War3Map::UiKit::ThemeManager::ThemeIds()) {
        auto* action = themeMenu->addAction(War3Map::UiKit::ThemeManager::ThemeLabel(id));
        action->setCheckable(true);
        action->setData(id);
        themes->addAction(action);
        connect(action, &QAction::triggered, this, [this, id]() {
            themeManager_->ApplyTheme(id);
            if (startupMode_ == StartupMode::Normal) QSettings().setValue(kThemeKey, id);
        });
        RegisterCommandAction("settings.theme." + id.toStdString(), action, tr("主题"));
    }
    connect(themeMenu, &QMenu::aboutToShow, this, [this, themes]() {
        for (QAction* action : themes->actions()) {
            action->setChecked(action->data().toString() == themeManager_->CurrentThemeId());
        }
    });
    settingsItems.Group(SlotGroup::kSettingsAbout);
    auto* about = settingsItems.New(tr("关于 Audastra"), this, &MainWindow::ShowAbout);
    about->setObjectName(QStringLiteral("applicationAboutAction"));
    RegisterCommandAction("application.about", about, tr("帮助"));
    settingsItems.Command("application.about", about);
    settingsItems.Fill();
    auto* settings = MenuAction(this, "lucide/settings-2", tr("设置"));
    settings->setMenu(settingsMenu);
    header->AddAction(settings);
    auto* helpMenu = new QMenu(this);
    MenuSlot helpItems(slotMenus_, SlotId::kMenuHelp, helpMenu, SlotGroup::kHelpMain);
    auto* usage = helpItems.New(tr("使用帮助"), this, &MainWindow::ShowHelp);
    usage->setObjectName(QStringLiteral("applicationHelpAction"));
    usage->setShortcut(QKeySequence::HelpContents);
    usage->setShortcutContext(Qt::ApplicationShortcut);
    RegisterCommandAction("application.help", usage, tr("帮助"));
    helpItems.Command("application.help", usage);
    auto* feedback = helpItems.New(tr("反馈…"), this, &MainWindow::ShowFeedback);
    feedback->setObjectName(QStringLiteral("applicationFeedbackAction"));
    RegisterCommandAction("application.feedback", feedback, tr("帮助"));
    helpItems.Command("application.feedback", feedback);
    auto* errorReport = helpItems.New(tr("导出错误报告…"), this, &MainWindow::ShowErrorReport);
    errorReport->setObjectName(QStringLiteral("applicationErrorReportAction"));
    RegisterCommandAction("application.error_report", errorReport, tr("帮助"));
    helpItems.Command("application.error_report", errorReport);
    auto* logFolder = helpItems.New(tr("打开日志文件夹"), this, &MainWindow::OpenLogFolder);
    logFolder->setObjectName(QStringLiteral("applicationLogFolderAction"));
    RegisterCommandAction("application.log_folder", logFolder, tr("帮助"));
    helpItems.Command("application.log_folder", logFolder);
    helpItems.Fill();
    addAction(usage);
    auto* help = MenuAction(this, "lucide/circle-help", tr("帮助"));
    help->setMenu(helpMenu);
    header->AddAction(help);
    // 插件：只放第三方插件登记的操作（插槽 menus.plugins），弹出时现填；没有插件往里放东西时不显示。
    pluginsMenu_ = new QMenu(this);
    pluginsMenu_->setObjectName(QStringLiteral("pluginsMenu"));
    auto* plugins = MenuAction(this, "lucide/puzzle", tr("插件"));
    plugins->setObjectName(QStringLiteral("pluginsMenuAction"));
    plugins->setMenu(pluginsMenu_);
    pluginsButton_ = header->AddAction(plugins);
    pluginsButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    pluginsButton_->hide();
    changesAction_ = MenuAction(this, "lucide/git-branch", tr("修改"));
    changesAction_->setObjectName("projectChangesAction");
    changesAction_->setCheckable(true);
    connect(changesAction_, &QAction::triggered, this, &MainWindow::ShowChangesPanel);
    RegisterCommandAction("project.changes", changesAction_, tr("工程"));
    header->AddAction(changesAction_)->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    roomAction_ = MenuAction(this, "lucide/users", tr("联机"));
    roomAction_->setObjectName("roomAction");
    roomAction_->setCheckable(true);
    connect(roomAction_, &QAction::triggered, this, &MainWindow::ToggleRoomPanel);
    RegisterCommandAction("room.panel", roomAction_, tr("联机"));
    header->AddAction(roomAction_)->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    auto* assistant = MenuAction(this, "lucide/sparkles", tr("助手"));
    assistant->setObjectName("agentWorkspaceAction");
    assistant->setCheckable(true);
    assistant->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+A")));
    connect(assistant, &QAction::triggered, this, &MainWindow::ToggleAgentWorkspace);
    RegisterCommandAction("assistant.open", assistant, tr("助手"));
    addAction(assistant);
    auto* assistantButton = header->AddAction(assistant);
    assistantButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    assistantButton->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(assistantButton, &QWidget::customContextMenuRequested, this,
        [this, assistantButton](const QPoint& at) { ShowAssistantMenu(assistantButton->mapToGlobal(at)); });
}

void MainWindow::BuildStatusBar() {
    // 后台任务（地形、模型、资源索引等）放在状态栏最左的常驻位置；没有任务时隐藏。
    AddStatusWidget(new War3Map::UiKit::BackgroundTaskIndicator);
    breadcrumb_ = new QLabel(tr("概览"));
    breadcrumb_->setObjectName("breadcrumb");
    statusModCount_ = new QLabel(tr("修改: 0"));
    statusModCount_->setObjectName(QStringLiteral("statusModCount"));
    statusConfig_ = new QLabel(tr("未打开地图"));
    statusConfig_->setObjectName(QStringLiteral("statusConfig"));
    // WarVK 联动状态只在作者的测试开了联动时显示。
    statusLiveLink_ = new QLabel;
    statusLiveLink_->setObjectName(QStringLiteral("warvkLiveLinkStatus"));
    AddStatusWidget(breadcrumb_);
    AddStatusWidget(statusModCount_);
    AddStatusWidget(statusConfig_);
    AddStatusWidget(statusLiveLink_);
    statusLiveLink_->hide();
}

namespace {
const War3Map::Plugins::SlotRegistry::Items::Entry& ShellPanelEntry(const War3Map::Plugins::SlotRegistry& registry, std::string_view id) {
    const auto* slot = registry.Find(War3Map::Plugins::SlotId::kPanelsShell);
    const auto* entry = slot ? slot->items.Find("core", id) : nullptr;
    // 没登记就建面板是代码写错了。
    if (!entry) qFatal("shell panel %s is not registered", std::string(id).c_str());
    return *entry;
}
} // namespace

void MainWindow::RegisterShellPanels() {
    namespace SlotGroup = War3Map::Plugins::SlotGroup;
    const auto add = [this](std::string_view group, int order, std::string_view id, const QString& title, const char* objectName) {
        War3Map::Plugins::SlotItem item;
        item.group = std::string(group);
        item.order = order;
        item.title = title.toStdString();
        item.objectName = objectName;
        const auto status = slots_.Contribute(War3Map::Plugins::SlotId::kPanelsShell, "core", std::string(id), std::move(item));
        if (!status.Succeeded())
            qFatal("shell panels: %s", status.diagnostics.empty() ? "registration failed" : status.diagnostics.front().message.c_str());
    };
    add(SlotGroup::kPanelBottom, 10, "diagnostics", tr("诊断"), "diagnosticsDock");
    add(SlotGroup::kPanelRight, 10, "changes", tr("修改"), "projectChangesDock");
    add(SlotGroup::kPanelRight, 20, "assistant", tr("AI 助手"), "agentWorkspaceDock");
    add(SlotGroup::kPanelRight, 30, "room", tr("联机"), "roomDock");
}

QDockWidget* MainWindow::NewShellPanel(std::string_view id) {
    const auto& entry = ShellPanelEntry(slots_, id);
    auto* dock = new QDockWidget(QString::fromStdString(entry.item.title), this);
    dock->setObjectName(QString::fromStdString(entry.item.objectName));
    return dock;
}

void MainWindow::DockShellPanel(std::string_view id, QDockWidget* dock) {
    const auto& entry = ShellPanelEntry(slots_, id);
    addDockWidget(entry.item.group == War3Map::Plugins::SlotGroup::kPanelBottom ? Qt::BottomDockWidgetArea : Qt::RightDockWidgetArea, dock);
}

void MainWindow::BuildDiagnosticsView() {
    auto* dock = NewShellPanel("diagnostics");
    // 与 VS 错误列表相同：错误 / 警告 / 消息开关带计数，按级别列筛选。
    auto* list = new War3Map::UiKit::ProblemList(dock);
    list->setObjectName("diagnosticsList");
    list->SetSourceModel(project_->diagnosticsModel_, [](const QAbstractItemModel& model, int row) {
        return War3Map::UiKit::ProblemList::SeverityFromText(model.index(row, 0).data().toString());
    });
    connect(list, &War3Map::UiKit::ProblemList::ActionTriggered, this, [this](const QModelIndex& index) {
        if (index.siblingAtColumn(1).data().toString() == tr("地图运行库")
            && index.siblingAtColumn(2).data().toString() == QLatin1String("RUNTIME_UPGRADE_REQUIRED"))
            ApplyRuntimeUpgrade([this] { (void)SaveOpenMap(); }); // 换的是地图的运行库，停在战役页也存地图
        if (const auto plugin = PluginDataNoticePlugin(index); !plugin.isEmpty()) ShowPluginData(plugin);
        if (index.siblingAtColumn(1).data().toString() == tr("插件状态")) ShowApplicationSettings();
    });
    // 不在的插件留下的数据：开图、保存提交后和资源变化（移除插件数据、撤销）后重算提示。
    connect(project_.get(), &War3Map::QtProject::EditorProject::EditTrackingBaselineChanged, this, &MainWindow::RefreshPluginDataNotices);
    connect(project_.get(), &War3Map::QtProject::EditorProject::ImportsChanged, this, &MainWindow::RefreshPluginDataNotices);
    // 开图会清空问题列表，插件启动提示跟着重新放回去。
    connect(project_.get(), &War3Map::QtProject::EditorProject::EditTrackingBaselineChanged, this, &MainWindow::RefreshPluginStartupNotices);
    connect(project_.get(), &War3Map::QtProject::EditorProject::TriggerDocumentChanged, this, &MainWindow::RefreshRuntimeCompatibility);
    connect(project_.get(), &War3Map::QtProject::EditorProject::UiLibrariesChanged, this, &MainWindow::RefreshRuntimeCompatibility);
    // 运行库兼容只看函数库、脚本和运行库批准；只动了界面描述、模型、贴图或声音时不必重查。ImportsEdited 紧随 ImportsChanged，不再重复。
    connect(project_.get(), &War3Map::QtProject::EditorProject::ImportsChanged, this, [this] {
        using Use = War3Map::QtProject::EditorProject::ImportUse;
        if (!project_->ImportChangeOnly({Use::UiDescription, Use::Model, Use::Texture, Use::Sound})) RefreshRuntimeCompatibility();
    });
    connect(project_.get(), &War3Map::QtProject::EditorProject::EditTrackingBaselineChanged, this, &MainWindow::RefreshRuntimeCompatibility);
    dock->setWidget(list);
    DockShellPanel("diagnostics", dock);
    resizeDocks({dock}, {170}, Qt::Vertical);
    dock->hide();
    // 问题入口在状态栏：点击展开 / 收起诊断面板。
    auto* toggle = new QToolButton;
    toggle->setObjectName("diagnosticsToggle");
    toggle->setCheckable(true);
    toggle->setToolTip(tr("错误列表"));
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setAutoRaise(true);
    connect(toggle, &QToolButton::toggled, dock, &QDockWidget::setVisible);
    connect(dock, &QDockWidget::visibilityChanged, toggle, [toggle, dock] {
        const QSignalBlocker blocker(toggle);
        toggle->setChecked(dock->isVisible());
    });
    // 和 VS 状态栏一样直接显示错误、警告数量；有错误时用错误图标。
    const auto updateCounts = [this, toggle, list] {
        using War3Map::UiKit::ProblemSeverity;
        const int errors = list->Count(ProblemSeverity::Error);
        const int warnings = list->Count(ProblemSeverity::Warning);
        toggle->setText(tr("%1 错误 · %2 警告").arg(errors).arg(warnings));
        // 状态色取当前主题的语义色（危险 / 警告），与强调色无关。
        const auto& colors = themeManager_ != nullptr ? themeManager_->Current().colors
            : War3Map::UiKit::ThemeManager::Theme(QString{}).colors;
        toggle->setIcon(errors > 0 ? War3Map::UiKit::SvgIcon("lucide/circle-x", War3Map::UiKit::ToQColor(colors.red))
            : warnings > 0 ? War3Map::UiKit::SvgIcon("lucide/triangle-alert", War3Map::UiKit::ToQColor(colors.amber))
            : War3Map::UiKit::SvgIcon("lucide/triangle-alert"));
    };
    connect(list, &War3Map::UiKit::ProblemList::CountsChanged, toggle, updateCounts);
    updateCounts();
    AddStatusWidget(toggle);
}

void MainWindow::SetProjectTitle(const QString& title, const QString& tooltip) {
    Header()->SetProjectTitle(title, tooltip);
    UpdateWindowTitle();
}

void MainWindow::ShowHelp() {
    // 非模态，同一时间只开一个；再次打开时置前。
    if (auto* existing = findChild<HelpDialog*>(QStringLiteral("helpDialog"), Qt::FindDirectChildrenOnly)) {
        existing->raise(); existing->activateWindow(); return;
    }
    auto* dialog = new HelpDialog(this);
    dialog->show();
}

void MainWindow::ShowAbout() {
    auto* surface = findChild<War3Map::UiKit::PopoverSurface*>(QStringLiteral("applicationAbout"));
    if (!surface) {
        surface = new War3Map::UiKit::PopoverSurface(this);
        surface->setObjectName(QStringLiteral("applicationAbout"));
        surface->setWindowTitle(tr("关于 Audastra"));
        auto* content = surface->ContentWidget();
        content->setFixedWidth(384);
        auto* layout = new QVBoxLayout(content);
        layout->setContentsMargins(20, 20, 20, 16);
        layout->setSpacing(12);
        auto* brandRow = new QHBoxLayout;
        brandRow->setContentsMargins(0, 0, 0, 0);
        brandRow->setSpacing(16);
        auto* logo = new QLabel(content);
        logo->setObjectName(QStringLiteral("aboutLogo"));
        logo->setAccessibleName(tr("Audastra 标志"));
        logo->setFixedSize(64, 64);
        logo->setPixmap(War3Map::UiKit::ApplicationBrandPixmap());
        logo->setScaledContents(true);
        brandRow->addWidget(logo);
        auto* brandText = new QVBoxLayout;
        brandText->setContentsMargins(0, 0, 0, 0);
        brandText->setSpacing(6);
        brandRow->addLayout(brandText, 1);
        layout->addLayout(brandRow);
        const auto label = [content, layout](const QString& text, const char* name, QVBoxLayout* target = nullptr) {
            auto* item = new QLabel(text, content);
            item->setObjectName(QString::fromLatin1(name));
            item->setTextFormat(Qt::PlainText);
            item->setWordWrap(true);
            item->setTextInteractionFlags(Qt::TextSelectableByMouse);
            (target ? target : layout)->addWidget(item);
            return item;
        };
        label(QStringLiteral("Audastra"), "aboutProductName", brandText);
        label(QStringLiteral("Per Audacia Ad Astra"), "aboutTagline", brandText);
        label(tr("Warcraft III 地图编辑器"), "aboutDescription");
        const QString version = QCoreApplication::applicationVersion().isEmpty()
            ? QString::fromUtf8(War3Map::BuildInfo::Version.data(), static_cast<qsizetype>(War3Map::BuildInfo::Version.size()))
            : QCoreApplication::applicationVersion();
        label(tr("版本 %1").arg(version), "aboutVersion");
        label(tr("Bug 反馈 QQ 群：1127618143"), "aboutFeedbackGroup");
        label(tr("提交 %1").arg(QString::fromUtf8(War3Map::BuildInfo::Commit)), "aboutCommit");
        extern const char* kWar3MapBuildStamp;
        label(tr("构建 %1").arg(QString::fromUtf8(kWar3MapBuildStamp)), "aboutBuildStamp");
        label(tr("© 2026 CallDisaster\nPolyForm Noncommercial 1.0.0\n用本软件制作的地图可自由发布和出售；出售或商业分发编辑器本身需版权人另行书面授权。第三方组件遵循各自许可证，详见随附许可文件。"), "aboutLicense");
        auto* close = new QPushButton(tr("关闭"), content);
        close->setObjectName(QStringLiteral("aboutClose"));
        connect(close, &QPushButton::clicked, surface, &War3Map::UiKit::PopoverSurface::Dismiss);
        layout->addWidget(close, 0, Qt::AlignRight);
    }
    surface->ShowAnchored(Header(), War3Map::UiKit::PopoverSurface::PreferredSide::Below, Qt::AlignHCenter);
}

void MainWindow::RefreshVariablesPage() {
    variablesModule_->Refresh();
}
