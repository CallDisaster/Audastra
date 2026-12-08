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
#include "Widgets/PopoverSurface.h"
#include "Widgets/ProblemList.h"
#include "Widgets/SearchField.h"
#include "HelpDialog.h"

#include <QAction>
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

// 外壳上的应用操作：顶栏（文件 / 保存 / 撤销重做 / 地图 / 布局 / 设置）、状态栏与诊断面板，
// 以及模块信号到工程生命周期的连接。没有侧栏与菜单栏，所有入口都在一行顶栏里。
namespace {

constexpr char kThemeKey[] = "ui/theme";

QAction* MenuAction(QObject* parent, const QString& icon, const QString& text, const QString& tip = {}) {
    auto* action = new QAction(War3Map::UiKit::SvgIcon(icon), text, parent);
    action->setToolTip(tip.isEmpty() ? text : tip);
    return action;
}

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
    connect(globalSearch_, &QLineEdit::textChanged, this, [this](const QString& text) {
        objectsModule_->SetSearchText(text);
        triggersModule_->SetSearchText(text);
    });
    header->AddWidget(globalSearch_);
    header->AddSeparator();

    // 文件：打开 / 保存 / 另存 / 构建。
    auto* fileMenu = new QMenu(this);
    fileMenu->setObjectName(QStringLiteral("applicationFileMenu"));
    auto* newMap = fileMenu->addAction(tr("新建地图…"), this, &MainWindow::CreateNewMap);
    newMap->setObjectName("createMapAction");
    newMap->setShortcut(QKeySequence::New);
    RegisterCommandAction("file.new.map", newMap, tr("工程"));
    addAction(newMap);
    auto* luaTutorial = fileMenu->addAction(tr("新建 Lua 教程地图…"), this, &MainWindow::CreateLuaTutorialMap);
    luaTutorial->setObjectName("createLuaTutorialMapAction");
    luaTutorial->setToolTip(tr("生成一张带分课 Lua 脚本和 exec-lua 入口的示例地图，按 F9 即可试玩与热重载"));
    RegisterCommandAction("file.new.lua-tutorial", luaTutorial, tr("工程"));
    auto* openMap = fileMenu->addAction(War3Map::UiKit::SvgIcon("lucide/folder-open"), tr("打开地图…"), this, &MainWindow::OpenMapArchive);
    openMap->setObjectName(QStringLiteral("openMapAction"));
    openMap->setShortcut(QKeySequence::Open);
    openMap->setToolTip(tr("直接打开 Warcraft III 地图归档（*.w3x / *.w3m）"));
    RegisterCommandAction("file.open.map", openMap, tr("工程"));
    SetupRecentMapsMenu(fileMenu);
    RegisterCommandAction("file.open.workspace", fileMenu->addAction(War3Map::UiKit::SvgIcon("lucide/folder"), tr("打开展开目录…"), this, &MainWindow::OpenWorkspace), tr("工程"));
    RegisterCommandAction("file.open.project", fileMenu->addAction(tr("打开工程…"), this, &MainWindow::OpenEditorProject), tr("工程"));
    RegisterCommandAction("file.restore", fileMenu->addAction(tr("恢复编辑…"), this, &MainWindow::RestoreRecovery), tr("工程"));
    fileMenu->addSeparator();
    // 与 WE 一致：Ctrl+S 保存地图（重建脚本、重新打包、写回原图并备份）；工程文件是次要的编辑状态存档。
    saveMapInPlaceAction_ = MenuAction(this, "lucide/save", tr("保存地图"), tr("保存地图 · Ctrl+S"));
    saveMapInPlaceAction_->setObjectName("saveMapAction");
    saveMapInPlaceAction_->setShortcut(QKeySequence::Save);
    saveMapInPlaceAction_->setShortcutContext(Qt::ApplicationShortcut);
    saveMapInPlaceAction_->setToolTip(tr("重建并检查游戏脚本，重新打包后写回打开的地图；备份目录和保留数量可在应用设置中调整"));
    saveMapInPlaceAction_->setEnabled(false);
    connect(saveMapInPlaceAction_, &QAction::triggered, this, &MainWindow::SaveMapInPlace);
    fileMenu->addAction(saveMapInPlaceAction_);
    saveMapAction_ = fileMenu->addAction(tr("另存地图为…"), this, &MainWindow::SaveAsMap);
    saveMapAction_->setObjectName("saveMapCopyAction");
    saveMapAction_->setShortcut(QKeySequence::SaveAs);
    saveMapAction_->setToolTip(tr("重建并检查游戏脚本后写出新的地图文件"));
    saveMapAction_->setEnabled(false);
    RegisterCommandAction("file.save.map", saveMapInPlaceAction_, tr("工程"));
    RegisterCommandAction("file.save.map.copy", saveMapAction_, tr("工程"));
    auto* calculateShadows = fileMenu->addAction(tr("计算阴影并保存"));
    calculateShadows->setObjectName("calculateTerrainShadowsAction");
    calculateShadows->setToolTip(tr("按当前地形和装饰物模型重新计算静态阴影，然后保存地图"));
    calculateShadows->setEnabled(false);
    connect(calculateShadows, &QAction::triggered, this, [this] {
        (void)RunMapSave({}, true, true, false, false, War3Map::Services::TerrainMinimapSaveChoice::Automatic, true,
            War3Map::Services::MapRuntimeSavePurpose::Normal, MinimapRiskSave::Ask);
    });
    RegisterCommandAction("map.terrain.shadows", calculateShadows, tr("地形"));
    testMapAction_ = MenuAction(this, "lucide/play", tr("测试"), tr("测试地图 · F9"));
    testMapAction_->setObjectName(QStringLiteral("testMapAction"));
    testMapAction_->setShortcut(QKeySequence(Qt::Key_F9));
    testMapAction_->setShortcutContext(Qt::ApplicationShortcut);
    testMapAction_->setToolTip(tr("用当前内容生成独立测试副本并启动 Warcraft III；保留原图和未保存编辑"));
    testMapAction_->setEnabled(false);
    connect(testMapAction_, &QAction::triggered, this, &MainWindow::TestMap);
    fileMenu->addAction(testMapAction_);
    RegisterCommandAction("map.test", testMapAction_, tr("地图"));
    luaReloadAction_ = MenuAction(this, "lucide/rotate-ccw", tr("热重载"), tr("热重载当前 Lua 测试"));
    luaReloadAction_->setObjectName("luaTestReloadAction"); luaReloadAction_->setEnabled(false);
    connect(luaReloadAction_, &QAction::triggered, this, [this] { (void)LuaTestReload(true); });
    fileMenu->addAction(luaReloadAction_);
    RegisterCommandAction("map.test.lua.reload", luaReloadAction_, tr("地图"));
    luaAutoReloadAction_ = fileMenu->addAction(tr("保存后自动热重载"));
    luaAutoReloadAction_->setObjectName("luaTestAutoReloadAction"); luaAutoReloadAction_->setCheckable(true);
    luaAutoReloadAction_->setChecked(QSettings{}.value("mapTest/autoHotReload", false).toBool());
    connect(luaAutoReloadAction_, &QAction::toggled, this, [](bool enabled) { QSettings{}.setValue("mapTest/autoHotReload", enabled); });
    auto* enableReload = fileMenu->addAction(tr("Lua 测试启用热重载"));
    enableReload->setCheckable(true); enableReload->setChecked(QSettings{}.value("mapTest/hotReloadEnabled", true).toBool());
    connect(enableReload, &QAction::toggled, this, [](bool enabled) { QSettings{}.setValue("mapTest/hotReloadEnabled", enabled); });
    // 手写 Lua（exec-lua 入口）地图的测试运行环境：自带环境可热重载；YDWE 引擎提供 jass.japi 等扩展模块。
    auto* ydweLua = fileMenu->addAction(tr("Lua 测试使用 YDWE 引擎"));
    ydweLua->setObjectName("luaTestYdweEngineAction"); ydweLua->setCheckable(true);
    ydweLua->setToolTip(tr("默认使用 Audastra 自带 Lua 环境（可热重载）；地图需要 jass.japi 等 YDWE 模块时勾选"));
    ydweLua->setChecked(QSettings{}.value("mapTest/luaEngine").toString() == QLatin1String("ydwe"));
    connect(ydweLua, &QAction::toggled, this, [](bool enabled) {
        QSettings{}.setValue("mapTest/luaEngine", enabled ? QStringLiteral("ydwe") : QStringLiteral("owned"));
    });
    fileMenu->addSeparator();
    saveProjectAction_ = MenuAction(this, "lucide/save", tr("保存工程"), tr("保存工程（编辑状态存档）"));
    saveProjectAction_->setObjectName("saveEditorProjectAction");
    saveProjectAction_->setEnabled(false);
    connect(saveProjectAction_, &QAction::triggered, this, &MainWindow::SaveEditorProject);
    fileMenu->addAction(saveProjectAction_);
    RegisterCommandAction("file.save.project", saveProjectAction_, tr("工程"));
    auto* saveAs = fileMenu->addAction(tr("另存工程…"), this, &MainWindow::SaveEditorProjectAs);
    saveAs->setObjectName("saveEditorProjectAsAction");
    RegisterCommandAction("file.save.project.copy", saveAs, tr("工程"));
    fileMenu->addSeparator();
    buildMapAction_ = fileMenu->addAction(tr("构建地图"), this, &MainWindow::CheckGameBuild);
    buildMapAction_->setObjectName("buildGameMapAction");
    buildMapAction_->setEnabled(false);
    exportAction_ = fileMenu->addAction(tr("导出旁路候选"), this, &MainWindow::ExportCandidate);
    exportAction_->setObjectName("exportCandidateAction");
    exportAction_->setEnabled(false);
    RegisterCommandAction("project.build", buildMapAction_, tr("检查"));
    RegisterCommandAction("project.export.candidate", exportAction_, tr("工程"));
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
    mapDataAction_ = mapMenu->addAction(tr("地图数据"), this, &MainWindow::ShowMapData);
    mapDataAction_->setObjectName("mapDataAction");
    mapDataAction_->setEnabled(false);
    RegisterCommandAction("map.data", mapDataAction_, tr("地图"));
    auto* mapSize = mapMenu->addAction(tr("地图体积分析…"), this, &MainWindow::ShowMapSizeAnalysis);
    mapSize->setObjectName("mapSizeAnalysisAction");
    mapSize->setToolTip(tr("只统计会话中的命名成员与资源修改；显示逻辑字节大小和覆盖范围"));
    RegisterCommandAction("map.size-analysis", mapSize, tr("地图"));
    mapMenu->addAction(tr("地图设置"), this,
        [this]() { ExecuteCommand("module.map-settings"); });
    mapMenu->addAction(tr("地图实例、区域与镜头"), this,
        [this]() { ExecuteCommand("module.entities"); });
    RegisterCommandAction("map.lua-target", mapMenu->addAction(tr("选择 Lua 保存档案…"),
        this, &MainWindow::SelectLuaMapTarget), tr("地图"));
    RegisterCommandAction("map.lua-target.clear", mapMenu->addAction(tr("清除 Lua 保存档案"),
        this, &MainWindow::ClearLuaMapTarget), tr("地图"));
    RegisterCommandAction("project.validate", mapMenu->addAction(tr("验证工作区"), this, &MainWindow::ValidateWorkspace), tr("检查"));
    RegisterCommandAction("project.capabilities", mapMenu->addAction(tr("功能状态"), this, &MainWindow::ShowCapabilities), tr("检查"));
    auto* map = MenuAction(this, "lucide/map", tr("地图"));
    map->setMenu(mapMenu);
    header->AddAction(map)->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    header->AddAction(LayoutAction());

