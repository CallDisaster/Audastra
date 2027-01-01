#pragma once

#include "War3MapCore/Types.h"
#include "EditorProject.h"
#include "War3MapCore/Trigger/TriggerEditing.h"
#include "War3MapCore/Services/CommandRegistry.h"
#include "War3MapCore/Services/ProjectSearch.h"
#include "War3MapCore/Services/MapSizeAnalysis.h"
#include "War3MapCore/Services/LuaTestReloadController.h"
#include "ProjectSearchIndexer.h"
#include "War3MapCore/Services/ProjectChanges.h"
#include "Theme/ThemeManager.h"
#include "Widgets/CommandPalette.h"
#include "EditorParts.h"
#include "Shell/ShellWindow.h"
#include "RecentMapsStore.h"
#include "RecentMapsList.h"
#include "WarVKLiveLinkController.h"
#include <QElapsedTimer>
#include <QPointer>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

namespace War3Map::Modules { class AssetsModule; class ObjectModule; class TriggerModule; class VariablesModule; }
namespace War3Map::Modules { class WorldFrameRecorder; }
namespace War3Map::UiKit { class NotificationStack; class LoadingCard; }
namespace War3Map::QtFeedback { class FeedbackClient; class ProgramIssueReporter; class ErrorDialogUploadFilter; }
namespace War3Map::QtUpdate { class UpdateClient; struct PreparedUpdate; }
namespace War3Map::Script { class MapTestLaunchLease; }
namespace War3Map::Match { struct Area; struct LocalMatch; struct LocalMatchRequest; }
namespace War3Map::QtApp { class MatchTestRun; class RoomMatchGame; struct MapTestFolder; struct MatchTestChoice; struct MatchTestSeats; struct RoomMatchFacts; }
namespace War3Map::Services { struct MapCreateOptions; struct MapTestArtifact; class MapTestWorkspaceLease; }
namespace War3Map::Agent { struct RecoveryPreferences; }
namespace War3Map::QtProject { class LegacyMapBackupCheck; }
namespace War3Map::HLua { enum class BuildTarget; }
class QMessageBox;
class QModelIndex;

class QCloseEvent;
class QDialog;
class QDockWidget;
class ChangesPanel;
class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QTextStream;
class QListWidget;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QSortFilterProxyModel;
class QStackedWidget;
class QStandardItemModel;
class QTableView;
class QTabWidget;
class QTextBrowser;
class QTreeView;
class QTimer;
class QToolButton;
class QThread;
class QFileSystemWatcher;
class QToolBar;
class QUndoStack;
class ObjectFieldModel;
class ObjectFieldDelegate;
class ObjectListModel;
class TriggerEcaModel;
class TriggerExplorerModel;

namespace War3Map {
class EditorSession;
class MapArchiveSession;
class MapDocument;
class DirectoryWorkspace;

namespace QtApp {
class IconProvider;
class AiWorkspace;
class LiveEditorTools;
class PluginRuntime;
class RoomController;
struct RoomShake;
class GlobalSearchDialog;
class MapSizeDialog;
}

namespace ObjectData {
class LniObjectDocument;
class NativeObjectDocument;
class StandardObjectCatalog;
class ObjectFieldSchema;
}

namespace Trigger {
class TriggerDocument;
class UiCatalog;
struct EcaNode;
struct TriggerRecord;
}
} // namespace War3Map

class QAction;

// 编辑器主窗口：外壳（顶栏模块切换器 + 停靠区）加工程生命周期的组装。
// 模块、工程与撤销栈在 EditorParts 中先于外壳构造；这里只负责顶栏操作、状态栏与打开 / 保存流程。
namespace War3Map::Feedback { struct ErrorReportInput; }

class MainWindow final : private EditorParts, public War3Map::Shell::ShellWindow {
    friend class NativeWorkbenchTests;
    friend class ProjectWatchTests;
public:
    enum class StartupMode {
        Normal,
        HeadlessProbe,
        StartupProbe,
    };

    explicit MainWindow(QWidget* parent = nullptr);
    explicit MainWindow(StartupMode startupMode, QWidget* parent = nullptr);
    // 测试/嵌入宿主可注入独立的最近地图目录，构造时不读取默认用户历史。
    MainWindow(StartupMode startupMode, QWidget* parent, const QString& recentMapsDataDirectory);
    ~MainWindow() override;

    // 自动化和命令行入口使用同一条只读打开路径，不绕过 GUI 的安全门禁。
    bool OpenWorkspacePath(const std::filesystem::path& path);
    void SetSaveInProcessOnly(bool enabled) noexcept { saveInProcessOnly_ = enabled; }
    void ActivateModule(const War3Map::Shell::ModuleId& id) override;
    void Navigate(const War3Map::Shell::NavigationTarget& target) override;
    // 模块报当前选中（Shell::ModuleHost），交给选中广播。
    void ReportSelection(const War3Map::Plugins::SelectionRecord& selection) override;
    // 模块发通知（Shell::ModuleHost），进通知队列；正常启动时显示在右下角（ShellNotifications.cpp）。
    void PostNotification(const War3Map::Plugins::NotificationPost& post) override;
    War3Map::UiKit::FieldPresence* Fields() override;

    // 无界面启动门禁：必须同时载入触发器模型、单位对象列表及其字段模型。
    [[nodiscard]] bool HasLoadedTriggerAndObjectModels() const noexcept;

    // 直接打开 w3x/w3m 地图归档（MPQ）：只读提取到临时工作目录后走标准管线。
    // shownName 是进度卡上写的名字，空着就用文件名。
    bool OpenMapArchivePath(const std::filesystem::path& archivePath, const QString& shownName = {});
    // 只有真实用户打开成功才登记；默认外部/探针/工程私有基线入口不登记历史。
    bool OpenUserMapArchivePath(const std::filesystem::path& archivePath);
    // 上次运行没有正常退出时，启动后询问是否导出错误报告（ErrorReportActions.cpp）。
    void OfferErrorReportAfterUncleanExit();
    // 插件启动提示（问题列表“插件状态”）：自动安全模式的原因、崩溃后自动停用的插件；行内“设置…”。
    void RefreshPluginStartupNotices();
    bool OpenCampaignPath(const std::filesystem::path& path);

