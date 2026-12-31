#pragma once
#include <chrono>
#include <deque>
#include <variant>

#include "Modules/EditorModule.h"
#include "Modules/SelectionReporter.h"
#include "SlotMenus.h"
#include "War3MapCore/Plugins/WorldMarkers.h"
#include "War3MapCore/Render/EditorOverlay.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/TerrainBlockEditing.h"
#include "War3MapCore/MapData/TerrainHeightfield.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Render/TerrainCliffs.h"
#include "War3MapCore/Render/TerrainPreviewMesh.h"
#include "War3MapCore/Render/WarVKLightingPreview.h"
#include "WorldLightingProvider.h"
#include "War3MapCore/RenderPluginV2.h"
#include "War3MapCore/Services/WorldSelection.h"
#include "War3MapCore/Services/WorldInstanceRegistry.h"
#include "WorldEnvironment.h"
#include "WorldShadowRelationMemo.h"
#include "WorldSelectionProperties.h"
#include "WorldStartLocations.h"
#include "WorldAnimationDiagnostics.h"
#include "WorldGeosetLimitMarks.h"
#include "WorldPlacementModels.h"
#include "WorldGroundObjects.h"
#include "WorldPlacementPending.h"
#include "WorldNearbyModels.h"
#include "WorldPointLightPanel.h"
#include "WorldInstanceTiming.h"
#include "RenderPluginFailure.h"
#include "TerrainWaterEditPreparation.h"
#include "Widgets/ObjectResourcePicker.h"
#include "War3MapCore/MapData/TerrainResizeEditing.h"

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVector>
#include <QJsonObject>
#include <QImage>
#include <map>
#include <set>
#include <string>
#include <tuple>

class QAbstractButton;
class QButtonGroup;
class QComboBox;
class QCheckBox;
class QFrame;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QDoubleSpinBox;
class QShortcut;
class QSlider;
class QSpinBox;
class QSplitter;
class QTimer;
class QMainWindow;
class QDockWidget;
class QStackedWidget;
class QThread;
class QTreeView;
class QModelIndex;
class QTimeEdit;
class QVariantAnimation;
class QVBoxLayout;
namespace War3Map::QtProject { class EditorProject; struct AuxiliaryEditBinding; class WorldPickBroker; }
namespace War3Map::Services { struct AuxiliaryEditRequest; }
namespace War3Map::QtApp { class ObjectCatalogWidget; struct ObjectViewEntry; }
namespace War3Map::UiKit { class ElidedLabel; class SlidingHighlight; }
namespace War3Map::Render { struct TerrainGroundMesh; struct AnimatedModelScene; struct AnimationView; struct CapturedFrameRgba; class AnimationDiagnosticQuery; }