    // 设置：本机资源目录与主题。
    auto* settingsMenu = new QMenu(this);
    auto* applicationSettings = settingsMenu->addAction(tr("应用设置…"), this, &MainWindow::ShowApplicationSettings);
    applicationSettings->setObjectName("applicationSettingsAction");
    RegisterCommandAction("settings.application", applicationSettings, tr("设置"));
    auto* updates = settingsMenu->addAction(tr("检查更新…"), this, &MainWindow::ShowUpdates);
    updates->setObjectName(QStringLiteral("applicationUpdatesAction"));
    RegisterCommandAction("settings.updates", updates, tr("设置"));
    settingsMenu->addSeparator();
    RegisterCommandAction("settings.game", settingsMenu->addAction(tr("Warcraft III 安装目录…"), this, &MainWindow::SelectGameRoot), tr("设置"));
    RegisterCommandAction("settings.resources", settingsMenu->addAction(tr("扩展资源目录…"), this, &MainWindow::SelectExtraIconDir), tr("设置"));
    RegisterCommandAction("settings.triggers", settingsMenu->addAction(tr("触发器定义目录…"), this, &MainWindow::SelectUiDataRoot), tr("设置"));
    settingsMenu->addSeparator();
    auto* themeMenu = settingsMenu->addMenu(tr("主题"));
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
    settingsMenu->addSeparator();
    auto* about = settingsMenu->addAction(tr("关于 Audastra"), this, &MainWindow::ShowAbout);
    about->setObjectName(QStringLiteral("applicationAboutAction"));
    RegisterCommandAction("application.about", about, tr("帮助"));
    auto* settings = MenuAction(this, "lucide/settings-2", tr("设置"));
    settings->setMenu(settingsMenu);
    header->AddAction(settings);
    auto* helpMenu = new QMenu(this);
    auto* usage = helpMenu->addAction(tr("使用帮助"), this, &MainWindow::ShowHelp);
    usage->setObjectName(QStringLiteral("applicationHelpAction"));
    usage->setShortcut(QKeySequence::HelpContents);
    usage->setShortcutContext(Qt::ApplicationShortcut);
    addAction(usage);
    RegisterCommandAction("application.help", usage, tr("帮助"));
    auto* feedback = helpMenu->addAction(tr("反馈…"), this, &MainWindow::ShowFeedback);
    feedback->setObjectName(QStringLiteral("applicationFeedbackAction"));
    RegisterCommandAction("application.feedback", feedback, tr("帮助"));
    auto* errorReport = helpMenu->addAction(tr("导出错误报告…"), this, &MainWindow::ShowErrorReport);
    errorReport->setObjectName(QStringLiteral("applicationErrorReportAction"));
    RegisterCommandAction("application.error_report", errorReport, tr("帮助"));
    auto* logFolder = helpMenu->addAction(tr("打开日志文件夹"), this, &MainWindow::OpenLogFolder);
    logFolder->setObjectName(QStringLiteral("applicationLogFolderAction"));
    RegisterCommandAction("application.log_folder", logFolder, tr("帮助"));
    auto* help = MenuAction(this, "lucide/circle-help", tr("帮助"));
    help->setMenu(helpMenu);
    header->AddAction(help);
    changesAction_ = MenuAction(this, "lucide/git-branch", tr("修改"));
    changesAction_->setObjectName("projectChangesAction");
    changesAction_->setCheckable(true);
    connect(changesAction_, &QAction::triggered, this, &MainWindow::ShowChangesPanel);
    RegisterCommandAction("project.changes", changesAction_, tr("工程"));
    header->AddAction(changesAction_)->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    auto* assistant = MenuAction(this, "lucide/sparkles", tr("助手"));
    assistant->setObjectName("agentWorkspaceAction");
    assistant->setCheckable(true);
    assistant->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+A")));
    connect(assistant, &QAction::triggered, this, &MainWindow::ToggleAgentWorkspace);
    RegisterCommandAction("assistant.open", assistant, tr("助手"));
    addAction(assistant);
    header->AddAction(assistant)->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
}