    // 将当前工作区重打包为 .w3x（另存为）。
    bool SaveAsMapArchive(War3Map::Services::TerrainMinimapSaveChoice minimapChoice =
        War3Map::Services::TerrainMinimapSaveChoice::Automatic);
    // 无模态旁路写入；仅在完整输出成功后提交来源路径、基线和脏状态。
    bool SaveMapArchiveToPath(const std::filesystem::path& outputPath,
        War3Map::Services::TerrainMinimapSaveChoice minimapChoice = War3Map::Services::TerrainMinimapSaveChoice::Automatic);
    // 只因小地图生成失败而未保存时：Ask 由作者在提示里选择是否无视风险继续；
    // Accept 直接保留原小地图继续（Agent 明确要求时）；Decline 照常报失败。
    enum class MinimapRiskSave { Decline, Ask, Accept };
    // 地图保存（MapSaveActions.cpp）：background 为真时在工作线程执行并显示进度框。
    bool RunMapSave(const std::filesystem::path& target, bool inPlace, bool background, bool testSnapshot = false,
        bool testHotReload = false,
        War3Map::Services::TerrainMinimapSaveChoice minimapChoice = War3Map::Services::TerrainMinimapSaveChoice::Automatic,
        bool rebuildTerrainShadow = false,
        War3Map::Services::MapRuntimeSavePurpose runtimePurpose = War3Map::Services::MapRuntimeSavePurpose::Normal,
        MinimapRiskSave minimapRisk = MinimapRiskSave::Decline);
    bool SaveEditorProjectToPath(const std::filesystem::path& outputPath, bool recovery = false);
    bool OpenEditorProjectPath(const std::filesystem::path& path);