namespace War3Map::Modules {
class WorldViewport;
class WorldResourceReader;
struct WorldTerrainSources;
struct WorldDayNightModels;
class WorldSurfaceMaterialPanel;
class WorldAnimationPlayer;
class WorldPlacementLookPanel;
class WorldPlacementPreview;
class WorldSelectionPresenter;
class WorldBuildingSplatPresenter;
class WorldModelBugPlaceholderPresenter;
class WorldPremPresenter;
class WorldCliffLayerPresenter;
class WorldPathingSlabLayer;
class WorldSkyLayer;
class WorldShoreLayer;
class WorldOutlinerModel;
class WorldAssetBrowser;
class WorldScatterBrush;
struct WorldTerrainCache;
struct WorldTerrainLoaded;
class WorldTerrainHeightRules;
struct WorldPlacementPresentationCandidate;
struct WorldPlacementGround;
struct WorldPathingHelperCache;
struct WorldPathingHelperPrepared;

using WorldTerrainMesh = Render::TerrainPreviewMesh;

// 地形快照到预览网格的只读适配。大地图按固定步长抽样，始终保留末行/末列。
[[nodiscard]] Result<WorldTerrainMesh> BuildWorldTerrainMesh(const MapData::TerrainGridSnapshot& terrain);
// 诊断列表中第一条错误的文本（没有错误时给通用说明）。
[[nodiscard]] QString WorldDiagnosticText(const std::vector<Diagnostic>& diagnostics);
// 视口单击/框选的修饰键：Shift 加选，只按 Ctrl 切换（已选移出、未选加入），都不按为替换。
// 框选同理：Ctrl 框选切换框内对象（与资源管理器 Ctrl 框选一致）。
[[nodiscard]] Services::SelectionMode ViewportSelectionMode(Qt::KeyboardModifiers modifiers) noexcept;

struct WorldModelDiagnosticsCapture {
    QImage image;
    QJsonObject binding;
    QString exportText;
};

class WorldModule final : public QObject, public Shell::EditorModule {
    Q_OBJECT
public:
    explicit WorldModule(QtProject::EditorProject& project, const War3RenderPluginApiV2* backend = nullptr);
    ~WorldModule() override;
    [[nodiscard]] Shell::ModuleInfo Info() const override;
    [[nodiscard]] QWidget* Widget() override;
    // 与实例、区域、设置共用地图数据撤销栈；焦点在点光面板里时是 WarVK 设置所在的地图设置撤销栈。
    [[nodiscard]] QUndoStack* UndoStack() override;
    void AttachHost(Shell::ModuleHost* host) override {
        host_ = host;
        selectionReporter_.SetHost(host);
    }
    // 材质面板的图片选择用共用资源选择器（与物编、界面编辑、触发器同一份索引）。
    void SetResourcePickerFactory(ObjectResourcePickerFactory factory);
    // 组装处注入共用的插槽宿主；不注入时用模块自带的一份。要在建页面之前调用。
    void SetSlotMenus(QtPlugins::SlotMenus* menus) { slotMenus_.Attach(menus); }
    // “在地图中选择”（WorldMapPick.cpp）：登记为点选的一方。有请求时切到选择工具、打开所需的区域 / 镜头显示，
    // 单击对象、目录项交给请求方判定，不改选择也不拖动；Esc、换工具或离开世界页即取消，退出后恢复原来的选择。
    void SetWorldPick(QtProject::WorldPickBroker* broker);
    [[nodiscard]] bool MapPicking() const;
    // 点选时这个对象能否被命中：可见、属于请求的类别且请求方预判能接受（锁定的也能引用）。
    // 视口据此让开其余实例，点击落到后面的对象或地面上的区域 / 镜头；不在点选时返回 false。
    [[nodiscard]] bool MapPickTargetable(const Services::WorldObjectId& id) const;
    [[nodiscard]] bool Reveal(const Shell::NavigationTarget& target) override;
    [[nodiscard]] QJsonObject SaveViewState() const override;
    void RestoreViewState(const QJsonObject& state) override;
    // 插件面板（host = world，插槽 world.dock）：停进世界页的停靠区。页面还没建时先记下，建好后加入；
    // 存过的布局里有它（按 objectName）时放回原处，否则停在 area 一侧。
    void AddPluginDock(QDockWidget* dock, Qt::DockWidgetArea area);
    // 换掉这个插件画在视口里的全部标记；空列表清掉。只对当前地图有效。
    void SetPluginMarkers(const QString& pluginId, std::vector<Plugins::WorldMarker> markers);
    // 联机时别人选中的东西：在地上画一圈他的颜色。每次重画时现找是哪一行，地图改过也不会指错。
    // 没选东西时画他正在看或正在刷的那一处地面。
    struct Visitor { std::function<std::optional<Services::WorldObjectId>()> find; Render::OverlayColor color{}; std::optional<std::array<double, 2>> ground; };
    void SetVisitors(std::vector<Visitor> visitors);
    // 作者正在看的地面，刷地形时是笔刷所在的位置；世界页还没打开过时为空。
    struct GroundFocus { std::array<double, 2> at{}; bool brushing = false; };
    [[nodiscard]] std::optional<GroundFocus> Focus() const;
    [[nodiscard]] QTreeView* Outliner() const noexcept { return outliner_; } // 世界页还没打开过时为空
    // 场景目录里的行；目录还没建、没加载到或被筛掉时无效。
    [[nodiscard]] QModelIndex OutlinerRow(const Services::WorldObjectId& id) const;
    [[nodiscard]] std::optional<QJsonObject> CaptureNavigationBookmark() const override;
    [[nodiscard]] Shell::NavigationRestoreResult RestoreNavigationBookmark(const QJsonObject& state) override;
    [[nodiscard]] bool PrepareNavigationLeave() override;
    [[nodiscard]] WorldViewport* Viewport() const noexcept { return viewport_; }
    // 切图或重建期间拒绝向工具暴露保留的旧画面。
    [[nodiscard]] WorldViewport* ViewportForTools() const;
    [[nodiscard]] WorldScatterBrush* ScatterForTools() const noexcept { return scatter_; }
    // 散布调色板类型是否存在：与普通摆放用同一份物编目录检查。
    [[nodiscard]] Status ScatterTypeStatus(ObjectData::ObjectType type, const std::string& rawcode);
    [[nodiscard]] WorldAnimationPlayer* AnimationPlayer() const noexcept { return animation_; }
    // 探针等待只读轻量终态；每次整图 Refresh 都先清除上一代失败。
    [[nodiscard]] bool TerrainLoadFailed() const noexcept { return terrainLoadFailed_; }
    [[nodiscard]] bool ModelLoadFailed() const noexcept { return modelLoadFailed_ && modelLoadGeneration_ == generation_; }
    // 读取真实控件/播放器状态；保留的旧画面不能替代服务就绪或完成帧证据。
    [[nodiscard]] QJsonObject PlaybackDiagnosticSnapshot() const;
    // 岸边浪花：要显示几段、交给渲染器没有、当前帧有多少粒子；没有浪花时 waves 是 0。
    [[nodiscard]] QJsonObject ShoreWaveState() const;
    void RemoveShoreWaves(); // 测量对照用：这个窗口里不再显示浪花
    // 命令面板的“新建区域”：切到拖出新区域的工具；地形还没显示出来时等它显示后再切。
    void StartNewRegion();
    // GUI线程只读captured字段/当前接受场景；不触发资源读取或GPU操作。
    [[nodiscard]] QJsonObject ModelDiagnosticSnapshot() const;
    // 常规进度查询只遍历有界页，复用已接受场景的公共诊断，不重捕整张地图。
    [[nodiscard]] QJsonObject ModelDiagnosticProgressSnapshot(std::uint32_t offset = 0, std::uint32_t limit = 16) const;
    // 廉价等待门；不构造全量列表、不访问资源。真实捕获另核完成的同一来源/修订。
    [[nodiscard]] bool ModelDiagnosticsReady() const;
    // 当前地图已完整捕获，仅允许空来源或明确的原版开始位置 sloc。
    // 不要求无关的建筑贴画目录可用，也不把模型加载失败当作纯地形。
    [[nodiscard]] bool TerrainOnlySceneReady() const;
    [[nodiscard]] QJsonObject TerrainOnlySceneDiagnosticSnapshot() const;
    // 探针验收静态回退用：跳过动画场景，只准备静态模型。须在打开地图前设置，不写入用户设置。
    void SetStaticModelsOnly(bool enabled) noexcept { staticModelsOnly_ = enabled; }
    // 当前地形这一代的静态模型场景已提交，且没有读取任务在运行。
    [[nodiscard]] bool StaticModelSceneReady() const;
    [[nodiscard]] Result<WorldModelDiagnosticsCapture> CaptureModelDiagnosticsView();
    // capture须来自成功的Viewport完成帧读回；只核同次层与当前typed计划，不制造GPU回执。
    // 不授予可见、点选或游戏签收。
    [[nodiscard]] Result<QJsonObject> ModelBugPlaceholderCaptureSnapshot(const Render::CapturedFrameRgba& capture) const;
    [[nodiscard]] Result<QJsonObject> ModelPremCaptureSnapshot(const Render::CapturedFrameRgba& capture) const;
    void ApplyEffectQualityFromSettings();
    // 视口投影跟随设置 world/gameProjection。
    void ApplyViewportProjectionFromSettings();
    // 运行时重启世界渲染（命令 world.renderer.restart）：进程里所有世界视口一起重启，返回重启了几个。
    int RestartRenderers();
    // 有没有已经建好渲染器的世界视口；没有时改了渲染设置不用问，下次建渲染器自然按新设置。
    [[nodiscard]] bool RendererActive() const;
    // WarVK 光照预览（WorldWarVKLighting.cpp，设置 world/warvkLighting）：开着且插件支持 grid 格式 2 时，地表不烘焙光照，
    // 地表与模型按 WarVK 的规则在预览时刻打光；插件不支持时照旧显示。工具栏与将来的 Agent 接口共用这些入口。
    // persist 为 false 时不写设置（探针等一次性用途）。
    void SetWarVKLighting(bool enabled, bool persist = true);
    [[nodiscard]] bool WarVKLighting() const noexcept { return warvkLighting_; }
    [[nodiscard]] bool WarVKLightingActive() const;
    // 预览时刻（0..24 时）。没选过时取地图默认：WarVK 命令定住的时刻，否则 08:00；换图后回到默认。
    void SetWarVKLightingHours(float hours);
    [[nodiscard]] float WarVKLightingHours() const;
    [[nodiscard]] const Render::WarVKLightingInputs& WarVKLightingInputs() const noexcept { return warvkLightingInputs_; }
    // 预览关着或后端不支持时为 true；开着时要等地表按不烘焙光照重建完、光照覆盖已提交、没有排队的地形重建。
    [[nodiscard]] bool WarVKLightingSettled() const;
    // 当前预览时刻的 WarVK 世界光与提交给视口的光照（探针元数据、将来的 Agent 查询共用）。
    [[nodiscard]] QJsonObject WarVKLightingSnapshot() const;
    // 太阳阴影随光照预览一起提交（地图 csm.setEnabled 关掉时不画）。enabled=false 只关阴影，debugMode 0..3 为 WarVK 的
    // 阴影调试模式；只在本进程生效，不写设置（探针对比用）。
    void SetWarVKSunShadows(bool enabled, std::uint32_t debugMode = 0);
    // 工具栏“路径阻断器”显示开关（点击辅助与占地格子一起）；不写设置，探针对照用。
    // 工具栏在世界页第一次建页时才有，之前调用返回 false、不生效。
    [[nodiscard]] bool SetPathingHelpersShown(bool shown);
    // 作者的太阳阴影设置（编辑器设置 world/warvkSunShadows、world/warvkShadowResolution，不写地图）：开关默认开；阴影图
    // 分辨率 0 = 与游戏相同（插件默认 4096），另可 2048、1024，其余值返回 false。persist 为 false 时只在本进程生效。
    void SetWarVKSunShadowsEnabled(bool enabled, bool persist = true);
    [[nodiscard]] bool WarVKSunShadowsEnabled() const noexcept { return warvkSunShadows_; }
    bool SetWarVKShadowResolution(std::uint32_t resolution, bool persist = true);
    [[nodiscard]] std::uint32_t WarVKShadowResolution() const noexcept { return warvkShadowResolution_; }
    // 探针：在地图自己的 WarVK 命令之后多套用这些命令（只在本进程，不写地图），随即重算光照预览。
    void SetWarVKExtraCommands(std::vector<std::string> commands);
    void Refresh();

signals:
    void RenderPluginFailed(const War3Map::Modules::RenderPluginFailure& failure);
    // 世界视口的镜头已提交（转发 WorldViewport::MinimapCameraChanged；视口在世界页首次打开时才创建）。
    void ViewportCameraChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    [[nodiscard]] Result<std::vector<std::byte>> ReadTerrain() const;
    void RecordTerrainLoad(const char* stage, std::vector<Diagnostic> diagnostics = {}, bool failed = false);
    void RecordModelLoad(const char* stage, std::vector<Diagnostic> diagnostics = {}, bool failed = false);
    // 工具不得把切图/地形重建期间保留的旧画面绑定到新工程。
    // 地形显示后在后台读取摆放模型；换代时丢弃过期结果。
    void StartModels(std::uint64_t generation);
    void StartAnimatedModels(std::uint64_t generation);
    // 第一次打开大图时先显示镜头附近的模型；整图加载同时进行，完成后整体替换。
    void StartNearbyModels(std::uint64_t generation, const WorldPlacementCapture& placed, const WorldTerrainSources& sources,
        const Render::AnimationView& view);
    void StartPlacementPreview();
    [[nodiscard]] bool PlacingLooks() const; // 正在摆放的是装饰物或可破坏物：样子由 look_ 决定
    void StartStaticModels(std::uint64_t generation, QString animationReason = {});
    void ReportModelPreparationFailure(const QString& stage, const std::vector<Diagnostic>& diagnostics);
    void SetupAnimationControls();
    void BindInstanceDiagnostics();
    // 把这次辅助物准备读到的 WE 坏模型占位交给占位层（WorldModuleAnimation.cpp）。
    void SyncEditorHelperArt();
    // 按当前阻断器、显隐和地形重建占地格子层；“路径阻断器”关着时清掉（WorldModuleAnimation.cpp）。
    void RefreshPathingSlabs();
    void RefreshInstanceDiagnostics();
    void OpenModelDiagnostics();
    [[nodiscard]] std::vector<WorldModelDiagnosticRow> ModelDiagnosticRows() const;
    [[nodiscard]] const WorldGeosetLimitMarks& GeosetLimitMarks() const;
    void RefreshEffectBudgetStatus();
    [[nodiscard]] bool InstanceDiagnosticsCurrent() const;
    [[nodiscard]] bool EmptyModelCaptureCurrent() const;
    struct TerrainOnlyFacts {
        bool ready = false;
        bool unitsVerified = false, doodadsVerified = false;
        std::size_t startLocations = 0;
        const char* reason = "WORLD_MODEL_CAPTURE_NOT_CURRENT";
    };
    [[nodiscard]] TerrainOnlyFacts QualifyTerrainOnlyScene() const;
    void FinishEmptyModelCapture();
    // 主模型场景装好或清空之后调用。浪花自己读模型，地图里没有模型、或者模型只能静态显示时也有。
    void ShowShoreWaves(const WorldTerrainSources& sources);
    [[nodiscard]] QString InstanceDiagnosticText(const Services::WorldSelectionVersion& expected,
        const MapData::PlacementId& id) const;
    // 当前地图文档：有编辑会话时取其快照（含未保存的摆放/区域/镜头修改）。
    // 当前地图文档的只读共享快照（编辑会话内容没变时复用同一份，不重新解析）。
    [[nodiscard]] std::shared_ptr<const MapDocument> CurrentDocument() const;
    // 文档编辑/撤销/重做：静态路径原位重排；动画场景重建一次新身份与静态包。
    // 临时拖动和播放只传动态矩阵。区域/镜头叠加与选择一并更新。
    void RefreshPlacements();
    // 模型还在读的时候又改了地图：只动了区域、镜头的话读着的照样能用，返回 true；别的修改要等读完重来。
    [[nodiscard]] bool KeepModelLoad();
    bool StagePlacementInstances(const MapDocument& document, const WorldPlacementRefreshTimings& refresh = {});
    void BeginInstanceTiming(const WorldPlacementRefreshTimings& refresh = {}); // 这一次修订的增量从现在开始计时
    void QueuePlacementInstances();
    [[nodiscard]] std::optional<Services::WorldInstanceBinding> CurrentPlacementBinding() const;
    void RememberCreatedPlacements(std::span<const MapData::PlacementId> rows,
        std::span<const Render::ModelInstanceRequest> requests);
    void UpdateSelectionCircles();
    void RefreshBuildingSplats(bool rebindParent = false, const MapDocument* capturedDocument = nullptr);
    [[nodiscard]] Services::WorldSelectionVersion PlacementPresentationVersion() const;
    // 单位和物品落地用的当前显示地形与水面事实；返回值借用 terrain_，只在本次调用内使用。
    [[nodiscard]] WorldPlacementGround PlacementGround() const;
    [[nodiscard]] WorldGroundWork PlacementGroundWork() const; // 同一份事实，交给后台线程读桥和树的资源后重新落地
    // 主线程增量捕获之后调用：桥或树变了就按已读的资源重算全部单位的高度；有还没读过的资源时后台补读。
    void SyncGroundObjects(std::vector<Render::ModelInstanceRequest>& requests);
    void LoadGroundObjects(std::span<const Render::ModelInstanceRequest> requests);
    [[nodiscard]] bool PlacementsNeedReground(std::span<const Render::ModelInstanceRequest> requests) const;
    // 当前地形缓存里已完整校验、仍持有租约的读取器（连同缓存一起保活），供后台任务免散列打开新读取器。
    [[nodiscard]] std::shared_ptr<const WorldResourceReader> VerifiedTerrainReader() const;
    void RefreshMapEdits();
    void OnMapDocumentChanged();
    // 已载入（或正在载入）的场景来自哪张地图、哪次编辑会话、哪份来源文件。
    using SceneSource = std::tuple<QString, std::uint64_t, std::string, std::string>; // 路径、编辑会话、归档与目录的内容校验值
    [[nodiscard]] SceneSource CurrentSceneSource() const;
    // 材质表：Refresh 与只改材质表时共用的读取；只改材质表时不重读地形。
    static void LogWorldLoadWarnings(const char* what, const std::vector<Diagnostic>& diagnostics);
    [[nodiscard]] std::shared_ptr<const Render::SurfaceMaterialTable> ReadSurfaceMaterials() const;
    void ReloadSurfaceMaterials();
    // 物编修改（字段、新建/删除、撤销重做）只影响摆放模型、建筑贴画、辅助物和名称，不碰地形：
    // 合并同一次修改的多条通知，只重新捕获模型；页面隐藏时只记下，显示时再做。
    void ScheduleObjectDataReload();
    void ReloadObjectData();
    QTimer* objectDataReload_ = nullptr;
    bool objectModelsStale_ = false;
    // 只改了 WarVK 设置：点光面板自己重读；天空模型变了才重新捕获模型场景，地形不动。
    void ReloadWarVKSettings();
    // 地图 WarVK 设置的受管命令套成光照输入；地形完成读取后接上 DNC 模型并复核预览。
    void ReloadWarVKLightingInputs();
    // 模块创建时读一次保存的开关；世界页界面稍后才搭，搭界面时不再读，免得冲掉此前已设的开关（探针、Agent）。
    void LoadWarVKLightingSetting();
    void TerrainLoadedForWarVKLighting(std::shared_ptr<const WorldDayNightModels> dayNight);
    // 按当前开关、插件能力与地表是否烘焙光照，提交光照覆盖或排队重建地表。
    void ApplyWarVKLighting();
    [[nodiscard]] bool WarVKSunShadowsRequested() const;
    void QueueWarVKGroundRebuild();
    void SyncWarVKLightingControls();
    struct WarVKLightingFrame {
        war3_lighting::FrameLight light;
        std::optional<Render::SceneLight> unit;    // 地图这一时刻的单位昼夜光；没有 DNC 模型时为空
        std::optional<Render::SceneLight> terrain; // 地图这一时刻的地形昼夜光；没有 DNC 模型时为空
        War3RenderEnvironmentV2 environment{};
        std::optional<War3RenderTerrainLightV2> terrainLight; // 空 = 地表与模型同一组光
    };
    [[nodiscard]] WarVKLightingFrame ResolveWarVKLighting() const;
    // world.lighting（WorldLightingProvider）：WarVK 包登记的提供者 DLL 按状态区的命令、时刻和镜头算出视口的光。
    // 命令和时刻由世界页写进 WarVK 的状态区；光照钩子在每次提交镜头前调 EvaluateWarVKLighting。
    void PublishWarVKLightingCommands(const std::vector<std::string>& commands, const std::vector<Diagnostic>& failure);
    void PublishWarVKLightingState();
    bool EnsureWarVKLightingProvider();
    void EvaluateWarVKLighting();
    void ClearWarVKLightingOutputs();
    [[nodiscard]] bool WarVKLightingBaseActive() const;
    // 点光视口放置（WorldPointLights.cpp）：与摆放、地形块粘贴共用视口摆放模式，单击一次即结束。
    void StartPointLightPlacing(WorldPointLightPanel::Placement placement);
    // releaseViewport 为 false 时视口摆放模式已归别的工具，只清本模式的状态。
    void StopPointLightPlacing(bool releaseViewport);
    [[nodiscard]] bool RefreshEnvironment(); // 已改为完整重新读取时返回 true
    void CaptureAuxiliary(const MapDocument& document);
    // 界面框架（WorldPanels.cpp）：顶栏工具、左侧工具面板（场景目录 / 摆放 / 地形笔刷）、状态栏。
    enum class Tool { Select, Place, Terrain, Scatter, Region }; // 前四个的序号即工具页序号；新建区域时仍显示场景目录
    void BuildToolbar(QVBoxLayout* layout);
    void UpdateToolbarLayout();
    [[nodiscard]] QWidget* BuildToolPanel();
    [[nodiscard]] QWidget* BuildSelectPage();
    [[nodiscard]] QWidget* BuildPlacePage();
    void SyncPlacePage(); // 单位选所属玩家；装饰物和可破坏物选样子
    [[nodiscard]] QWidget* BuildTerrainPage();
    void BuildStatusBar(QVBoxLayout* layout);
    void ConnectEditing();
    // 当前工具：地形笔刷为等待重建暂停时仍算地形工具，面板和选中底块不跳动。
    [[nodiscard]] Tool CurrentTool() const;
    void UpdateToolState();
    void UpdateToolHint();
    // 场景目录停靠栏的紧凑标题：随当前工具状态与是否和其他面板成组变化。
    void SyncToolDockTitle();
    // 停靠面板的开关（WorldDocks.cpp）。登记过的面板列在“面板”菜单里，“恢复默认布局”按登记的位置摆回去。
    struct DefaultDock { QPointer<QDockWidget> dock; Qt::DockWidgetArea area; bool tabbed; }; // tabbed：和这一侧的第一个叠成标签页
    void AddDefaultDock(QDockWidget* dock, Qt::DockWidgetArea area, bool tabbed);
    void ShowDock(QDockWidget* dock);
    void ToggleDock(QDockWidget* dock); // 看得见就关掉，关着或挡在后面就显示出来
    void SyncDockButtons();
    void SizeDefaultDocks();
    void ResetDocks();
    [[nodiscard]] QPushButton* BuildPanelMenu(QWidget* parent);
    void UpdateStatusIndicators();
    void RefreshOutliner(std::shared_ptr<const MapDocument> owned = {});
    void SyncOutlinerSelection();
    void FilterOutliner(const QString& text);
    void ActivateOutlinerItem(const QModelIndex& index, bool center = false);
    [[nodiscard]] Services::WorldSelectionContext SelectionContext() const;
    bool RefreshSelectionContext(std::shared_ptr<const MapDocument> owned = {});
    void ApplySelectionSnapshot(const Services::WorldSelectionSnapshot& snapshot);
    // 选中上报：选中服务给的那一份（摆放、区域、镜头），标识用导航书签的编码。
    [[nodiscard]] Plugins::SelectionRecord CurrentSelection() const;
    bool SelectObjects(std::span<const Services::WorldObjectId> ids, Services::SelectionMode mode);
    [[nodiscard]] bool SelectionEditable() const;
    // 删除可混选区域、镜头与摆放；其余身份与来源条件同 SelectionEditable。
    [[nodiscard]] bool SelectionDeletable() const;
    [[nodiscard]] bool SelectionBoundToCurrentMap() const;
    // 选中的对象现在不能改（deleting 时：不能删）的原因；能改时为空。
    [[nodiscard]] QString SelectionRefusal(bool deleting = false) const;
    [[nodiscard]] std::uint64_t SelectionRevision() const;
    void SelectAllWorldObjects();
    void NudgeSelection(double dx, double dy);
    void DuplicateSelection();
    void RefreshAssetBrowser();
    void FlyTo(double x, double y, std::optional<double> distance);
    // 选中一个摆放实例并飞到它；身份与当前文档不吻合（已删除、序号错位）时拒绝，不猜替代对象。
    bool FocusPlacement(const MapData::PlacementId& id);
    void UpdateBrushCursor(std::optional<std::array<double, 2>> point);
    void RefreshTerrainPalette();
    void RefreshTerrainSwatches();
    void UpdateTerrainBrushControls();
    void EditTerrainTextureSlot(bool cliff, bool append);
    [[nodiscard]] MapData::TerrainBrushKind CurrentBrushKind() const;
    [[nodiscard]] std::optional<MapData::TerrainWaterBrushKind> CurrentWaterBrushKind() const;
    [[nodiscard]] static bool StructuralBrush(MapData::TerrainBrushKind kind, bool water) {
        return water || kind == MapData::TerrainBrushKind::CliffLevel || kind == MapData::TerrainBrushKind::CornerRamp
            || kind == MapData::TerrainBrushKind::StraightRamp;
    }
    // 接下来要画的那一笔是哪一种：记下来还没画的在前，然后才是笔刷栏里选着的。
    [[nodiscard]] MapData::TerrainBrushKind NextBrushKind() const {
        return heldStrokes_.empty() ? CurrentBrushKind() : heldStrokes_.front().choice.brush.kind;
    }
    [[nodiscard]] bool NeedsStructuralBrushRules() const {
        return terrainBlockPasting_ || StructuralBrush(NextBrushKind(),
            heldStrokes_.empty() ? CurrentWaterBrushKind().has_value() : heldStrokes_.front().choice.water.has_value());
    }
    [[nodiscard]] bool StructuralBrushEnforceWaterLimits() const;
    [[nodiscard]] bool WaterBrushCaptureCurrent() const;
    void QueueWaterBrushCapture();
    void StartWaterBrushCapture();
    void InvalidateWaterBrushCapture();
    [[nodiscard]] QWidget* BuildTerrainBoundsControls(QWidget* parent);
    void UpdateTerrainBoundsControls();
    void InvalidateTerrainBoundsControls();
    void StartTerrainBoundsTask(bool apply);
    enum class TerrainResizeAction { Read, Preview, Apply };
    [[nodiscard]] QWidget* BuildTerrainResizeControls(QWidget* parent);
    void UpdateTerrainResizeControls();
    void InvalidateTerrainResizeControls();
    void StartTerrainResizeTask(TerrainResizeAction action);
    // UI标识不进入Core普通笔刷枚举；浅水/深水只调用独立水刷事务。
    static constexpr int kShallowWaterBrushId = 1000, kDeepWaterBrushId = 1001;
    [[nodiscard]] QString TerrainName(const std::string& raw, const std::string& rawcode) const;
    // 右侧属性（WorldInspector.cpp）：选中对象的可编辑属性与地图概况。
    [[nodiscard]] QWidget* BuildInspector();
    void UpdateInspector(bool animate = false);
    void CommitPlacementFields();
    void CommitUnitAttributeField(QWidget* field);
    [[nodiscard]] std::uint32_t VariationCountOf(const std::string& rawcode) const; // 只有一种样子或不认识的类型为 1
    void UpdateVariationField(const WorldPlacementProperties& properties, bool changed, bool editable);
    void CommitPlacementVariation(QComboBox& field);
    void CommitRegionFields();
    void CommitCameraFields();
    void OpenSelectedDefinition();
    void ResetSceneFacts();
    // 地形与模型资源问题写进错误列表（来源“World.Resources”，内容变了才整体替换）。
    void PublishResourceProblems();
    struct ResourceProblem { std::size_t count = 0; QString reason; bool note = false; };
    using ResourceProblems = std::map<std::pair<QString, QString>, ResourceProblem>; // （模型路径，原因代码）
    void LogResourceProblems(const ResourceProblems& models);
    void ShowSceneFacts(const WorldTerrainLoaded& loaded, const Render::TerrainGroundMesh* ground, const QString& missingGround);
    // 网格交给视口以后就空了，所以没有贴图地面时用的个数要在交出去之前数好。
    void ShowTerrainFacts(const WorldTerrainMesh& mesh, std::size_t vertices, std::size_t triangles, const Render::TerrainGroundMesh* ground);
    // 编辑交互（WorldModuleEditing.cpp）：选择、拖动、删除、摆放、叠加线与状态文本。
    struct TerrainBrushChoice { // 落笔那一刻笔刷栏里的设置
        MapData::TerrainBrush brush; // 锚点和随机数到真正画的时候才定
        std::optional<MapData::TerrainWaterBrushKind> water;
        int cliffTexture = -1; // 悬崖贴图框里选中的序号，-1 是没有可用的
        bool waterLimits = true; // 勾着“限制水面高度”
    };
    [[nodiscard]] TerrainBrushChoice ReadBrushChoice() const;
    void StartTerrainStroke(double x, double y, const TerrainBrushChoice& choice);
    void ExtendTerrainStroke(double x, double y);
    void FinishTerrainStroke();
    void StartTerrainBlockSelection();
    void SelectTerrainBlock(double x0, double y0, double x1, double y1);
    void CopyTerrainBlock();
    void StartTerrainBlockPaste();
    void PasteTerrainBlock(double x, double y);
    void HoverTerrainBlock(double x, double y);
    void ReorientTerrainBlock(MapData::TerrainBlockOrientation orientation);
    void StopTerrainBlockTool(bool clearClipboard = false);
    [[nodiscard]] bool TerrainBlockClipboardCurrent() const;
    void AppendTerrainBlockOverlay(std::vector<War3RenderOverlayLineV2>& lines) const;
    // 高度场导入（WorldTerrainHeightfield.cpp）：对话框换算预览，后台准备，主线程按修订提交并入撤销栈。
    void ImportTerrainHeightfield();
    void StartTerrainHeightfieldCommit(MapData::TerrainHeightfieldIntent intent, bool followDoodads);
    // 摆放清单导入（WorldPlacementImport.cpp）：预览后由工程共用提交，文件、物编类型、摆放各进各自撤销栈。
    void ImportPlacementManifest();
    void StartWaterBrushCommit();
    void PublishTerrainStrokeResult(Result<MapData::TerrainStrokeResult> edited,
        std::shared_ptr<const MapData::TerrainGridSnapshot> beforeTerrain, std::uint64_t beforeRevision,
        bool pathing, bool water, bool resumeBrush);
    // 落笔前可站立、落笔后落在悬崖面等处的地面单位：询问移除、移到最近可站立点或撤销这一笔。
    void ResolveStrandedUnits(std::shared_ptr<const MapData::TerrainGridSnapshot> before, std::uint64_t revision);
    void CancelTerrainStroke();
    // 上一笔还在核对、重画、重新读规则的时候画的：先按当时的设置记下来，笔刷一恢复就一笔笔画上去。
    [[nodiscard]] bool HoldingStroke() const { return !heldStrokes_.empty() && !heldStrokes_.back().finished; }
    // 有一笔正按着、在核对，或者记下来还没画上去：别的操作这时改地形会把它挤掉
    [[nodiscard]] bool TerrainStrokePending() const { return strokeBase_ || waterCommit_ || !heldStrokes_.empty(); }
    void UpdateBrushHold(); // 笔刷还会不会回来、能不能接着画了，变了就调用
    void DrawHeldStrokes();
    void DropHeldStrokes();
    void LoseHeldStrokes(); // 不是作者自己放弃的（离开世界页、整页重读）：丢掉以前说一声还有几笔没画上去
    void TrackHeldStrokes(); // heldStrokes_ 增减以后调用
    void QueueTerrainRender(std::shared_ptr<const MapData::TerrainGridSnapshot> source, bool preview);
    void QueueWaterFrame(std::uint32_t frame);
    void UpdateWaterFrameControl();
    void StartTerrainRender();
    [[nodiscard]] bool PresentTerrainRender(WorldTerrainLoaded& loaded, bool preview, bool waterFrameOnly,
        std::shared_ptr<const MapData::TerrainGridSnapshot> source);
    void ClearSelection();
    void SelectInstance(int request, int modifiers); // 来源请求编号，-1 为未命中
    void SelectBox(const QVector<int>& requests, int modifiers);
    void PresentSelection();
    void SelectGround(double x, double y, int modifiers);
    [[nodiscard]] bool HandleAt(double x, double y) const;
    void StartDrag(double x, double y);
    void DragSelection(double x, double y);
    void StartRotation(double x, double y);
    void RotateSelection(double x, double y);
    void FinishDrag();
    void CancelDrag();
    void DeleteSelection();
    void DeletePlacementSelection();
    void RenumberPlacements(); // 共用编号的摆放换成新编号，换完才能修改
    void DuplicateSelectedAuxiliary();
    // 现在能不能新建区域或镜头；不能时说明原因，写明怎么解决。
    [[nodiscard]] bool CanCreateAuxiliary(MapDataKind kind);
    void CreateAuxiliary(MapDataKind kind);
    void EditSelectedAuxiliary();
    void DeleteSelectedAuxiliary();
    void ShowAuxiliaryDialog(Services::AuxiliaryEditRequest request,
        const QtProject::AuxiliaryEditBinding& binding, const MapDocument& source);
    void SubmitAuxiliary(Services::AuxiliaryEditRequest request,
        const QtProject::AuxiliaryEditBinding& binding, const QString& label);
    void UpdateAuxiliaryActions();
    void ChoosePlacement(const QtApp::ObjectViewEntry& entry);
    // 散布工具（WorldScatterBrush）：目录点击加入调色板；摆放请求更新时同步落点表面。
    void AddScatterType(const QtApp::ObjectViewEntry& entry);
    void SetScatterActive(bool active);
    void SyncScatterScene();
    // “新建区域”工具（WorldRegionTool.cpp）：按住左键拖出一块，松手就新建；落笔在已选区域的手柄上时改这个区域。
    struct RegionStroke { std::array<double, 2> from{}, to{}; bool editing = false; bool dragged = false; };
    void SetRegionToolActive(bool active);
    void UpdateRegionTool(); // 地形显示、清空后调用
    void StartRegionStroke(double x, double y);
    void ExtendRegionStroke(double x, double y);
    void FinishRegionStroke();
    void CancelRegionStroke();
    void HoverRegionTool(std::optional<std::array<double, 2>> point);
    [[nodiscard]] bool OnRegionHandle(double x, double y) const; // 已选区域的角、边、中心
    void AppendRegionToolOverlay(Render::OverlayLines& lines) const;
    void CreateRegion(const std::array<float, 4>& bounds); // 左、下、右、上
    // 地形、散布、新建区域这三个按住左键拖的工具一起收掉。
    void ReleaseBrushTools();
    void ForgetBrush(); // 作者换了工具：重画、重读以后不再自动回到笔刷
    void ResumeWantedTool();
    void LeaveTools(); // 放下手里的工具，回到选择
    // 散布和新建区域自己管视口的笔画：地形规则重读、地形重建时不打断它们。
    [[nodiscard]] bool OwnBrush() const { return CurrentTool() == Tool::Scatter || CurrentTool() == Tool::Region; }
    void ActivatePlacementTool();
    void PlaceAt(double x, double y, bool snap);
    // 实际落点：snap 对齐到 32 的格；有路径贴图的可破坏物总是取游戏允许的最近位置。
    [[nodiscard]] std::array<double, 2> PlacingPoint(double x, double y, bool snap) const;
    void StopPlacing();
    void CopySelection();
    void StartPaste();
    void PasteAt(double x, double y);
    void PreviewAt(double x, double y, double z, bool snap);
    void HidePreview();
    void UpdatePlacementPreview();
    void RefreshPalette();
    void ValidateSelection();
    void UpdateOverlay();
    [[nodiscard]] bool StartLocationsCurrent() const;
    [[nodiscard]] std::optional<MapData::PlacementId> PickStartLocation(double x, double y, bool selectedOnly) const;
    void AppendStartLocationOverlay(std::vector<War3RenderOverlayLineV2>& lines) const;
    void AppendTerrainBoundaryOverlay(std::vector<War3RenderOverlayLineV2>& lines);
    void AppendPlayableOutline(std::vector<War3RenderOverlayLineV2>& lines) const;
    QWidget* BuildPathingRestrictionControls(QWidget* parent);
    void AppendPathingRestrictionOverlay(std::vector<War3RenderOverlayLineV2>& lines);
    void UpdateSelectionText();
    // 选中摆放在 requests_ 中的序号、在当前场景中的实例序号（未显示为空）。
    [[nodiscard]] std::optional<std::uint32_t> SelectedRequest() const;
    [[nodiscard]] std::optional<std::uint32_t> InstanceOfRequest(std::uint32_t request) const;
    [[nodiscard]] const MapData::RegionRecord* SelectedRegion() const;
    [[nodiscard]] const MapData::CameraRecord* SelectedCamera() const;
    // 单击处的区域 / 镜头：编辑时只命中镜头目标与区域边框（内部留给框选）；点选时区域内部也算，锁定的也能选。
    [[nodiscard]] std::optional<Services::WorldObjectId> AuxiliaryAt(double x, double y, bool picking) const;
    // 点到的区域：inside 为 false 时只碰边框；为 true 时先看鼠标在里面的，再看边框外侧附近的。叠在一起时取面积最小的一个。
    [[nodiscard]] std::optional<Services::WorldObjectId> RegionAt(double x, double y, bool inside,
        const std::function<bool(const Services::WorldObjectId&)>& usable) const;
    // 点选模式（WorldMapPick.cpp）：随请求进入 / 退出；有请求时把点到的对象交给请求方，返回 true 表示已处理。
    void SyncMapPick();
    bool OfferMapPick(const std::optional<Services::WorldObjectId>& picked);
    bool OfferMapPickPoint(double x, double y);
    void AppendPluginMarkers(Render::OverlayLines& lines);
    void AppendVisitors(Render::OverlayLines& lines) const;
    // 视口能否命中这个摆放（来源请求编号）：平时要求可见、未锁定；点选时按 MapPickTargetable。
    [[nodiscard]] bool InstanceSelectable(std::uint32_t request) const;
    void RefreshInstancePickPolicy();
    // 点选期间世界页（含浮动出去的面板）里的 Esc：取消点选。装在应用上，返回 true 表示已处理。
    bool FilterMapPickKey(QObject* watched, QEvent* event);
    [[nodiscard]] bool InWorldPage(const QObject* object) const;
    void RestoreMapPickSelection();
    QtProject::EditorProject& project_;
    const War3RenderPluginApiV2* backend_ = nullptr;
    Shell::ModuleHost* host_ = nullptr;
    QPointer<QWidget> page_;
    WorldViewport* viewport_ = nullptr;
    WorldAnimationPlayer* animation_ = nullptr;
    WorldPlacementPreview* placementPreview_ = nullptr;
    QPushButton* animationPlay_ = nullptr;
    QPushButton* animationPause_ = nullptr;
    QPushButton* animationStep_ = nullptr;
    // 顶栏：工具分段（选择 / 摆放 / 地形）与叠加显示开关。
    QPushButton* selectTool_ = nullptr;
    QPushButton* placeToggle_ = nullptr;
    QPushButton* terrainToggle_ = nullptr;
    QPushButton* scatterToggle_ = nullptr;
    QPushButton* regionTool_ = nullptr;
    std::optional<RegionStroke> regionStroke_;
    std::optional<std::array<double, 2>> regionCursor_; // 鼠标下的地面点，画出这一笔会从哪个格点开始
    struct WantedTool { QString map; Tool tool; };
    std::optional<WantedTool> toolWanted_; // 等这张地图的地形显示后切到这个工具：新建区域；存完图重读以前正在用的笔刷
    WorldScatterBrush* scatter_ = nullptr;
    UiKit::SlidingHighlight* toolIndicator_ = nullptr;
    QPushButton* showRegions_ = nullptr;
    QPushButton* showCameras_ = nullptr;
    QComboBox* rotationStep_ = nullptr;
    QPushButton* warvkLightingToggle_ = nullptr;
    QTimeEdit* warvkLightingTime_ = nullptr;
    QPushButton* warvkShadowToggle_ = nullptr;
    QComboBox* warvkShadowResolutionBox_ = nullptr;
    QMainWindow* worldDockHost_ = nullptr;
    std::vector<DefaultDock> defaultDocks_;
    QPushButton* outlinerToggle_ = nullptr;
    QPushButton* inspectorToggle_ = nullptr;
    std::vector<std::pair<QPointer<QDockWidget>, Qt::DockWidgetArea>> pendingPluginDocks_;
    QtPlugins::SlotMenusHandle slotMenus_;
    QDockWidget* toolDock_ = nullptr;
    QDockWidget* assetDock_ = nullptr;
    QDockWidget* inspectorDock_ = nullptr;
    QDockWidget* materialDock_ = nullptr;             // 仅 WarVK 入口显示时
    WorldSurfaceMaterialPanel* materialPanel_ = nullptr;
    QDockWidget* pointLightDock_ = nullptr;           // 仅 WarVK 入口显示时
    WorldPointLightPanel* pointLightPanel_ = nullptr;
    std::optional<WorldPointLightPanel::Placement> pointLightPlacing_; // 等待单击地面的点光放置
    std::optional<MapData::PlacementId> materialFollowed_; // 材质面板上次跟随的摆放
    ObjectResourcePickerFactory resourcePickerFactory_;
    QJsonObject retainedViewState_;
    std::optional<WorldPlacementRotationOrigin> rotationOrigin_;
    std::optional<Services::WorldSelectionVersion> dragSelectionVersion_;
    QString dragMapKey_;
    std::uint64_t dragGeneration_ = 0;
    // 左侧工具面板
    QLabel* toolTitle_ = nullptr;
    QLabel* toolSubtitle_ = nullptr;
    QStackedWidget* toolStack_ = nullptr;
    QLineEdit* outlinerFilter_ = nullptr;
    QTreeView* outliner_ = nullptr;
    WorldOutlinerModel* outlinerModel_ = nullptr;
    QComboBox* outlinerCategory_ = nullptr;
    QLabel* outlinerStatus_ = nullptr;
    bool outlinerDirty_ = true;
    bool buildingPage_ = false; // Widget() 正在建页面，还没交给外壳显示。
    bool outlinerSelectionStale_ = false; // 目录不可见时没能同步选择，再显示时补上
    Services::WorldSelection worldSelection_;
    std::shared_ptr<const MapDocument> selectionDocument_;
    std::optional<Services::MapDataQuerySnapshot> selectionMapData_;
    WorldStartLocationCapture startLocationMarkers_;
    std::optional<Services::MapDataQueryBinding> startLocationBinding_;
    bool startLocationOverlaySubmitted_ = false;
    std::array<Services::ProjectSearchObjectSource, 7> selectionObjectSources_{};
    std::string selectionDocumentId_;
    std::uint64_t selectionSessionIdentity_ = 0;
    std::uint64_t selectionCatalogRevision_ = 1;
    std::uint64_t selectionBoundCatalogRevision_ = 0;
    QString selectionMapKey_;
    WorldAssetBrowser* assetBrowser_ = nullptr;
    QWidget* terrainPalette_ = nullptr;
    QButtonGroup* terrainKinds_ = nullptr;
    QWidget* terrainTextureSection_ = nullptr;
    QWidget* swatchGrid_ = nullptr;
    QButtonGroup* terrainSwatches_ = nullptr;
    QLabel* swatchName_ = nullptr;
    QComboBox* terrainVariation_ = nullptr;
    std::vector<std::string> swatchIds_; // 与按钮 id 同序的地面贴图 rawcode
    const void* swatchSource_ = nullptr; // 生成缩略图所用的材质缓存（换代时重建）
    QWidget* terrainCliffSection_ = nullptr;
    QComboBox* terrainCliffTexture_ = nullptr;
    QButtonGroup* terrainCliffDeltas_ = nullptr;
    QWidget* terrainWaterSection_ = nullptr;
    QDoubleSpinBox* terrainWaterHeight_ = nullptr;
    QWidget* terrainWaterBrushSection_ = nullptr;
    QCheckBox* terrainEnforceWaterLimits_ = nullptr;
    QLabel* terrainWaterBrushStatus_ = nullptr;
    QPushButton* terrainBlockSelect_ = nullptr;
    QPushButton* terrainBlockCopy_ = nullptr;
    QPushButton* terrainBlockPaste_ = nullptr;
    QString heightfieldDirectory_;
    QString placementManifestDirectory_;
    QPushButton* terrainBlockRotateLeft_ = nullptr;
    QPushButton* terrainBlockRotateRight_ = nullptr;
    QPushButton* terrainBlockFlipEastWest_ = nullptr;
    QPushButton* terrainBlockFlipNorthSouth_ = nullptr;
    QLabel* terrainBlockStatus_ = nullptr;
    QWidget* terrainRampSection_ = nullptr;
    QButtonGroup* terrainRampModes_ = nullptr;
    QWidget* terrainBlightSection_ = nullptr;
    QButtonGroup* terrainBlightModes_ = nullptr;
    QWidget* terrainBoundarySection_ = nullptr;
    QButtonGroup* terrainBoundaryModes_ = nullptr;
    QLabel* terrainBoundaryStatus_ = nullptr;
    std::weak_ptr<const MapData::TerrainGridSnapshot> boundaryOverlaySource_;
    std::vector<War3RenderOverlayLineV2> boundaryOverlay_;
    QWidget* terrainPathingSection_ = nullptr;
    QButtonGroup* terrainPathingTypes_ = nullptr;
    QButtonGroup* terrainPathingModes_ = nullptr;
    QLabel* terrainPathingStatus_ = nullptr;
    std::weak_ptr<const MapData::TerrainGridSnapshot> pathingOverlaySource_;
    std::array<std::uint64_t, 3> pathingOverlayIdentity_{};
    std::vector<War3RenderOverlayLineV2> pathingOverlay_;
    QButtonGroup* terrainShapes_ = nullptr;
    QSpinBox* terrainRadius_ = nullptr;
    QSlider* terrainRadiusSlider_ = nullptr;
    QWidget* terrainStrengthSection_ = nullptr;
    QDoubleSpinBox* terrainStrength_ = nullptr;
    QSlider* terrainStrengthSlider_ = nullptr;
    // 右侧属性
    QWidget* inspectorBody_ = nullptr;
    QWidget* selectionCard_ = nullptr;
    QLabel* selectionEmpty_ = nullptr;
    QLabel* selectionIcon_ = nullptr;
    QLabel* selectionTitle_ = nullptr;
    QLabel* selectionMeta_ = nullptr;
    QWidget* placementFields_ = nullptr;
    QDoubleSpinBox* fieldX_ = nullptr;
    QDoubleSpinBox* fieldY_ = nullptr;
    QDoubleSpinBox* fieldFacing_ = nullptr;
    QDoubleSpinBox* fieldScale_ = nullptr;
    QLabel* fieldZ_ = nullptr;
    QWidget* regionFields_ = nullptr;
    std::array<QDoubleSpinBox*, 4> regionBounds_{}; // 左、下、右、上
    QWidget* cameraFields_ = nullptr;
    QDoubleSpinBox* cameraX_ = nullptr;
    QDoubleSpinBox* cameraY_ = nullptr;
    QLabel* cameraDetails_ = nullptr;
    QPushButton* openDefinition_ = nullptr;
    QPushButton* deleteSelected_ = nullptr;
    QPushButton* renumberPlacements_ = nullptr;
    QLabel* selectionNote_ = nullptr;
    QLabel* instanceDiagnosticNote_ = nullptr;
    QLabel* sceneTerrain_ = nullptr;
    QLabel* sceneGround_ = nullptr;
    QLabel* sceneWater_ = nullptr;
    QSpinBox* waterFrame_ = nullptr; // 显式预览帧，不进入地图数据事务或保存成员
    QLabel* sceneCliffs_ = nullptr;
    QLabel* sceneLighting_ = nullptr;
    QLabel* modelStatus_ = nullptr;
    QLabel* sceneNotes_ = nullptr;
    std::vector<Diagnostic> terrainProblems_;
    std::set<QString> loggedProblems_; // 这张图已经写进运行日志的资源问题
    QLabel* groundPoint_ = nullptr;
    // 状态栏
    QLabel* rendererDot_ = nullptr;
    QLabel* rendererStatus_ = nullptr;
    UiKit::ElidedLabel* terrainStatus_ = nullptr;
    QLabel* terrainPathingWarning_ = nullptr;
    UiKit::ElidedLabel* selectionStatus_ = nullptr; // 当前工具的操作提示与最近一次操作结果
    QLabel* hoverStatus_ = nullptr;
    QVariantAnimation* cameraFlight_ = nullptr;
    std::optional<std::array<double, 2>> brushCursor_; // 笔刷落点（格点吸附前的地面坐标）
    Tool shownTool_ = Tool::Select;
    QPointer<QThread> worker_;
    QPointer<QThread> modelWorker_;
    QPointer<QThread> nearbyWorker_;
    struct PluginMarkers {
        QString mapKey;
        std::vector<Plugins::WorldMarker> markers;
        std::shared_ptr<const MapData::TerrainGridSnapshot> ground{}; // lines 是贴着哪份地形展开的
        Render::OverlayLines lines{};
        bool expanded = false;
    };
    std::map<QString, PluginMarkers> pluginMarkers_; // 插件 id
    NearbyModelsShown nearby_; // 视口正显示附近模型时，场景请求序号对应的摆放
    QPointer<QThread> terrainBoundsWorker_;
    std::unique_ptr<QObject> terrainBoundsCommitToken_;
    QWidget* terrainBoundsSection_ = nullptr;
    std::array<QSpinBox*, 4> terrainBoundsFields_{}; // 西、南、东、北；地格半开矩形。
    QPushButton* terrainBoundsRead_ = nullptr;
    QPushButton* terrainBoundsDefault_ = nullptr;
    QPushButton* terrainBoundsApply_ = nullptr;
    bool playableOutlineShown_ = false; // 地面上正画着这四个数围住的框
    QLabel* terrainBoundsStatus_ = nullptr;
    std::shared_ptr<const QtProject::TerrainWaterEditRequest> terrainBoundsReadRequest_;
    std::array<float, 4> terrainBoundsMargins_{};
    std::string terrainBoundsRulesSha_;
    std::uint64_t terrainBoundsSerial_ = 0;
    QPointer<QThread> terrainResizeWorker_;
    std::unique_ptr<QObject> terrainResizeCommitToken_;
    std::array<QSpinBox*, 4> terrainResizeFields_{};
    QCheckBox* terrainResizeFollow_ = nullptr;
    QPushButton* terrainResizeRead_ = nullptr;
    QPushButton* terrainResizePreview_ = nullptr;
    QPushButton* terrainResizeApply_ = nullptr;
    QLabel* terrainResizeStatus_ = nullptr;
    std::shared_ptr<const QtProject::TerrainWaterEditRequest> terrainResizeReadRequest_;
    MapData::TerrainResizeDimensionRules terrainResizeDimensions_;
    std::optional<MapData::TerrainResizeIntent> terrainResizeChecked_;
    MapData::TerrainResizeIntent TerrainResizeWish() const;
    std::string terrainResizeRulesSha_;
    std::uint64_t terrainResizeSerial_ = 0;
    WorldSelectionPresenter* selectionPresenter_ = nullptr;
    WorldBuildingSplatPresenter* buildingSplatPresenter_ = nullptr;
    WorldModelBugPlaceholderPresenter* bugPlaceholderPresenter_ = nullptr;
    WorldPremPresenter* premPresenter_ = nullptr;
    WorldCliffLayerPresenter* cliffLayer_ = nullptr;
    WorldPathingSlabLayer* pathingSlabs_ = nullptr; // 阻断器占地格子（地面贴花层）
    WorldSkyLayer* skyLayer_ = nullptr;
    WorldShoreLayer* shoreLayer_ = nullptr;
    bool cliffsInLayer_ = false; // 当前动画主场景不含悬崖，悬崖由独立层显示
    std::shared_ptr<const WorldPathingHelperCache> pathingHelperCache_;
    ModelVariantFallbacks modelVariants_; // 后台按实际来源判定；主线程增量捕获复用，换图/重读时清空。
    WorldGroundObjects groundObjects_;     // 桥面与抬高飞行单位的树；同样换图/重读时清空
    QThread* groundObjectsWorker_ = nullptr;
    std::uint64_t groundObjectsSerial_ = 0; // 清空后，还在读的旧结果作废
    std::shared_ptr<const WorldPathingHelperPrepared> pathingHelperPresentation_; // accepted来源/占地原因保活，未验项不丢。
    std::vector<std::uint8_t> pathingHelperRequests_; // 与accepted requests平行，服务实际确认的辅助分类。
    std::vector<WorldPlacementPresentationCandidate> stagedPresentations_, clipboardPresentations_;
    std::vector<WorldModelVariant> stagedVariants_; // stagedRequests_ 里还没判定过的模型文件，随增量一起判定
    // 增量里判定过的模型文件：记下来；登记表和待提交的请求也换成实际用的那个，下一次增量才对得上。返回换过的 shown。
    [[nodiscard]] std::shared_ptr<const Services::WorldInstanceRegistry> AdoptModelVariants(
        std::shared_ptr<const Services::WorldInstanceRegistry> shown, const ModelVariantFallbacks& decided);
    QPushButton* showPathingHelpers_ = nullptr;
    std::uint64_t buildingSplatGeneration_ = 0; // 独立fallback registry代次，不能冒称主模型身份。
    std::shared_ptr<const Services::WorldInstanceRegistry> instanceRegistry_, stagedInstanceRegistry_;
    WorldInstanceTiming stagedInstanceTiming_;
    std::uint64_t placementInputStartedNs_ = 0;
    std::uint64_t placementTransactionCompletedNs_ = 0;
    WorldPlacementPending pendingPlacements_;
    std::shared_ptr<const Render::AnimatedModelScene> placementCompletedScene_;
    std::shared_ptr<const Render::AnimationFrame> placementCompletedFrame_;
    std::vector<Render::ModelInstanceRequest> stagedRequests_;
    std::vector<MapData::PlacementId> stagedPlacementIds_;
    std::vector<WorldUnresolvedPlacement> stagedUnresolved_;
    std::uint64_t allowedInstanceEditRevision_ = 0;
    std::shared_ptr<std::uint64_t> instanceRevisionGate_;
    std::shared_ptr<std::uint64_t> loadingRevisionGate_; // modelWorker_ 正在读的动画模型用在哪一次修订上
    std::uint64_t modelGeneration_ = 0; // 模型线程运行期间又换代时，结束后按此补一次加载
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrain_;
    std::optional<float> waterSurfaceOffset_, deepWaterLevel_; // 与 terrain_ 同时发布，单位浮水用
    std::shared_ptr<const MapData::FlyerHeightMap> flyers_;    // 同上，飞行单位用
    std::shared_ptr<const Render::SurfaceMaterialTable> surfaceMaterials_; // 地图 WarVK 材质表；仅 WarVK 入口显示时读取
    std::string skyModelPath_; // 地图 WarVK 设置的天空模型；仅 WarVK 入口显示时读取，空为不显示
    bool warvkLighting_ = false;
    bool groundUnlitForWarVK_ = false;        // 当前显示的地表按 WarVK 光照预览方式构建
    std::optional<float> warvkLightingHours_; // 作者在本地图选的预览时刻
    QString warvkLightingMap_;                // warvkLightingHours_ 所属的地图
    bool warvkSunShadows_ = true;             // 作者设置，探针可在本进程关掉
    std::uint32_t warvkShadowResolution_ = 0; // 0 = 与游戏相同（4096）
    std::uint32_t warvkShadowDebug_ = 0;      // WarVK 阴影调试模式 0..3
    std::vector<std::string> warvkExtraCommands_; // 探针追加的 WarVK 命令
    Render::WarVKLightingInputs warvkLightingInputs_;
    std::unique_ptr<WorldLightingProvider> lightingProvider_;
    bool lightingProviderTried_ = false;
    bool lightingProviderFailed_ = false;       // 载入失败或本进程崩溃过：WarVK 光照按不可用处理
    std::string lightingProviderError_;
    std::optional<WorldLightingResult> lightingApplied_; // 最近交给视口的提供者输出
    std::vector<Diagnostic> lightingDiagnostics_;       // 最近一次 evaluate 报的问题
    bool evaluatingLighting_ = false;
    bool lightingFailureNoticed_ = false;
    std::uint64_t lightingHostRevision_ = 1;            // 昼夜光、地形每变一次加 1
    std::shared_ptr<const WorldDayNightModels> dayNight_; // 最近一次完整读取的 DNC 模型
    std::shared_ptr<const WorldTerrainHeightRules> terrainHeightRules_; // 与最后实际显示地形同时发布的只读owner及来源租约。
    std::shared_ptr<const MapData::TerrainGridSnapshot> rawTerrain_; // 对应编辑会话的不可变原始快照
    std::shared_ptr<const Render::TerrainCliffs> cliffs_; // 当前地形已烘焙的悬崖，随模型场景提交
    // 当前显示的模型场景（GUI 线程原位更新实例后交给视口）及构建它的请求、来源标识。
    std::shared_ptr<Render::WorldModelScene> scene_;
    std::vector<Render::ModelInstanceRequest> requests_;
    std::vector<MapData::PlacementId> placementIds_;
    std::vector<Visitor> visitors_;
    std::vector<WorldUnresolvedPlacement> unresolvedPlacements_; // 与 requests_、placementIds_ 同一次捕获，一起换
    // 超出游戏几何体上限的摆放：随场景警告与请求表重算，模型诊断与警示框共用。
    mutable WorldGeosetLimitMarks geosetLimitMarks_;
    mutable std::weak_ptr<const void> geosetLimitSource_;
    mutable std::size_t geosetLimitRequestCount_ = 0;
    QPointer<WorldModelDiagnosticsDialog> modelDiagnosticsDialog_;
    QPushButton* effectBudgetStatus_ = nullptr;
    // 仅绑定成功接收的场景；typed 摆放映射加载一次，逐实例诊断由 Core 公共查询提供。
    std::shared_ptr<const Render::AnimatedModelScene> instanceDiagnosticScene_;
    std::shared_ptr<const Services::WorldInstanceRegistry> instanceDiagnosticRegistry_;
    std::shared_ptr<Render::AnimationDiagnosticQuery> instanceDiagnosticQuery_;
    std::map<std::pair<MapData::PlacementFile, std::uint32_t>, std::uint32_t> instanceDiagnosticRequests_;
    std::optional<Services::WorldSelectionVersion> instanceDiagnosticVersion_;
    std::optional<Services::WorldSelectionVersion> emptyModelDiagnosticVersion_;
    QString emptyModelDiagnosticMapKey_;
    std::uint64_t emptyModelDiagnosticGeneration_ = 0;
    QString instanceDiagnosticMapKey_;
    std::uint64_t instanceDiagnosticGeneration_ = 0;
    bool placementsDirty_ = false; // 模型读取期间摆放又有变化
    // 选择：摆放、区域、镜头三者至多一个。
    std::optional<MapData::PlacementId> selection_;
    std::vector<MapData::PlacementId> selectedPlacements_;
    std::optional<MapData::RegionId> selectedRegion_;
    std::optional<MapData::CameraId> selectedCamera_;
    std::vector<Services::WorldObjectId> selectionIds_; // 选中服务最近给的全部选中（上报用）
    Shell::SelectionReporter selectionReporter_;
    QString selectionName_; // 选中时解析的显示名；拖动期间不重复读取文档
    QString selectionIconPath_; // 选中摆放的图标路径与类型、所属玩家（选中时解析一次）
    std::optional<ObjectData::ObjectType> selectionType_;
    std::optional<std::int32_t> selectionOwner_;
    QString inspectorKey_; // 属性栏当前显示的对象；换对象时淡入
    // 拖动草稿：按下处地面点与各类对象的待提交值；松开时一次提交。
    std::optional<std::array<double, 2>> dragStart_;
    int regionCorner_ = -1; // -1 平移区域；0..3 拖动西南/东南/东北/西北角
    int regionEdge_ = -1; // 角优先；0..3 单独调整左/下/右/上边，均为 -1 时平移
    std::optional<std::array<float, 3>> dragPosition_;
    std::vector<MapData::PlacementMove> dragGroup_;
    std::optional<float> dragRotation_;
    std::optional<std::array<float, 4>> regionDraft_;
    std::optional<std::array<float, 2>> cameraDraft_;
    // 在地图中选择
    QPointer<QtProject::WorldPickBroker> mapPick_;
    bool mapPickShown_ = false;          // 界面已处于点选模式
    bool mapPickForcedRegions_ = false;  // 为点选临时打开的区域 / 镜头显示，退出时关回
    bool mapPickForcedCameras_ = false;
    std::vector<Services::WorldObjectId> mapPickSavedSelection_; // 进入点选前的选择，退出时恢复
    QObject* mapPickKeys_ = nullptr; // 点选期间装在应用上的 Esc 过滤器
    // 摆放面板
    QWidget* palette_ = nullptr;
    QtApp::ObjectCatalogWidget* catalog_ = nullptr;
    QWidget* ownerField_ = nullptr;
    QComboBox* owner_ = nullptr;
    WorldPlacementLookPanel* look_ = nullptr;
    std::optional<std::pair<ObjectData::ObjectType, std::string>> placing_, previewType_; // previewType_：光标上的预览是哪个类型
    bool pasting_ = false;
    std::vector<MapData::PlacementId> clipboard_;
    std::vector<Render::ModelInstanceRequest> clipboardRequests_; // Copy时只查询这些行，Paste直接平移自有值。
    QString clipboardMapKey_;
    std::uint64_t clipboardRevision_ = 0;
    std::uint64_t clipboardSession_ = 0;
    std::uint64_t clipboardPresentationCatalogRevision_ = 0;
    struct TerrainBlockClipboard {
        MapData::TerrainCellRect cells;
        std::string fingerprint;
        QString mapKey;
        std::uint64_t session = 0, sourceRevision = 0;
        MapData::TerrainHeader header;
    };
    std::optional<TerrainBlockClipboard> terrainBlockClipboard_;
    std::optional<MapData::TerrainCellRect> terrainBlockSelection_;
    std::optional<std::array<std::uint32_t, 2>> terrainBlockDestination_;
    MapData::TerrainBlockOrientation terrainBlockOrientation_;
    bool terrainBlockSelecting_ = false, terrainBlockPasting_ = false;
    std::array<float, 3> clipboardAnchor_{};
    std::optional<std::array<float, 3>> previewHover_;
    std::vector<Render::ModelInstanceRequest> previewRequests_;
    std::size_t previewStart_ = 0;
    QString placingName_;
    std::vector<MapData::RegionRecord> regions_;
    std::vector<MapData::CameraRecord> cameras_;
    std::uint64_t generation_ = 0;
    bool reloadQueued_ = false;
    bool needsRefresh_ = true;
    // 世界页没显示时也在后台准备地形和模型：打开地图（或修改）后的一串通知静下来后读一次，
    // 作者切到世界页时多半已经就绪，不用等到第一次显示才开始读。
    QTimer* backgroundRefresh_ = nullptr;
    bool backgroundLoad_ = false;
    void DeferHiddenRefresh();
    // 仅记录当前整图读取这一代的阶段与原始原因，不把后台提交当成完成帧。
    QString terrainLoadStage_ = QStringLiteral("not-requested");
    std::vector<Diagnostic> terrainLoadDiagnostics_;
    bool terrainLoadFailed_ = false;
    QString modelLoadStage_ = QStringLiteral("not-requested");
    bool staticModelsOnly_ = false;
    std::vector<Diagnostic> modelLoadDiagnostics_;
    std::uint64_t modelLoadGeneration_ = 0;
    bool modelLoadFailed_ = false;
    std::chrono::steady_clock::time_point loadStarted_ = std::chrono::steady_clock::now();  // 本次整图读取开始，写运行日志时间线
    struct TerrainRenderRequest {
        std::shared_ptr<const MapData::TerrainGridSnapshot> source;
        MapData::TerrainBrush brush;
        std::optional<MapData::TerrainWaterBrush> waterBrush;
        std::shared_ptr<const QtProject::TerrainWaterEditCapture> waterCapture;
        std::vector<MapData::TerrainStrokePoint> points;
        std::uint64_t serial = 0;
        bool preview = false;
        std::optional<std::uint32_t> selectedWaterFrame;
    };
    std::optional<TerrainRenderRequest> pendingTerrainRender_;
    std::shared_ptr<const MapData::TerrainGridSnapshot> strokeBase_;
    std::uint64_t strokeRevision_ = 0;
    MapData::TerrainBrush strokeBrush_;
    std::optional<MapData::TerrainWaterBrush> strokeWaterBrush_;
    std::shared_ptr<const QtProject::TerrainWaterEditCapture> strokeWaterCapture_;
    std::shared_ptr<const QtProject::TerrainWaterEditRequest> waterCaptureRequest_;
    std::shared_ptr<const QtProject::TerrainWaterEditCapture> waterCapture_;
    std::uint64_t waterCaptureSerial_ = 0, waterCaptureCount_ = 0;
    bool waterCapturePending_ = false;
    struct WaterBrushCommit {
        std::shared_ptr<const QtProject::TerrainWaterEditCapture> capture;
        std::variant<MapData::TerrainWaterBrush, MapData::TerrainBrush, MapData::TerrainBlockPasteIntent> brush;
        std::vector<MapData::TerrainStrokePoint> points;
        bool resumeBrush = false;
        std::shared_ptr<const MapData::MapDataEditSession> frozen;
        std::size_t frozenBytes = 0;
        std::shared_ptr<const QtProject::TerrainWaterEditRequest> sourceRequest;
    };
    std::shared_ptr<const WaterBrushCommit> waterCommit_;
    std::unique_ptr<QObject> waterCommitToken_;
    bool waterCommitPending_ = false;
    QPointer<QThread> terrainPaletteWorker_; // 资源读取、来源散列和槽候选仅在后台准备。
    std::unique_ptr<QObject> terrainPaletteCommitToken_;
    std::vector<MapData::TerrainStrokePoint> strokePoints_;
    std::uint64_t terrainRenderSerial_ = 0;
    std::uint64_t viewportRevision_ = 0;
    bool waterFrameVisible_ = false;
    bool terrainPathingPending_ = false;
    bool resumeBrushAfterRender_ = false;
    struct HeldStroke { TerrainBrushChoice choice; std::vector<MapData::TerrainStrokePoint> points; bool finished = false; };
    std::deque<HeldStroke> heldStrokes_; // 只有最后一笔可能还没松手
    std::unique_ptr<QObject> heldStrokesToken_; // 有笔划在等，地形操作就还没提交完：保存、关闭、换图、恢复点都等它们
    QTimer heldStrokesTimer_; // 接着画记下来的笔划
    int undoStep_ = 0; // 上次刷新时撤销栈走到第几步：变小就是作者撤销了
    bool askingStrandedUnits_ = false; // 从问出来到照回答改完（单位无法落脚）：记下来的笔划先停着，也不因为这次改动丢掉
    bool pushingTerrainStrokeUndo_ = false; // 本笔首个 QUndoStack::indexChanged 不得清除等待最终地形的恢复意图。
    // 镜头只在同一张地图上恢复：启动时来自上次会话，重新读取（如保存后）时来自读取前的视角。
    [[nodiscard]] QString MapKey() const;
    std::shared_ptr<WorldTerrainCache> terrainCache_; // 完整读取建立，地形编辑重建复用；只在 worker_ 中使用
    std::optional<WorldEnvironmentInputs> environmentInputs_; // 当前显示环境对应的地图设置输入
    WorldShadowRelationMemo shadowRelationMemo_; // UI同步关系事实，按会话/修订/来源代际失效；不借给worker。
    QJsonObject pendingCamera_;
    QString pendingCameraMap_;
    QString shownMap_; // 视口当前显示的地图
    SceneSource sceneSource_;
    std::uint64_t announcedRevision_ = 0; // 上次地图内容通知（或整体重读）时的地图编辑修订
    std::uint64_t handledRevision_ = 0;   // 已经按它更新过显示的地图编辑修订
};

} // namespace War3Map::Modules