void MainWindow::BuildStatusBar() {
    breadcrumb_ = new QLabel(tr("概览"));
    breadcrumb_->setObjectName("breadcrumb");
    statusModCount_ = new QLabel(tr("修改: 0"));
    statusConfig_ = new QLabel(tr("未加载配置"));
    // WarVK 联动状态只在作者的测试开了联动时显示。
    statusLiveLink_ = new QLabel;
    statusLiveLink_->setObjectName(QStringLiteral("warvkLiveLinkStatus"));
    AddStatusWidget(breadcrumb_);
    AddStatusWidget(statusModCount_);
    AddStatusWidget(statusConfig_);
    AddStatusWidget(statusLiveLink_);
    statusLiveLink_->hide();
}

void MainWindow::BuildDiagnosticsView() {
    auto* dock = new QDockWidget(tr("诊断"), this);
    dock->setObjectName("diagnosticsDock");
    // 与 VS 错误列表相同：错误 / 警告 / 消息开关带计数，按级别列筛选。
    auto* list = new War3Map::UiKit::ProblemList(dock);
    list->setObjectName("diagnosticsList");
    list->SetSourceModel(project_->diagnosticsModel_, [](const QAbstractItemModel& model, int row) {
        return War3Map::UiKit::ProblemList::SeverityFromText(model.index(row, 0).data().toString());
    });
    connect(list, &War3Map::UiKit::ProblemList::ActionTriggered, this, [this](const QModelIndex& index) {
        if (index.siblingAtColumn(1).data().toString() == tr("地图运行库")
            && index.siblingAtColumn(2).data().toString() == QLatin1String("RUNTIME_UPGRADE_REQUIRED"))
            ApplyRuntimeUpgrade([this] { SaveMapInPlace(); });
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
    addDockWidget(Qt::BottomDockWidgetArea, dock);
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
    const auto updateCounts = [toggle, list] {
        using War3Map::UiKit::ProblemSeverity;
        const int errors = list->Count(ProblemSeverity::Error);
        const int warnings = list->Count(ProblemSeverity::Warning);
        toggle->setText(tr("%1 错误 · %2 警告").arg(errors).arg(warnings));
        toggle->setIcon(errors > 0 ? War3Map::UiKit::SvgIcon("lucide/circle-x", QColor(0xf8, 0x51, 0x49))
            : warnings > 0 ? War3Map::UiKit::SvgIcon("lucide/triangle-alert", QColor(0xe3, 0xb3, 0x41))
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