    // 会话级资源入口；命令行使用时不改变用户保存的路径。
    bool OpenGameResources(const std::filesystem::path& path);
    bool UseUiDataRoot(const std::filesystem::path& path);
    // 已载入内容的逐行摘要（无界面探针输出与验收记录）。
    [[nodiscard]] QStringList LoadedStateSummary() const;
    // 无界面验收：做一组真实触发器编辑后另存到 outputPath（AcceptanceProbe.cpp）。
    bool ProbeEditAndSave(const std::filesystem::path& outputPath, QStringList& log);
    bool ProbeRuntimeSave(const std::filesystem::path& outputPath, const QString& packageSha256,
        const QString& expectedSourceSha256, QStringList& log);
    bool ProbeMapDataEditAndSave(const std::filesystem::path& outputPath, QStringList& log,
        bool projectOnly = false);
    // 七类物编各改一个自定义对象后另存并回读核对（AcceptanceObjectProbe.cpp）。
    bool ProbeObjectEditAndSave(const std::filesystem::path& outputPath, QStringList& log);
    // 世界页交互探针：屏幕外窗口内持续播放、合成点选/框选/镜头旋转并记录（WorldProbeActions.cpp）。
    bool CaptureUi(const std::filesystem::path& directory, QStringList& log);
    // 只读导出命令面板清单（MainWindowCommands.cpp）：不执行命令，不经 MCP。
    bool DumpCommands(const std::filesystem::path& file, QStringList& log);
    // 只读：服务表（--dump-services 和测试用）。
    [[nodiscard]] const War3Map::Plugins::ServiceTable& Services() const noexcept { return services_; }
    // 只读：插槽登记表（--dump-slots 和测试用）。
    [[nodiscard]] const War3Map::Plugins::SlotRegistry& Slots() const noexcept { return slots_; }
    // 事件总线（--dump-events；测试在上面订阅）和选中广播（只读）。
    [[nodiscard]] War3Map::Plugins::EventBus& Events() noexcept { return events_; }
    [[nodiscard]] const War3Map::Plugins::SelectionBroadcast& Selection() const noexcept { return selection_; }
    // 只读导出外壳界面结构（菜单、模块页、按钮、右键菜单），供重构前后对比；只在 offscreen 探针里用。
    bool DumpShell(const std::filesystem::path& file, QStringList& log);
    // 探针验收静态回退：世界页跳过动画场景，只准备静态模型。须在打开地图前调用。
    void SetWorldStaticModelsOnly(bool enabled);
    bool ProbeWorldInteraction(int seconds, QStringList& log, bool passive = false, int readyTimeoutSeconds = 180,
        const std::filesystem::path& captureOutput = {}, bool frameOnly = false, bool modelListOnly = false,
        const QString& focusHostKey = {}, std::optional<std::uint32_t> sequenceIndex = {},
        std::optional<std::uint64_t> elapsedMs = {}, std::optional<std::uint64_t> globalMs = {},
        std::vector<double> cameraTarget = {}, std::optional<float> warvkLightingHours = {},
        std::optional<std::int32_t> warvkShadows = {}, std::vector<std::string> warvkCommands = {},
        std::optional<std::uint32_t> warvkShadowResolution = {}, bool hidePathingHelpers = false);
    // 本进程打开 WarVK 光照预览（插件支持时含太阳阴影）并定在 hours（0..24），不写设置；测量长跑用。
    void PreviewWarVKLighting(float hours);
    // 作者主动开启的可见被动测量；后台参数只用于隔离诊断，不构成可见验收。
    // 选中广播的实机探针（SelectionEventProbe.cpp）：在世界页和界面页按作者平常的操作改选中，记下每次操作后
    // selection.changed 发了几次、带了什么。结果写进 directory，完成后退出（0 全部符合预期，4 有不符）。
    bool EnableSelectionEventProbe(const QString& directory);
    // 联机的实机探针（RoomProbe.cpp）：role 为 host 或 guest，两台编辑器共用同一个目录。
    bool EnableRoomProbe(const QString& role, const QString& directory);
    QString ShakeRoom(War3Map::QtApp::RoomShake& shake); // 随手做一件事，返回做了什么
    // 世界页框选计时（--probe-selection-box）：不挂选区监听者，量框选几千个实例后界面多久恢复。
    bool EnableSelectionBoxTiming(const QString& directory);
    // 运行时重启世界渲染的探针（RendererRestartProbe.cpp）：D3D11 与 Vulkan 来回 roundTrips 轮，再在 Vulkan 下
    // 浮出、停靠世界页 floats 次；每步等完成帧并记下进程线程、句柄、内存和模块。结果写进 directory，完成后退出
    // （0 通过，4 失败）。
    // sameBackend 为空：D3D11/Vulkan 来回切；为 d3d11 或 vulkan：每一步都按这个后端重启（查句柄增长用）。
    bool EnableRendererRestartProbe(const QString& directory, int roundTrips, int floats, const QString& sameBackend = {});
    // 界面巡检（--measure-ui）：逐页切换并记录界面线程停顿，跑完以 0 退出。
    void RunUiMeasurement();
    void MeasureSearch(QTextStream& out);
    struct WorldMeasurement {
        int backgroundSeconds = 0;
        bool cameraTour = false, periodicEdits = false;
        bool saveAfter = false; // 测量结束后停在世界页原地保存一次打开的地图（写回该文件，只用于副本），再退出
        bool withoutWaves = false; // 不显示岸边浪花
        std::vector<double> camera; // 空的就用打开地图时的镜头，见 ProbeCamera.h
    };
    bool EnableWorldMeasurement(const QString& newOutputDirectory, const WorldMeasurement& options);

private:
    void SetupCampaignActions();
    void OpenCampaignChapterPath(const QString& path);
    War3Map::QtApp::AiWorkspace* aiWorkspace_ = nullptr;
    void SetupAgentWorkspace(bool readUserConfiguration = true);
    // 仅离屏探针的 friend 测试使用：同工作区 HTTP，临时端口与内存凭据。
    quint16 StartAgentHttpProbe(const QByteArray& token, War3Map::QtApp::LiveEditorTools*& tools, QString& error);
    void ShowAgentWindow();
    void ToggleAgentWorkspace();
    [[nodiscard]] bool AgentWorkspaceVisible() const;
    void ShowAgentSession(const QString& session); // 打开助手，停在这个会话上
    // 联机里别人交来的事：在后台新开一个会话做，见 AgentHub::StartTask。
    [[nodiscard]] QString StartAgentTask(const QString& title, const QString& text, QString& error);
    void StopAgentTask(const QString& session);
    // 助手占整页、盖住停靠区时为真；侧栏和独立窗口不算。
    [[nodiscard]] bool AgentPageShown() const;
    void SyncAssistantAction();
    // 三种呈现复用同一会话；mode 对应 AgentWindow::PresentationMode。
    void PresentAgentWorkspace(int mode);
    // 作者自己把助手叫出来：光标放进输入框，接着就能打字；收起以后回到原来的地方。
    void CallAgentWorkspace(int mode);
    // 作者选了显示位置：记下来，顶栏“助手”下次按它打开。
    void ChooseAgentPresentation(int mode);
    // 顶栏“助手”的右键菜单：和别的模块一样选放在哪里。
    void ShowAssistantMenu(QPoint globalPos);
    void HideAgentWorkspace();
    void ShowApplicationSettings();
    void SetupProductServices();
    void ReportProgramSaveFailures(int firstDiagnostic);
    void ShowFeedback();
    void ShowErrorReport();
    void OpenLogFolder();
    [[nodiscard]] War3Map::Feedback::ErrorReportInput CollectErrorReport() const;
    void ShowUpdates();
    void BeginProductUpdate(const War3Map::QtUpdate::PreparedUpdate& prepared);
    [[nodiscard]] bool CommitProductUpdateExit();
    [[nodiscard]] QString FeedbackConversationSnippet() const;
    War3Map::QtFeedback::FeedbackClient* feedbackClient_ = nullptr;
    std::shared_ptr<War3Map::QtFeedback::ProgramIssueReporter> programIssueReporter_;
    War3Map::QtFeedback::ErrorDialogUploadFilter* errorUploadFilter_ = nullptr;
    // 报错弹窗和程序问题自动上报的请求：失败只记运行日志，不进问题列表打扰作者。
    std::set<quint64> automaticFeedbackRequests_;
    void InstallErrorDialogUpload();
    // 已同意且有上报地址时直接发出程序自己起草的问题；返回 false 表示只留在本地队列。
    bool SendProgramIssuesIfAllowed();
    void NoteProgramIssueDrafted();
    War3Map::QtUpdate::UpdateClient* updateClient_ = nullptr;
    std::function<bool()> productUpdateExit_;
    QThread* productWorker_ = nullptr;
    QPointer<QDialog> productUpdateNotice_;
    void RefreshAgentMapContext(bool sameMap = false); // sameMap：刚另存为、自己重新载入，还是这份地图，助手接着干
    [[nodiscard]] bool AssistantToolRunning() const;
    void StopAgentWorkspace();
    War3Map::Modules::WorldFrameRecorder* worldFrameRecorder_ = nullptr;
    struct ArchiveOpenBinding;
    bool OpenWorkspacePathImpl(const std::filesystem::path& path, ArchiveOpenBinding* archive);
    // 打开地图期间的进度卡（没有在打开时为空）；阶段编号见 WorkspaceActions.cpp 的 OpenStage。
    War3Map::UiKit::LoadingCard* openProgress_ = nullptr;
    void SetOpenStage(int stage);
    // 顶栏、菜单、状态栏与诊断面板（MainWindowChrome.cpp）。
    void BuildHeader();
    void UpdateWindowTitle();
    void SetupStartupPage();
    void SetupRecentMapsMenu(QMenu* fileMenu);
    void BindRecentMapsList(War3Map::Shell::RecentMapsList* list);
    void RefreshRecentMaps();
    void PublishRecentMaps(const War3Map::QtProject::RecentMapsResult& result);
    void RecordUserMap(const std::filesystem::path& path);
    void ShowRecentMapsManager();
    void ShowBaseWorkspace();
    void DismissStartupPage();
    void ShowAbout();
    void ShowHelp();
    void BuildStatusBar();
    void BuildDiagnosticsView();
    // 外壳的停靠面板（诊断、修改、助手）登记在 panels.shell：标题、objectName 和默认停靠的一侧都以登记为准。
    // 面板各自在用到时才建：NewShellPanel 按登记建出空面板，设好内容后 DockShellPanel 停到登记的那一侧。
    void RegisterShellPanels();
    [[nodiscard]] QDockWidget* NewShellPanel(std::string_view id);
    void DockShellPanel(std::string_view id, QDockWidget* dock);
    void ConnectModules();
    // 把已有的时刻转发到事件总线（ShellEvents.cpp）。只新增转发，原有的连接和调用先后不动。
    void ConnectShellEvents();
    void PublishEvent(std::string_view id, std::vector<War3Map::Plugins::EventField> fields);
    void NoteMapOpened();
    void NoteMapClosing();
    void NoteMapSaving(const std::filesystem::path& target, std::string_view kind);
    void NoteMapSaved(const std::filesystem::path& target, std::string_view kind, bool ok);
    void NoteThemeChanged(const QString& theme);
    // 通知浮窗（ShellNotifications.cpp）：建浮窗和状态栏入口、登记 view.diagnostics / view.notifications /
    // world.renderer.restart 三个命令、错误列表的新错误弹卡。
    void SetupNotifications();
    void ScheduleNotificationSync();
    void SyncNotifications();
    void RunNotificationAction(quint64 id, const QString& command);
    void ShowNotificationMenu();
    [[nodiscard]] std::int64_t NotificationNow() const;
    // 设置里改了渲染后端或显卡：按情况发“重启世界渲染”的决定卡、“重启编辑器后生效”或“下次启动生效”的说明。
    void NoteWorldRenderSettingsChanged(bool backendChanged, bool adapterChanged);
    // 开图函数互相嵌套（从工程文件恢复会在里面再调“开地图”），map.opened 只在最外层那一次结束后发一次：
    // 每个开图函数开头放一个 OpenNotice；真正把地图装进来的那一个在成功时把 opened 置真。窗口中途被销毁就什么都不做。
    struct OpenNotice {
        explicit OpenNotice(MainWindow* window) : window_(window) { ++window->openNesting_; }
        ~OpenNotice() {
            if (window_) window_->EndOpenNotice(opened);
        }
        OpenNotice(const OpenNotice&) = delete;
        OpenNotice& operator=(const OpenNotice&) = delete;
        bool opened = false;

    private:
        QPointer<MainWindow> window_;
    };
    void EndOpenNotice(bool opened);
    // 在后台读写地图或工程的时候拿着它：窗口照常重绘，保存、测试、打开别的和关闭都先不做。
    class FileWorkHold {
    public:
        explicit FileWorkHold(MainWindow* window);
        ~FileWorkHold() { Release(); }
        FileWorkHold(const FileWorkHold&) = delete;
        FileWorkHold& operator=(const FileWorkHold&) = delete;
        void Release();

    private:
        QPointer<MainWindow> window_;
    };
    void SetProjectTitle(const QString& title, const QString& tooltip);
    void RefreshVariablesPage();
    void ApplyTheme();
    void OpenWorkspace();
    void OpenMapArchive();
    void CreateNewMap();
    void SaveAsMap();
    void SaveMapInPlace();
    // 存打开的地图，不管停在哪一页（战役页上的“保存”存的是战役）；返回存好了没有
    bool SaveOpenMap();
    bool SaveOpenMapAs(War3Map::Services::TerrainMinimapSaveChoice minimapChoice);
    struct AfterTerrain { std::uint64_t generation; bool save, test; }; // 按下时是哪一次打开的图，要接着做什么
    [[nodiscard]] bool WaitForTerrain(bool AfterTerrain::* next); // 还有地形没画完时记下这一次，画完接着做
    void ContinueAfterTerrain();
    void RefreshRuntimeCompatibility();
    bool ApplyRuntimeUpgrade(const std::function<void()>& save);
    void ConfigureRuntimeUpgradeNotice(QMessageBox* notice, std::function<void()> save);
    std::function<void()> runtimeCompatibilityReady_;
    War3Map::Services::MapRuntimeCompatibility runtimeCompatibility_;
    std::string runtimeCompatibilityLockedIdentity_;
    std::uint64_t runtimeCompatibilityGeneration_ = 0, runtimeCompatibilitySerial_ = 0;
    bool runtimeCompatibilityRunning_ = false;
    void TestMap();
    // 只准备、不启动的 WarVK 联动测试（map_test_prepare_warvk_link）：游戏由调用方在别处带着这些环境变量启动。
    struct WarVKLiveLinkPreparedTest {
        std::filesystem::path testMap;
        std::string testMapSha256;
        std::filesystem::path gameRoot;
        std::vector<std::pair<std::wstring, std::wstring>> environment;
        std::size_t omittedObjects = 0;
        // 这张图正常测试时要由编辑器的启动器装入的东西（自带 Lua、扩展运行库、外部依赖、旧平台插件）；为空时不需要启动器。
        QStringList launcherNeeds;
    };
    // 一局地图测试。看得见的和看不见的（助手的后台测试）各占一格，两局可以同时开着。
    struct MapTestSlot {
        std::shared_ptr<War3Map::Script::MapTestLaunchLease> lease; // 游戏结束、开始清理以后为空
        // 助手启动测试时带的场景：记下结果文件，供 map_test_result 读回。
        struct Scenario {
            War3Map::Services::MapTestScenarioPlan plan;
            std::filesystem::path resultPath;
        };
        std::optional<Scenario> scenario;
        QString run; // 这一局的编号，截图放在它名下
        int captures = 0;
        // 游戏自己的截图没取到时，本局接下来一段时间直接用窗口捕获，不让每张截图都等满超时。
        qint64 gameShotRetryAt = 0;
        bool settled = false; // 游戏结束以后收尾做完了，怎么结束的已经清楚
        QString ended; // 不是正常退出时的说明
        bool crashed = false; // 出错退出；false 是被中途结束

        [[nodiscard]] bool Playing() const;
        void DropScenario(); // 上一局的结果不再作数：游戏写在自己目录里的那份结果文件也删掉
    };
    // 为什么现在不能再开一局（unseen：看不见的）；能开时为空。挡着的是后台那一局时，作者可以在这里结束它。
    QString RunningMapTest(bool interactive, bool unseen);
    // 启动单人测试；成功返回空串，否则返回原因。interactive 为 false 时不弹窗（供助手调用）。
    // prepareOnly 非空时只准备联动测试副本、开始等游戏连接，不启动游戏；结果写进 prepareOnly。
    // match：几个窗口打一局，见 MatchTestActions.cpp。
    QString StartMapTest(bool interactive, bool hiddenDesktop = false, WarVKLiveLinkPreparedTest* prepareOnly = nullptr,
        const War3Map::QtApp::MatchTestChoice* match = nullptr);
    // 游戏已经开起来（slot.lease）：登记副本，等它结束，清理。linked：这一局带着 WarVK 联动，它结束时联动也结束。
    void WatchMapTest(MapTestSlot& slot, const War3Map::QtApp::MapTestFolder& folder, const std::filesystem::path& testMap,
        bool interactive, bool fullscreen, bool linked);
    void TestMatch(); // 多开测试；房间里有人时也能和他们一起
    [[nodiscard]] War3Map::Result<War3Map::QtApp::MatchTestSeats> MatchSeats();
    [[nodiscard]] War3Map::Match::LocalMatchRequest MatchRequest(const War3Map::QtApp::MatchTestChoice& choice, const std::filesystem::path& gameRoot);
    // 几个游戏窗口在这个屏幕上怎么排；players 是这一局有几个人，给写着他们的小窗口留个地方。
    [[nodiscard]] std::vector<War3Map::Match::Area> MatchAreas(const QString& screen, std::size_t windows, std::size_t players) const;
    void FollowMatch(War3Map::Match::LocalMatch match);
    void FollowMatch(War3Map::QtApp::MatchTestRun* run);
    void SetupRoomMatch(); // 和房间里的人一起测试（RoomMatchActions.cpp）
    void OfferRoomMatch(const War3Map::QtApp::MatchTestChoice& choice, War3Map::QtApp::MapTestFolder folder, War3Map::Services::MapTestArtifact artifact, War3Map::QtApp::RoomMatchFacts facts);
    // WarVK 联动（WarVKLiveLinkActions.cpp）：作者按的测试勾了联动时，游戏启动后连上游戏里的 WarVK。
    void StartWarVKLiveLink(std::wstring pipeName, std::size_t omittedObjects);
    // 官方插件在 mapTest.prepare 上的 hook（WarVK 的联动配对，平台设计 §11.4 第 1 处）。启动时挂一次，挂完冻结链。
    // WarVK 的原生联动代码还在编辑器里，这处 hook 是脚手架：通用的 mapTest.environment、mapTest.channels 插槽
    // 做好以后迁过去。
    void RegisterFirstPartyMapTestHooks();
    struct WarVKPreparedLink {
        War3Map::Services::WarVKLiveLinkPairing pairing;
        std::size_t omittedObjects = 0;
    };
    // WarVK 的 hook 这一次测试建好的配对；StartMapTest 走完 hook 链后取走。
    std::optional<WarVKPreparedLink> warvkPrepared_;
    void EndWarVKLiveLink();
    // 世界视口“按游戏投影”的近远面：联动连着且有游戏回传的镜头时用它，否则交还游戏默认值。
    void SyncWarVKClipPlanes();
    [[nodiscard]] QJsonObject WarVKLiveLinkStatusJson() const;
    // 只准备的联动测试留着的副本目录：联动结束或下一次测试开始时按目录租约清理。
    void ReleaseLiveLinkPreparedFiles();
    void SweepLeftoverMapTestCopies();
    void PrepareMapLibrary();
    void SweepOldLeftovers();
    // 上一次只准备的联动测试，游戏还连着时返回原因（新测试会断开它）；否则为空。
    [[nodiscard]] QString LiveLinkPreparedBusy() const;
    // Agent 进游戏测试：map_test_start / map_test_stop / map_test_eval（MapTestAgentActions.cpp）。
    QJsonObject MapTestTool(const QString& name, const QJsonObject& arguments);
    // 工具说的是哪一局：带了 visible 就按它；没带时是助手最近开的那一局，助手没开过就是作者自己开的。
    [[nodiscard]] MapTestSlot& ToolTest(const QJsonObject& arguments);
    [[nodiscard]] QString ToolTestEnded(const MapTestSlot& slot) const; // 这一局没在跑；另一格还开着时说明怎么看它
    void AddHowTestEnded(const MapTestSlot& slot, QJsonObject& result); // 等收尾做完，不是正常退出时写进 game_ended
    void AuthorTookShownTest(); // 屏幕上这一格换成了作者自己开的一局
    QJsonObject MapTestSteps(const QJsonObject& arguments);
    std::optional<QJsonObject> LuaTestNotReady(const QElapsedTimer& clock, int wait);
    QJsonObject MapTestScenarioResult(const QJsonObject& arguments);
    QJsonObject MapTestCapture(const QJsonObject& arguments);
    QJsonObject MapTestCaptureBurst(MapTestSlot& slot, int frames, int interval);
    // 热重载与测试步骤共用：在后台对测试副本任务做脚本预检并生成 Lua 测试单元；thenInWorker 在同一后台线程接着执行。
    War3Map::Status RunLuaTestPreflight(War3Map::QtProject::MapSaveJob& task, const QString& label,
        const std::function<void()>& thenInWorker = {});
    // 本局测试仍对应当前地图：生成的触发器 Lua 要求修订不变；手写 Lua 文件按内容比对，应用草稿后仍可热重载。
    [[nodiscard]] bool LuaTestSessionCurrent() const;
    QJsonObject LuaTestReload(bool submit);
    void CreateLuaTutorialMap();
    void RunMapCreate(War3Map::Services::MapCreateOptions options, const QString& output);
    // 作者手写 Lua（exec-lua 入口）的热重载：按文件把测试开始后改过的 .lua 送进游戏。
    QJsonObject LuaFileReload(bool submit);
    void SnapshotLuaFileBaseline(const std::filesystem::path& frozenMap = {});
    bool LuaFileDiffersFromBaseline(const QString& path, const std::string& sha256) const;
    void RememberReloadedLuaFile(const QString& path, const std::string& sha256);
    void UpdateLuaReloadPending();
    [[nodiscard]] bool HasHLuaProject() const;
    void HLuaAction(const QString& action);
    bool BuildHLuaMap(const std::filesystem::path& target, War3Map::HLua::BuildTarget mode,
        bool retainLink = false, bool idsOnly = false, bool showIds = false);
    bool SaveHLuaMap(bool choosePath);
    [[nodiscard]] bool HLuaOutputAdoptionCurrent(const std::filesystem::path& output, std::string_view sha256) const;
    void PollLuaTestReload();
    void SaveEditorProject();
    void SaveEditorProjectAs();
    void OpenEditorProject();
    void CheckGameBuild();
    void LoadMapData();
    void ShowMapData();
    void ScheduleRecovery();
    void ApplyRecoveryPreferences(const War3Map::Agent::RecoveryPreferences& preferences);
    void WriteRecovery();
    [[nodiscard]] bool WaitForRecoveryExit();
    void DropRecoveryPoints();
    // 没有草稿，修改也都存好了。打开过工程的看工程：撤销回原图也可能是还没保存的工程修改。
    [[nodiscard]] bool EditsSaved() const;
    void RestoreRecovery();
    void SetupProjectNotices();
    void ResetProjectWatch();
    void RefreshProjectWatch();
    bool CheckProjectSources();
    // 该提示哪一个恢复点；没有就是空的。
    [[nodiscard]] QString RecoveryToOffer() const;
    void ShowRecoveryNotice();
    [[nodiscard]] bool ShowsMapFileNotice() const; // 提示条上现在说的是不是地图文件的事
    void UpdateProjectNotice();
    [[nodiscard]] std::optional<War3Map::EditScopeSnapshot> CaptureEditScopes() const;
    void ResetEditTracking();
    bool ObserveEditState(const std::string& description);
    void ObserveObjectEdit(int typeIndex);
    void ObserveTriggerEdit();
    void UpdateEditDirtyFlags();
    void CommitMapEditBaseline();
    void SelectUiDataRoot();
    void SelectLuaMapTarget();
    void ClearLuaMapTarget();
    void SelectGameRoot();
    void SelectExtraIconDir();
    bool ApplyExtraIconDir(const std::filesystem::path& selected, bool persistSettings, bool announce);
    void LoadUiDataRootFromSettings();
    void LoadGameRootFromSettings();
    bool ApplyGameRoot(const std::filesystem::path& war3Root, bool announce);
    // 挂上游戏目录后换字符串表：优先采用启动时后台预读的字符串表与游戏物编目录（来源一致才用）。
    void RefreshWorldEditStringsAfterGameRoot();
    void ValidateWorkspace();
    void ExportCandidate();
    void UpdateExportAvailability();
    void SetupCommandPalette();
    // 移除不在的插件留在图里的数据：pluginId 为空时让用户从这张图里不在的插件中选。
    void RemovePluginDataInteractive(const QString& pluginId = {});
    // 开图提示：每个不在的插件一条（问题列表“插件数据”），行内“查看…”打开 ShowPluginData。
    void RefreshPluginDataNotices();
    void ShowPluginData(const QString& pluginId);
    [[nodiscard]] static QString PluginDataNoticeSubsystem();
    [[nodiscard]] QString PluginDataNoticePlugin(const QModelIndex& index) const;
    void SetupMapFileDrop();
    void ShowCommandPalette(const QString& initial = {});
    void ShowGlobalSearch();
    void ShowMapSizeAnalysis();
    [[nodiscard]] War3Map::Result<War3Map::Services::MapSizeReport> QueryMapSizeAnalysis(std::string_view expectedRevision);
    void ActivateMapSizeRow(const War3Map::Services::MapSizeRow& row, std::string_view expectedRevision);
    void ActivateSearchImportedFile(const War3Map::Services::ProjectSearchRow& row);
    [[nodiscard]] War3Map::QtApp::ProjectSearchIndexer& SearchIndexer();
    // 查手上最新的一份内容，不是最新时顺便去整理；还没有时返回 PROJECT_SEARCH_PREPARING。
    [[nodiscard]] War3Map::Result<War3Map::Services::ProjectSearchPage> QueryProjectSearchPage(std::string_view query,
        const War3Map::Services::ProjectSearchOptions& options, std::size_t pageLimit,
        const War3Map::Services::ProjectSearchCursor* cursor = nullptr);
    void RegisterCommandAction(const std::string& id, QAction* action, const QString& group);
    void ExecuteCommand(const std::string& id);
    void InvalidateCommandContext();
    [[nodiscard]] QString RefreshCommandMapSnapshot();
    void SetupChangesPanel();
    void SetupRoom(); // 联机面板（RoomActions.cpp）
    void ToggleRoomPanel();
    [[nodiscard]] QString RefuseReceivedPrograms(bool interactive); // 不测试的原因；可以测试时为空
    void RefreshChangesPanel();
    void ScheduleChangesRefresh();
    void ShowChangesPanel();
    void RevertProjectChange(const War3Map::Services::ProjectChangeRow& row);
    void RevealProjectChange(const War3Map::Services::ProjectChangeRow& row);
    void CheckChangesSave();
    [[nodiscard]] std::string CommandDocumentIdentity() const; // 换了一份打开的内容才变；是下面这个修订的开头
    [[nodiscard]] std::string CommandContextRevision() const;
    [[nodiscard]] std::vector<CommandPalette::Entry> QueryCommandPalette(const QString& query, bool commandsOnly);
    void ActivateSearchResult(const War3Map::Services::ProjectSearchRow& row);
    void UpdateBreadcrumb();
    void UpdateStatusBar();
    void AddDiagnostic(
        const QString& level,
        const QString& subsystem,
        const QString& code,
        const QString& message);
    void ResetProjectState();
    [[nodiscard]] bool CheckPendingTerrainCommit(const QString& action);
    [[nodiscard]] bool ConfirmDiscardPendingEdits(const QString& action, bool allowDiscard = true);
    // 确定要关掉这张地图了：离开房间。离开时还会写进来最后几处别人的修改，有的话再问一遍要不要保存。
    [[nodiscard]] bool LeaveRoom(const QString& action, bool allowDiscard = true);
    [[nodiscard]] bool MayCloseMap(const QString& action); // 从问房间怎么办到离开房间，整套
    // 打开着的地图文件被别的程序存过、移走了（MapFileActions.cpp）。
    void SetupMapFileWatch();
    [[nodiscard]] QString WhyKeepMap() const; // 不能自己重新载入的原因，写在提示条上；空着就是可以
    [[nodiscard]] bool BusyForReload() const; // 手上正做着一件事，这会儿先不换
    void ReloadMapWhenFree();
    bool ReloadMap(bool byItself);
    [[nodiscard]] bool MapFileIsAsOpened(); // 磁盘上的这张图还是不是打开时的那一份
    [[nodiscard]] War3Map::SourceFileState ReadMapFileState();
    enum class MapFileAnswer { Same, Replace, SaveAs, Cancel, Refused };
    // 写回之前：文件被别的程序占着，或者不是打开时的那一份，就问作者；不能问（助手、无界面）就拒绝，原因进错误列表。
    [[nodiscard]] MapFileAnswer AskAboutMapFile(bool mayAsk);
    [[nodiscard]] MapFileAnswer AskAboutHeldMapFile(bool mayAsk);

    QLineEdit* globalSearch_ = nullptr;
    QAction* saveProjectAction_ = nullptr;
    QAction* saveMapAction_ = nullptr;
    QAction* saveMapInPlaceAction_ = nullptr;
    QAction* buildMapAction_ = nullptr;
    QAction* testMapAction_ = nullptr;
    QAction* matchTestAction_ = nullptr;
    MapTestSlot shownTest_, unseenTest_;
    MapTestSlot* toolTest_ = nullptr; // 助手最近开的那一局；作者自己开的占了那一格以后为空
    QPointer<War3Map::QtApp::MatchTestRun> matchTest_;
    std::shared_ptr<War3Map::QtApp::MatchTestChoice> lastTogether_; // 上次和房间里的人一起时怎么坐的
    War3Map::QtApp::RoomMatchGame* roomGame_ = nullptr;
    std::unique_ptr<War3Map::QtApp::WarVKLiveLinkController> warvkLiveLink_;
    std::shared_ptr<War3Map::Services::MapTestWorkspaceLease> liveLinkPreparedFiles_;
    // 助手启动测试时带的场景：启动前交给工程编进测试副本。
    std::optional<War3Map::Services::MapTestScenarioRequest> pendingMapTestScenario_;
    QAction* luaReloadAction_ = nullptr;
    QAction* luaAutoReloadAction_ = nullptr;
    std::optional<War3Map::Script::LuaTriggerUnit> luaTestGenerated_;
    std::optional<std::vector<std::string>> luaTestInstalledBindings_;
    std::string luaTestMapBinding_;
    std::shared_ptr<War3Map::Services::LuaTestReloadController> luaReloadController_;
    std::shared_ptr<War3Map::Services::LuaTestMailboxSession> luaRuntimeMailbox_;
    std::shared_ptr<War3Map::Script::MapTestLaunchLease> luaTestLease_; // 热重载连着的那一局；一次只连得上一局
    std::uint64_t luaTestGeneration_ = 0;
    std::filesystem::path luaTestSource_; // 启动测试时打开的地图
    std::optional<std::array<std::uint64_t, 2>> luaReloadSubmittedRevision_;
    QTimer* luaReloadPoll_ = nullptr;
    std::uint32_t luaRuntimeDiagnosticSequence_ = 0;
    QString luaReloadLastStatus_;
    struct LuaFilePending { QString path; std::string module, source, sha256; };
    bool luaFileReload_ = false;
    bool luaFileReloadStopped_ = false;
    bool luaFileAutoReloadPending_ = false;
    std::optional<std::array<std::uint64_t, 2>> luaFileDiffRevision_;
    QStringList luaFileChangedPaths_;
    std::map<QString, std::string> luaFileBaseline_; // AssetKey → 游戏中当前正文的 SHA
    std::map<QString, std::string> luaFileFrozenBaseline_;
    std::int32_t luaFileVmGeneration_ = 0;
    std::vector<LuaFilePending> luaFileQueue_;       // 首项为已发送、等待游戏确认的文件
    std::uint32_t luaFileSequence_ = 0;
    QString luaFileLastMessage_;
    std::filesystem::path hluaOutputPath_;
    std::string hluaLastOutputSha256_;
    struct HLuaOutputAdoption {
        std::filesystem::path path;
        std::string sha256;
        std::uint64_t generation=0,revision=0;
    };
    std::optional<HLuaOutputAdoption> hluaOutputAdoption_;
    std::string hluaBuiltHslkSha256_;
    std::string hluaBuiltFrameworkSha256_;
    std::set<std::string> hluaAuthorPaths_;
    bool hluaRebuildRequired_ = false;
    QAction* exportAction_ = nullptr;
    QAction* mapDataAction_ = nullptr;
    QToolBar* projectNoticeBar_ = nullptr;
    QLabel* projectNoticeText_ = nullptr;
    QPushButton* projectNoticeAction_ = nullptr;
    QPushButton* projectNoticeDismiss_ = nullptr;
    QPushButton* projectNoticeForget_ = nullptr;
    // 上一次打开工程失败的原因（第一条诊断）；恢复提示条点“恢复编辑”失败时显示在提示条上。
    QString lastProjectOpenFailure_;
    QString recoveryFailure_;
    bool reloadMapByItself_ = false;
    bool mapReloadWaiting_ = false;
    bool mapNoticeDismissed_ = false; // 作者点了“稍后”；文件再变一次就重新提示
    QString mapReloadFailure_;
    enum class MapReload { None, ByItself, Asked };
    MapReload mapReload_ = MapReload::None;
    std::optional<War3Map::IO::FileGlance> mapFileAgreed_; // 作者同意换掉的是哪一版
    bool mapFileRechecked_ = false;
    [[nodiscard]] std::string ProjectFingerprint() const;
    StartupMode startupMode_ = StartupMode::Normal;
    bool saveInProcessOnly_ = false;
    // 事件转发的状态：开图函数的嵌套层数、这一轮里有没有真的开成、已经通告过的地图和主题。
    int openNesting_ = 0;
    bool openedInside_ = false;
    bool mapAnnounced_ = false;
    std::string announcedMapPath_;
    std::string announcedTheme_;
    // 最近一次 RunMapSave 是否因作者在确认框里选了取消而没有写出；测试据此安静结束，不报保存失败。
    bool saveCancelledByUser_ = false;
    std::optional<AfterTerrain> afterTerrain_; // 等地形画完接着做的事
    War3Map::QtProject::LegacyMapBackupCheck* legacyMapBackupCheck_ = nullptr;
    bool autoRecoveryEnabled_ = true;
    bool writingRecovery_ = false;
    bool recoveryRequested_ = false;
    bool recoveryObsolete_ = false; // 正在写的这个恢复点用不着了，写完就删
    QThread* recoveryWorker_ = nullptr;
    std::shared_ptr<War3Map::QtProject::ProjectSaveJob> recoveryJob_;
    bool recoveryExitWaiting_ = false;
    // 仅自有 HeadlessProbe 夹具注入启动前异常；正常用户会话不调用。
    std::function<void(int)> recoveryStartupStageHook_;
    std::unique_ptr<War3Map::QtProject::RecentMapsStore> recentMapsStore_;
    QVector<War3Map::Shell::RecentMapListEntry> recentMapRows_;
    QString recentMapsMessage_;
    QPointer<War3Map::Shell::RecentMapsList> startupRecentMaps_;
    QPointer<War3Map::Shell::RecentMapsList> menuRecentMaps_;
    QPointer<War3Map::Shell::RecentMapsList> managedRecentMaps_;
    QPointer<QDialog> recentMapsManager_;
    QMenu* recentMapsMenu_ = nullptr;
    QStackedWidget* workspacePages_ = nullptr;
    QWidget* startupPage_ = nullptr;
    bool startupDismissed_ = false;
    War3Map::UiKit::ThemeManager* themeManager_ = nullptr;
    CommandPalette* commandPalette_ = nullptr;
    QPointer<War3Map::QtApp::GlobalSearchDialog> globalSearchDialog_;
    QPointer<War3Map::QtApp::MapSizeDialog> mapSizeDialog_;
    std::unique_ptr<War3Map::QtApp::ProjectSearchIndexer> searchIndexer_;
    std::string commandWindowId_;
    std::string commandDocument_; // 上次内容变化时的 CommandDocumentIdentity
    std::uint64_t commandContextGeneration_ = 1;
    std::string commandMapRevision_;
    std::unique_ptr<War3Map::MapDocument> commandMapDocument_;
    std::unique_ptr<War3Map::Services::MapDataQuerySnapshot> commandMapSnapshot_;
    QDockWidget* changesDock_ = nullptr;
    ChangesPanel* changesPanel_ = nullptr;
    QAction* changesAction_ = nullptr;
    QDockWidget* roomDock_ = nullptr;
    QAction* roomAction_ = nullptr;
    War3Map::QtApp::RoomController* room_ = nullptr;
    War3Map::UiKit::FieldPresence* fields_ = nullptr;
    bool changesRefreshQueued_ = false;
    bool changesChecking_ = false;
    bool mapDropQueued_ = false;
    QLabel* breadcrumb_ = nullptr;
    QLabel* statusModCount_ = nullptr;
    QLabel* statusLiveLink_ = nullptr;
    War3Map::UiKit::NotificationStack* notificationStack_ = nullptr;
    QToolButton* notificationsButton_ = nullptr;
    QTimer* notificationTimer_ = nullptr;
    QTimer* pageWarmup_ = nullptr;
    void StartPageWarmup(); // 空闲时提前建好没打开过的页面（PageWarmup.cpp）
    void WarmNextPage();
    QElapsedTimer notificationClock_;
    bool notificationSyncQueued_ = false;
    // 第三方 Lua 插件（用户目录、已确认）：启动时加载一次；“插件”菜单只在有插件往里放东西时显示。
    std::unique_ptr<War3Map::QtApp::PluginRuntime> pluginRuntime_;
    QMenu* pluginsMenu_ = nullptr;
    QToolButton* pluginsButton_ = nullptr;
    void LoadUserPlugins();
    // 第三方插件的 Agent 工具进助手与外部 MCP 的工具表。插件运行时和助手工具谁先建都行，两处都调；只登记一次。
    void RegisterPluginAgentTools();
    bool pluginAgentToolsRegistered_ = false;
    // 同一轮里刚从错误列表删掉又原样加回的错误（ReplaceDiagnostics 刷新）不再弹卡。
    std::set<QString> recentlyRemovedErrors_;
    bool removedErrorsClearQueued_ = false;
    QLabel* statusConfig_ = nullptr;

    using PendingImport = War3Map::QtProject::PendingImport;
};
