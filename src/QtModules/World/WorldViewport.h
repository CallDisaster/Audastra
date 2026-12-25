#pragma once

#include "War3MapCore/RenderPluginV2.h"
#include "War3MapCore/RenderPluginTerrainBlight.h"
#include "War3MapCore/RenderPluginPointLights.h"
#include "War3MapCore/RenderPluginSkyLight.h"
#include "War3MapCore/RenderPluginTerrainLight.h"
#include "War3MapCore/RenderPluginTerrainWater.h"
#include "War3MapCore/Render/ViewRay.h"
#include "War3MapCore/Render/FrameCapture.h"
#include "War3MapCore/Render/SceneEnvironment.h"
#include "War3MapCore/Render/TerrainGroundMesh.h"
#include "War3MapCore/Render/TerrainWaterAnimation.h"
#include "War3MapCore/Render/ModelPicking.h"
#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Render/AnimationRenderer.h"
#include "War3MapCore/Render/RenderDeferredCapturePlugin.h"
#include "War3MapCore/Render/ModelSceneLayerRenderer.h"
#include "War3MapCore/RenderPluginFrameMetrics.h"
#include "War3MapCore/RenderPluginViewportLighting.h"
#include "War3MapCore/RenderPluginSunShadows.h"
#include "War3MapCore/Services/WorldModelBugPlaceholderService.h"
#include "RenderPluginFailure.h"
#include "WorldRenderAdapter.h"

#include <QByteArray>
#include <QJsonObject>
#include <QLibrary>
#include <QPointF>
#include <QRectF>
#include <QVector>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

#include <array>
#include <functional>
#include <map>
#include <deque>
#include <optional>
#include <shared_mutex>
#include <vector>

namespace War3Map::Modules {

// QWidget 只拥有 HWND 和输入；V2 插件独占 GPU 对象及渲染线程。
class WorldViewport final : public QWidget {
    Q_OBJECT
public:
    // 可注入同 ABI 的后端供隔离测试；函数表必须比视口长寿，不由视口卸载。
    explicit WorldViewport(QWidget* parent = nullptr, const War3RenderPluginApiV2* backend = nullptr);
    ~WorldViewport() override;
    bool SetMesh(std::vector<War3RenderVertexV2> vertices, std::vector<std::uint32_t> indices,
        std::uint64_t documentRevision);
    void ClearMesh(std::uint64_t documentRevision);
    bool SetPickingTerrain(std::shared_ptr<const MapData::TerrainGridSnapshot> terrain,
        std::uint32_t stride, std::uint64_t documentRevision);
    bool SetGroundMesh(std::shared_ptr<const Render::TerrainGroundMesh> ground);
    [[nodiscard]] const Status& LastGroundFailure() const noexcept { return groundFailure_; }
    // 笔刷预览/提交只替换地形与拾取快照；镜头、模型、环境及叠加线保持原位。
    bool ReplaceTerrainPresentation(std::vector<War3RenderVertexV2> vertices, std::vector<std::uint32_t> indices,
        std::shared_ptr<const MapData::TerrainGridSnapshot> terrain, std::uint32_t stride,
        std::shared_ptr<const Render::TerrainGroundMesh> ground, std::uint64_t documentRevision,
        std::span<const Render::BakedModelMesh> cliffs = {}, bool layeredCliffs = false);
    [[nodiscard]] bool HasGroundMesh() const noexcept { return ground_ != nullptr; }
    // 当前地表顶点色已乘光照（没有地表时按已打光处理）。
    [[nodiscard]] bool GroundMeshLit() const noexcept { return !ground_ || ground_->lit; }
    [[nodiscard]] bool HasGroundSupport() const noexcept;
    [[nodiscard]] bool HasTerrainMips() const noexcept;
    // 可在renderer建立前只读查询编译能力；不访问GPU，不因缺少可选尾部改变旧路径。
    [[nodiscard]] bool HasTerrainBlightSupport();
    [[nodiscard]] bool HasTerrainGridSupport();
    [[nodiscard]] bool HasTerrainGridSupport() const;
    // 模型场景与地形并存、独立提交；插件不支持或拒绝时保留旧 CPU 场景和选择。空指针清除模型。
    bool SetModelScene(std::shared_ptr<const Render::WorldModelScene> models);
    [[nodiscard]] bool HasModelSupport() const noexcept;
    [[nodiscard]] Status CheckCliffSamplerSupport(std::span<const Render::BakedModelMesh> baked, bool layered) const;
    [[nodiscard]] bool HasModelScene() const noexcept { return models_ != nullptr; }
    [[nodiscard]] bool HasModelInstances() const noexcept { return models_ && !models_->instances.empty(); }
    [[nodiscard]] bool HasAnimationSupport() const noexcept;
    [[nodiscard]] bool HasParticleSupport() const noexcept;
    // 视口首次显示前插件尚未载入，能力查询一律为否；需要在显示前决定场景内容的调用方先显式载入。
    bool LoadRenderPlugin() { return LoadPluginApi(); }
    [[nodiscard]] bool HasModelLayerSupport() const noexcept;
    [[nodiscard]] Status SetModelLayer(std::uint64_t id, std::shared_ptr<const Render::AnimatedModelScene> scene,
        std::shared_ptr<const Render::AnimationFrame> frame, std::uint32_t role = WAR3_RENDER_MODEL_LAYER_MODEL);
    [[nodiscard]] Status UpdateModelLayer(std::uint64_t id, std::shared_ptr<const Render::AnimationFrame> frame);
    [[nodiscard]] Status RemoveModelLayer(std::uint64_t id);
    // PREM 清理失败时共用 renderer 销毁路径；保留 CPU/地图，拒绝继续显示无法撤销的旧子层。
    [[nodiscard]] Status RemovePremModelLayer(std::uint64_t id);
    using AcceptedAnimationObserver = std::function<void(std::shared_ptr<const Render::AnimatedModelScene>,
        std::shared_ptr<const Render::AnimationFrame>)>;
    void SetAcceptedAnimationObserver(AcceptedAnimationObserver observer) { acceptedAnimationObserver_ = std::move(observer); }
    // CPU占位准备可读取同源Draw/Upload完成但Present被遮挡的帧；不授予可见/点选资格。
    [[nodiscard]] Result<std::shared_ptr<const Services::WorldModelBugPlaceholderFrameSnapshot>> ReadCompletedBugPlaceholderSnapshot(
        const std::shared_ptr<const Render::AnimatedModelScene>& expected) const;
    void SetBugPlaceholderPicking(std::uint64_t layer,
        std::shared_ptr<const Services::WorldModelBugPlaceholderPlan> plan,
        std::shared_ptr<const Render::AnimatedModelScene> scene, std::shared_ptr<const Render::AnimationFrame> frame,
        std::vector<MapData::PlacementId> owners, std::function<bool()> live, Services::WorldModelBugFlagsReader flags);
    void ClearBugPlaceholderPicking();
    [[nodiscard]] bool HasBugPlaceholderPicking(const std::shared_ptr<const Services::WorldModelBugPlaceholderPlan>& plan) const;
    bool SetAnimationScene(std::shared_ptr<const Render::AnimatedModelScene> scene,
        std::shared_ptr<const Render::AnimationFrame> frame, std::shared_ptr<Render::WorldModelScene> picking);
    // 后台线程为待接收帧预先算好的界面数据，只依赖“场景 + 帧”，与界面线程原地计算的结果相同。
    // 场景已不是当前动画场景时界面线程忽略它并照常重算。
    struct AnimationFramePreparation {
        std::shared_ptr<const Render::AnimatedModelScene> scene;
        Render::WorldModelScene picking; // 只填可见实例与请求映射，不复制模型/包围盒
        std::optional<Result<Services::WorldModelBugPlaceholderFrameSnapshot>> bugSnapshot;
        std::uint64_t renderTicket = 0, renderEpoch = 0; // 插件预备票据及其渲染器代次；0 = 未预备
        // 该帧实际驻留字节（遍历全部姿势链），在后台算好；frame 标明属于哪一帧，界面线程核对后直接用。
        const Render::AnimationFrame* retainedFrame = nullptr;
        std::uint64_t retainedBytes = 0;
        std::uint64_t pickingNs = 0, bugSnapshotNs = 0, retainedBytesNs = 0; // 三项各自耗时（测量用）
        std::uint8_t check = 0; // 等价核对：0 = 本帧未核对，1 = 与整份扫描一致，2 = 不一致（已改用整份结果）
    };
    // 后台接收准备的等价核对：每 interval 帧同时整份扫描重建一次点选列表与占位快照并逐项比对（0 = 不核对，默认 64）；
    // 测试设为 1。计数为进程累计。
    static void SetAcceptPreparationCheckInterval(std::uint32_t interval) noexcept;
    struct AcceptPreparationCheckCounts { std::uint64_t checks = 0, mismatches = 0; };
    [[nodiscard]] static AcceptPreparationCheckCounts AcceptPreparationChecks() noexcept;
    // 后台线程借用当前渲染器预备插件更新；销毁渲染器前独占锁清空，epoch 区分前后两个渲染器。
    struct RenderPrepareLease {
        std::shared_mutex mutex;
        War3RendererHandle handle = nullptr;
        Render::War3PrepareEditorUpdateV1 prepare = nullptr;
        Render::War3PrepareEditorUpdateChangesV1 prepareChanges = nullptr; // 可空：旧插件没有带清单的预备
        std::uint64_t epoch = 0;
    };
    [[nodiscard]] std::shared_ptr<RenderPrepareLease> AnimationPrepareLease() const noexcept { return prepareLease_; }
    [[nodiscard]] std::size_t AnimationPickHistoryFrames() const noexcept { return animationPickHistory_.size(); } // 测量用
    // 测量用：点选历史按整帧计费的字节（全部 / 不是当前帧的那几帧）与占位快照历史字节。
    struct AnimationHistoryMemory { std::uint64_t pickBytes = 0, extraFrames = 0, extraBytes = 0, bugBytes = 0; };
    [[nodiscard]] AnimationHistoryMemory AnimationHistoryMemoryUse() const noexcept {
        AnimationHistoryMemory m;
        for (const auto& owned : animationPickHistory_) {
            m.pickBytes += owned.ownedBytes;
            if (owned.frame != animationFrame_) { ++m.extraFrames; m.extraBytes += owned.ownedBytes; }
        }
        for (const auto& owned : bugPreparationHistory_) m.bugBytes += owned.ownedBytes;
        return m;
    }
    // 当前动画目标可在后台预备时返回提交方式与渲染器代次；否则为空，界面线程照常完整提交。
    [[nodiscard]] std::optional<std::pair<Render::AnimationPreparedMode, std::uint64_t>> AnimationPrepareMode() const;
    static void PrepareAnimationFrame(const std::shared_ptr<const Render::AnimatedModelScene>& scene,
        const Render::AnimationFrame& frame, AnimationFramePreparation& output);
    bool UpdateAnimationFrame(std::shared_ptr<const Render::AnimationFrame> frame,
        const std::shared_ptr<Render::WorldModelScene>& picking, AnimationFramePreparation* prepared = nullptr);
    [[nodiscard]] bool HasInstanceRosterSupport() const noexcept;
    [[nodiscard]] Result<std::uint64_t> QueueAnimationRoster(std::shared_ptr<const Render::AnimatedModelScene> scene,
        std::shared_ptr<const Render::AnimationFrame> frame, std::shared_ptr<Render::WorldModelScene> picking,
        bool assetsChanged, std::function<bool(std::uint32_t)> visible);
    [[nodiscard]] Result<War3RenderInstanceRosterResultV2> PollAnimationRoster(std::uint64_t ticket);
    [[nodiscard]] Result<War3RenderInstanceRosterResultV2> CancelPendingAnimationRoster(std::uint64_t ticket);
    [[nodiscard]] const Status& LastAnimationFailure() const noexcept { return animationFailure_; }
    [[nodiscard]] bool HasAnimationScene() const noexcept { return animationScene_ != nullptr; }
    [[nodiscard]] const std::shared_ptr<const Render::AnimatedModelScene>& CurrentAnimationScene() const noexcept { return animationScene_; }
    [[nodiscard]] std::shared_ptr<const Render::AnimationFrame> AnimationTarget() const noexcept { return animationFrame_; }
    struct FrameMetricsPage {
        War3RenderFrameMetricsPageV2 page{};
        std::vector<War3RenderFrameMetricsV2> records;
    };
    // 只读分页，不触发绘制或像素读回；旧插件缺少可选尾部时明确拒绝。
    [[nodiscard]] Result<FrameMetricsPage> ReadFrameMetrics(std::uint64_t afterFrame) const;
    [[nodiscard]] std::uint64_t MeasurementRendererEpoch() const noexcept { return measurementRendererEpoch_; }
    struct AnimationReceiveTiming {
        std::uint64_t sceneVersion = 0, contentVersion = 0;
        std::uint64_t pickingNs = 0, visibilityNs = 0, submitNs = 0, installNs = 0, observerNs = 0;
        bool preparedPicking = false, preparedUpload = false; // 是否直接用上了后台预备的点选列表 / 插件副本
    };
    [[nodiscard]] std::optional<AnimationReceiveTiming> ReceiveTiming(std::uint64_t scene, std::uint64_t content) const;
    void SetMeasurementEnabled(bool enabled) noexcept { measurementEnabled_ = enabled; }
    [[nodiscard]] std::uint64_t MeasurementPresentationRevision() const noexcept { return editorPresentationRevision_; }
    [[nodiscard]] std::uint64_t MeasurementModelEpoch() const noexcept {
        return editorPresentationTarget_ ? editorPresentationTarget_->modelEpoch : 0;
    }
    [[nodiscard]] bool MeasurementRequestVisible(std::uint32_t request) const {
        return !instanceVisible_ || instanceVisible_(request);
    }
    [[nodiscard]] QSize MeasurementPhysicalSize() const { return PhysicalSize(); }
    // 与渲染器 Resize 使用同一 DPR/取整规则；后台首帧和播放器队列共享此快照。
    [[nodiscard]] Render::AnimationView AnimationViewSnapshot() const;
    // 保留最后接收的几何/姿势，仅使失效来源的旧画面只读；新场景成功接收后才恢复。
    void InvalidateAnimationPicking();
    [[nodiscard]] bool ModelPresentationCurrent() const noexcept { return !animationScene_ || animationPickingCurrent_; }

    // 场景环境（模型光照、雾、静态阴影）；渲染器重建时自动重交。插件不支持时返回 false。
    bool SetEnvironment(std::shared_ptr<const Render::SceneEnvironment> environment);
    [[nodiscard]] bool HasEnvironmentSupport() const noexcept;
    // 视口光照（world.lighting 提供者的输出）：用 values 的光向、直射光与环境光替换场景环境里的光照（雾与静态阴影不变），
    // 空 = 恢复场景环境。地表与模型共用；渲染器重建时随环境自动重交。没有场景环境或插件不支持时返回 false。
    bool SetLightingOverride(std::optional<War3RenderEnvironmentV2> values);
    // 光照钩子：每次提交镜头之前（投影、镜头、阴影之前）和视口改尺寸之后调一次，世界页在这里按将要提交的镜头重算
    // world.lighting（太阳阴影的地面高度、最小近裁剪面跟镜头走），再用下面这些 setter 交回来。钩子里再触发的提交不会重入钩子。
    using LightingHook = std::function<void()>;
    void SetLightingHook(LightingHook hook) { lightingHook_ = std::move(hook); }
    // 交给 world.lighting 的投影：竖直视场、宽高比（0 = 按视口宽高比）和视口像素大小，与 DesiredProjection 一致。
    struct LightingProjection {
        float verticalFovRadians = 0;
        float aspect = 0;
        std::uint32_t width = 0, height = 0;
    };
    [[nodiscard]] LightingProjection CurrentLightingProjection() const;
    // 当前后端声明的视口能力（WAR3_RENDER_VIEWPORT_CAP_*），交给 world.lighting 的 backendCaps。
    [[nodiscard]] std::uint32_t BackendViewportCapabilities() const { return ViewportLightingCapabilities(); }
    // 提供者要求的最小近裁剪面（0 = 不要求）：没按游戏投影时，大于 0 就改用透视投影（竖直 45°、按画布宽高比、
    // 近裁剪面取它、远 1e6）；按游戏投影时仍用游戏的近裁剪面。
    void SetMinNearClip(float nearClip);
    [[nodiscard]] float MinNearClip() const noexcept { return minNearClip_; }
    // 选取用的地形快照（光照提供者的 raycastTerrain 也用它）；没有为空。
    [[nodiscard]] const MapData::TerrainGridSnapshot* PickingTerrain() const noexcept { return terrain_.get(); }
    [[nodiscard]] bool HasLightingOverride() const noexcept { return lightingOverride_.has_value(); }
    // 太阳阴影（RenderPluginSunShadows.h）：空或 enabled=0 = 关。地面高度（groundHint）由光照提供者按将要提交的镜头算好放在
    // settings 里，视口原样提交；值没变不重交，渲染器重建时自动重交。插件不支持时返回 false（关总是成功）。
    bool SetSunShadows(std::optional<War3RenderSunShadowsV2> settings);
    [[nodiscard]] bool HasSunShadowSupport() const;
    // 插件最后接受的设置（含地面高度），空 = 插件里是关的；序号为本渲染器上被接受的次数，与状态的 settingsRevision 对应。
    [[nodiscard]] const std::optional<War3RenderSunShadowsV2>& AppliedSunShadows() const noexcept { return appliedSunShadows_; }
    [[nodiscard]] std::uint64_t SunShadowsRevision() const noexcept { return sunShadowsRevision_; }
    // 插件最近发布的一帧阴影事实；不支持或读取失败为空。
    [[nodiscard]] std::optional<War3RenderSunShadowStatusV2> SunShadowStatus() const;
    // 格式 2 地表单独的光（RenderPluginTerrainLight.h）：空 = 地表用 setEnvironment 的那一组（与模型相同）。值没变不重发，
    // 渲染器重建时自动重交。插件不支持时返回 false（清空总是成功）。
    bool SetTerrainLight(std::optional<War3RenderTerrainLightV2> light);
    [[nodiscard]] bool HasTerrainLightSupport() const;
    // 插件最后接受的地表光，空 = 插件里没设。
    [[nodiscard]] const std::optional<War3RenderTerrainLightV2>& AppliedTerrainLight() const noexcept { return appliedTerrainLight_; }
    // 天空层自己的光（RenderPluginSkyLight.h）：空 = 与模型同一组。有光照覆盖（WarVK 光照）时天空也用覆盖的光，这里的值
    // 等覆盖撤掉再生效。值没变不重发，渲染器重建时自动重交；插件不支持时返回 false（清空总是成功）。
    bool SetSkyLight(std::optional<War3RenderSkyLightV2> light);
    [[nodiscard]] bool HasSkyLightSupport() const;
    // 插件最后接受的天空光，空 = 插件里没设。
    [[nodiscard]] const std::optional<War3RenderSkyLightV2>& AppliedSkyLight() const noexcept { return appliedSkyLight_; }
    // 动态水面（RenderPluginTerrainWater.h）：空 = 水面用地表帧里的静态图集。同一份不重发，渲染器重建时自动重交；帧按
    // Water.slk 的 texRate 随补画推进。插件不支持时返回 false，水面照旧静止（清空总是成功）。
    // 须在地表网格之后设置：地表颜色已烘焙光照时水面的光同样烘焙进颜色，否则由插件按地表光打。
    bool SetTerrainWater(std::shared_ptr<const Render::TerrainWaterAnimation> water);
    [[nodiscard]] bool HasTerrainWaterSupport() const;
    // 水面在动（渲染器还没建好时按设了就算）。
    [[nodiscard]] bool AnimatesTerrainWater() const noexcept { return terrainWater_ && (!renderer_ || appliedTerrainWater_); }
    // WarVK 点光（RenderPluginPointLights.h）：空 = 没有点光。值没变不重发，渲染器重建时自动重交。
    // 插件不支持时返回 false（清空总是成功）。
    bool SetPointLights(std::optional<War3RenderPointLightsV2> lights);
    [[nodiscard]] bool HasPointLightSupport() const;
    // 插件最后接受的灯表，空 = 插件里没有；序号为本渲染器上被接受的次数，与状态的 settingsRevision 对应。
    [[nodiscard]] const std::optional<War3RenderPointLightsV2>& AppliedPointLights() const noexcept { return appliedPointLights_; }
    [[nodiscard]] std::uint64_t PointLightsRevision() const noexcept { return pointLightsRevision_; }
    // 插件最近发布的一帧点光事实；不支持或读取失败为空。
    [[nodiscard]] std::optional<War3RenderPointLightStatusV2> PointLightStatus() const;
    // 插件能按场景环境给不含烘焙光照的地表打光（grid 格式 2）。不含光照的地表只在支持时按格式 2 提交。
    [[nodiscard]] bool HasTerrainGridUnlitSupport() const;
    // 调用方原位改动了模型场景的实例变换/颜色后调用：插件支持时只重交实例，否则重交整个场景。
    bool UpdateModelInstances();
    // 编辑叠加线（选择框、区域、镜头）；渲染器重建时自动重交。插件不支持时返回 false。
    bool SetOverlayLines(std::vector<War3RenderOverlayLineV2> lines);
    [[nodiscard]] bool HasOverlaySupport() const noexcept;
    [[nodiscard]] std::size_t OverlayLineCount() const noexcept { return overlay_.size(); } // 当前请求的叠加线段数
    // 当前选中的来源请求（instanceRequests 里的值）：左键在其上按下并拖动即移动，而不是旋转镜头。
    // 按请求记，不按点选表下标记：动画某几帧没有可见几何、暂时不在点选表里时选中照旧保留，
    // 重新出现后 SelectedInstance 自动回到它在新表里的位置。
    void SetSelectedRequest(std::optional<std::uint32_t> request);
    [[nodiscard]] std::optional<std::uint32_t> SelectedRequest() const noexcept { return selectedRequest_; }
    // 选中请求在当前点选表里的下标（不在表里为空）；直接按下标设置时同时记下它的请求。
    void SetSelectedInstance(std::optional<std::uint32_t> instance);
    [[nodiscard]] std::optional<std::uint32_t> SelectedInstance() const noexcept { return selectedInstance_; }
    // 没有选中对象时（如“在地图中选择”不改选择）同一处再次单击的轮换起点（来源请求）；不在当前命中里时从最前面开始。
    void SetClickCycleAnchor(std::optional<std::uint32_t> request) noexcept { clickCycleAnchor_ = request; }
    [[nodiscard]] bool Moving() const noexcept { return moving_ && moved_; }
    // 地面拖动手柄（区域、镜头目标等）：按下处地面点满足该判断时左键拖动改为移动，而不是旋转镜头。
    void SetHandleTest(std::function<bool(double x, double y)> test) { handleTest_ = std::move(test); }
    // 参数是 instanceRequests 中的来源请求编号，不是渲染器实例下标；隐藏/锁定由宿主共同选择服务判断。
    void SetInstanceSelectable(std::function<bool(std::uint32_t request)> predicate) {
        instanceSelectable_ = std::move(predicate); ++pickPolicyRevision_;
        // 可选策略不改变已绘制姿势或 GPU 显隐；保留实际完成画面的拥有者，查询时
        // 仍重新冻结当前策略。清空历史会让播放中的单击等待下一帧而发生饥饿。
        for (auto& owned : animationPickHistory_) owned.policyRevision = pickPolicyRevision_;
        bugPreparationHistory_.clear(); bugPreparationFailure_ = {};
        RetainBugPreparationFrame(); // 可选性变化不等新动画帧；独立观察立即重建。
        if (animationPickHistory_.empty()) RetainAnimationPickFrame();
    }
    // 独立呈现掩码，参数为来源请求编号；烘焙网格/无placement保持可见。
    // 设置只记录回调；Refresh成功仅表示CPU已接收，同次GPU身份仍以截图回执为准。
    void SetInstanceVisible(std::function<bool(std::uint32_t request)> predicate);
    [[nodiscard]] bool RefreshEditorVisibility();
    [[nodiscard]] bool HasEditorVisibilitySupport() const noexcept;
    // 摆放模式：左键单击地面发出 PlaceRequested，不做实例点选；Esc 退出并发出 PlacingCancelled。
    void SetPlacing(bool placing);
    [[nodiscard]] bool Placing() const noexcept { return placing_; }
    void SetBrushMode(bool enabled);
    [[nodiscard]] bool BrushMode() const noexcept { return brushMode_; }
    // 笔刷暂时放下、马上会回来（上一笔还在核对和重画）：这段时间左键照样落笔，TerrainStroke* 照常发出，由调用方记下来等能画了再画。
    // 等到了（先 SetBrushMode(true)，再放开），还按着的一笔接着画；不等了就取消它。
    void SetBrushHeld(bool held);
    [[nodiscard]] bool BrushHeld() const noexcept { return brushHeld_; }
    // 笔刷改为落在调用方给的表面上（模型表面、地形或两者）；空函数时照旧只落在地形上。
    // 射线来自完成帧的视线；返回落点世界坐标，未命中返回空。笔画信号照常是 TerrainStroke*。
    using SurfacePicker = std::function<std::optional<std::array<double, 3>>(const Render::TerrainRay& ray, double maxDistance)>;
    void SetSurfacePicker(SurfacePicker picker);
    // 笔划是在地上拖出一块范围，不是涂刷：拖开系统规定的距离才开始给出移动，按一下就松手没有移动；
    // 拖出视口或地形以后，按最靠近的地形边缘给点；中途按下别的鼠标键取消这一笔。
    void SetAreaStroke(bool area);
    [[nodiscard]] bool StrokeActive() const noexcept { return strokeActive_; }
    void SetTerrainBlockSelection(bool enabled);
    [[nodiscard]] bool TerrainBlockSelection() const noexcept { return terrainBlockSelection_; }
    void ResetCamera();
    // “按游戏投影”（设置 world/gameProjection）：竖直视场 0.4902613 × 70°、宽高比固定 16:9；近/远裁剪面取联动游戏
    // 回传的镜头（未联动为游戏默认 100 / 5000），远裁剪面不小于镜头距离的两倍。插件不支持时保持旧投影。
    // 开着时 Home 镜头用游戏默认距离 1650。
    void SetGameProjection(bool enabled);
    [[nodiscard]] bool GameProjection() const noexcept { return gameProjection_; }
    // 联动游戏回传镜头的 {近, 远} 裁剪面；空 = 没有联动，用游戏默认值。非有限或不满足 0 < 近 < 远 ≤ 1e7 时按空处理。
    void SetGameClipPlanes(std::optional<std::array<double, 2>> nearFar);
    // 当前渲染器实际接受的投影；从未设置、渲染器重建或插件不支持时为 DEFAULT。
    [[nodiscard]] const War3RenderCameraProjectionV2& AppliedProjection() const noexcept { return appliedProjection_; }
    // Camera() 是当前请求状态；完成帧实际使用的相机只以 CaptureCompletedFrame 回执为准。
    [[nodiscard]] War3RenderCameraV2 Camera() const noexcept { return camera_; }
    [[nodiscard]] Result<War3RenderCameraV2> ReadCamera(std::uint64_t expectedRevision) const;
    // 最近完成帧的水平视角、宽高比与近远裁剪距离（眼睛按当前请求相机计；拖动途中可能差一帧）。
    [[nodiscard]] Result<Render::ViewLens> CompletedViewLens() const;
    // 当前完成帧四角在相机目标高度平面的投影；射线不相交时不画范围框。
    [[nodiscard]] std::vector<std::array<double, 2>> MinimapCameraOutline() const;
    [[nodiscard]] Status CheckCameraChange(const War3RenderCameraV2& camera, std::uint64_t expectedRevision) const;
    // 供服务层使用的修订绑定相机命令；成功仅表示已提交给渲染器，仍须等待完成帧。
    [[nodiscard]] Status SetCamera(const War3RenderCameraV2& camera, std::uint64_t expectedRevision);
    // 显式读回真实完成帧。单次调用沿用插件的 10 秒等待上限，绝不拼接旧版截图与后查视图。
    // deferPixels：插件支持时只等这一帧画完并核对全部身份回执，不等 GPU 拷完像素；返回的 rgba 尚未写入
    // （deferredPixelsTicket 非零），随后用 CollectDeferredCapturePixels 取回。不支持时照常同步读回。
    [[nodiscard]] Result<Render::CapturedFrameRgba> CaptureCompletedFrame(std::uint64_t expectedRevision,
        std::size_t maxBytes = Render::kDefaultFrameCaptureBytes, bool deferPixels = false) const;
    // 取回推迟截图的像素：true 已写入 rgba（票据清零）；false 尚未拷完，稍后再取；失败表示像素已失效
    // （被新的推迟截图取代、读回失败或超时、渲染器已重建），该截图应作废。
    [[nodiscard]] Result<bool> CollectDeferredCapturePixels(Render::CapturedFrameRgba& frame) const;
    [[nodiscard]] QJsonObject SaveCamera() const;
    bool RestoreCamera(const QJsonObject& state);
    [[nodiscard]] QString StatusText() const { return status_; }
    // 仅读取现有后端和已观测状态；不查询/启动插件、不请求绘制，也不签收完成帧。
    [[nodiscard]] QJsonObject BackendDiagnosticSnapshot() const;
    // 状态点用：渲染器已创建且未失败 / 已失败（其余为启动中或未就绪）。
    [[nodiscard]] bool RendererReady() const noexcept { return renderer_ != nullptr && !failed_; }
    // 运行时重启渲染器（命令 world.renderer.restart）：销毁渲染器，换一个新的原生窗口（同一个窗口句柄不先后挂两种
    // 图形接口），再按当前设置重新选后端和显卡建渲染器；场景、镜头、选中照旧重交。测试注入的后端不换，
    // 只走同样的销毁、换窗口、重建。正在析构时返回 false。
    bool RestartRenderer();
    // 进程里所有世界视口（世界页、单位预览、资源预览）一起重启，返回重启了几个。
    static int RestartAll();
    // 有没有已经建好渲染器的世界视口。
    [[nodiscard]] static bool AnyRendererActive();
    [[nodiscard]] bool RendererFailed() const noexcept { return failed_; }
    [[nodiscard]] std::size_t VertexCount() const noexcept { return vertices_.size(); }
    [[nodiscard]] std::size_t TriangleCount() const noexcept { return indices_.size() / 3; }
    [[nodiscard]] bool FrameTimerActive() const noexcept { return frameTimer_.isActive(); }
    [[nodiscard]] std::uint64_t DocumentRevision() const noexcept { return revision_; }
    [[nodiscard]] QString HoverText() const { return hoverText_; }
    [[nodiscard]] QString SelectionText() const { return selectionText_; }
    [[nodiscard]] const std::optional<Render::TerrainPickHit>& HoverCoordinate() const noexcept { return hoverCoordinate_; }
    [[nodiscard]] const std::optional<Render::TerrainPickHit>& SelectedCoordinate() const noexcept { return selectedCoordinate_; }
    // 诊断/Agent 查询：当前完成帧下可选实例中心的逻辑像素位置，按实例序返回至多 limit 项。
    [[nodiscard]] std::vector<std::pair<std::uint32_t, QPointF>> ProjectedSelectableInstances(std::size_t limit) const;
    // 诊断/Agent 查询：可选实例的世界位置（摆放中心）；不可选或越界返回空。
    [[nodiscard]] std::optional<std::array<float, 3>> SelectableInstancePosition(std::uint32_t instance) const;
    // 名册大小：有动画场景时是全部来源请求（不随逐帧可见性变），否则是静态场景的实例数。镜头和显隐不变时保持稳定。
    [[nodiscard]] std::size_t ModelInstanceCount() const noexcept {
        return animationScene_ ? animationScene_->specs.size() : models_ ? models_->instances.size() : 0;
    }
    // 当前帧点选表大小：没有可见几何、视野外、采样失败的姿势不在表里，动画图上逐帧变化（测点选表进出用）。
    [[nodiscard]] std::size_t PickTableCount() const noexcept { return models_ ? models_->instances.size() : 0; }

signals:
    void RendererCreated();
    // 渲染器刚销毁（插件 destroyRenderer 已返回）；析构途中不发。重启探针据此在销毁后立刻采样。
    void RendererDestroyed();
    // 选的是 Vulkan，但本视口改用了 D3D11（插件加载失败、出第一帧前失败、本进程里 Vulkan 已经出过问题）。
    void BackendFellBack(const QString& reason);
    void MinimapCameraChanged();
    void PluginFailed(const War3Map::Modules::RenderPluginFailure& failure);
    void MeasurementFrameAccepted(); // 只在显式测量期间发送；观察者只留紧凑身份，不触发编辑。
    void AnimationTransformsChanged(); // UI 变换编辑转交同一动画服务，不退回静态槽。
    void AnimationCameraChanged(); // 世界空间粒子按新相机重放，仍由同一服务提交整帧。
    void StatusChanged(const QString& text);
    void CoordinatesChanged(const QString& hover, const QString& selection);
    // 左键单击：命中实例的来源请求编号（instanceRequests 里的值，不是点选表下标），未命中为 -1。
    // 同一位置重复单击在重叠实例间轮换；三角形和碰撞命中在前，看不见的实例（边界级）最后。
    void RequestClicked(int request, int modifiers);
    // 独立原创方块命中直接交真实摆放身份，绝不伪造主场景renderedInstance。
    void BugPlaceholderClicked(const War3Map::MapData::PlacementId& owner, int modifiers);
    // 框选：摆放中心投影落在框内的可选来源请求编号。按名册判定，不依赖当前帧的点选表；
    // 按下后场景重建（名册换了）则取消，不发信号。
    void RequestsBoxSelected(const QVector<int>& requests, int modifiers);
    // 两个端点均来自同一实际完成帧的地面拾取，不依赖实例中心或模型目录。
    void TerrainBlockSelected(double x0, double y0, double x1, double y1);
    void TerrainBlockSelectionCancelled();
    // 未点中实例时单击处的地面点（供区域、镜头点选）。
    void GroundClicked(double x, double y, int modifiers);
    void PlaceRequested(double x, double y, bool snap);
    void PlacementHovered(double x, double y, double z, bool snap);
    void PlacementHoverLost();
    void PlacingCancelled();
    void TerrainStrokeStarted(double x, double y);
    void TerrainStrokeMoved(double x, double y);
    void TerrainStrokeFinished();
    void TerrainStrokeCancelled();
    void TerrainBrushExitRequested();
    // 表面笔刷（SetSurfacePicker）的悬停落点。
    void SurfaceHovered(double x, double y, double z);
    void SurfaceHoverLost();
    // 拖动选中对象：开始时给出按下处地面点，之后给出光标下地面点（调用方按差值移动）；结束或取消各发一次。
    void MoveStarted(double x, double y);
    void MoveDragged(double x, double y);
    void MoveFinished();
    void MoveCancelled();
    void RotateStarted(double x, double y);
    void RotateDragged(double x, double y);
    void RotateFinished();
    void RotateCancelled();
    void DeleteRequested();
    void CopyRequested();
    void PasteRequested();
    void DuplicateRequested();
    void SelectAllRequested();
    void NudgeRequested(double dx, double dy);
    void FocusSelectionRequested();
    // 仅转交有界资源身份与真实完成帧地形落点；宿主复核地图身份并执行已有摆放事务。
    void AssetDropped(const QByteArray& asset, double x, double y, bool snap);

protected:
    bool event(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    QPaintEngine* paintEngine() const override;

private:
    bool measurementEnabled_ = false;
    std::uint64_t measurementRendererEpoch_ = 1;
    std::deque<AnimationReceiveTiming> animationReceiveTimings_;
    void EnsureRenderer();
    bool LoadPluginApi();
    void ReportPluginFailure(const char* operation, std::int32_t result,
        const War3RenderStatusV2* observed = nullptr, std::optional<std::int32_t> statusCall = std::nullopt) const;
    void DestroyRenderer();
    void Tick();
    // 动画帧到达或镜头变化后的 250 ms 内按显示器刷新率补画，上一帧没画完不重复请求；之后回到 33 ms 刷新。
    void MarkRenderActivity();
    [[nodiscard]] int ActiveFrameInterval() const; // 活跃时补画的间隔（毫秒），跟显示器刷新率走
    bool SubmitMesh();
    bool SubmitModels();
    bool SubmitAnimation();
    bool SubmitAnimation(std::shared_ptr<const Render::AnimatedModelScene> scene,
        std::shared_ptr<const Render::AnimationFrame> frame, std::unique_ptr<Render::AnimationRenderer>& bridge);
    bool SubmitModels(const Render::WorldModelScene* models);
    struct EditorVisibilityBuffers {
        std::vector<std::uint8_t> instances, particleDraws;
        [[nodiscard]] Render::EditorVisibilityMasks Describe(std::uint64_t revision) const noexcept {
            return {instances, particleDraws, revision};
        }
    };
    struct AnimationVisibilityCache {
        std::uint64_t sceneVersion = 0, documentRevision = 0;
        std::vector<std::uint32_t> poseRendered, poseRequests, renderedRequests;
        std::vector<std::uint8_t> editorRequests, requestVisibility, instances;
        bool valid = false;
    };
    mutable AnimationVisibilityCache animationVisibilityCache_;
    [[nodiscard]] bool BuildEditorVisibility(const Render::WorldModelScene* models,
        const Render::AnimationFrame* frame, EditorVisibilityBuffers& output) const;
    [[nodiscard]] bool ReadEditorPresentationTarget(War3RenderEditorPresentationTargetV2& output) const;
    bool SubmitStaticVisibility(const Render::WorldModelScene* models, const War3RenderModelSceneV2& scene);
    bool UpdateStaticVisibility(bool transforms);
    bool SubmitEnvironment();
    [[nodiscard]] War3RenderCameraProjectionV2 DesiredProjection() const;
    [[nodiscard]] bool HasViewportProjection() const;
    [[nodiscard]] std::uint32_t ViewportLightingCapabilities() const;
    [[nodiscard]] std::uint32_t GridFormatFor(const Render::TerrainGroundMesh& ground) const;
    void SubmitProjection();
    void SubmitCamera();
    bool SubmitSunShadows(); // 插件里的设置就是要的（或都关着）时为 true；被拒绝或不支持时为 false
    bool SubmitTerrainLight(); // 同上
    bool SubmitSkyLight(); // 同上
    bool SubmitTerrainWater(); // 同上
    bool AdvanceTerrainWater(); // 到了下一帧并已交给插件（插件随即重画）时为 true
    bool SubmitPointLights(); // 同上
    void ResizeRenderer();
    void SetStatus(QString text);
    [[nodiscard]] QSize PhysicalSize() const;
    [[nodiscard]] bool CanRender() const;
    [[nodiscard]] bool HasViewInfo() const;
    [[nodiscard]] Result<Render::ViewProjectionFrame> ReadPickingFrame() const;
    // cameraOnly：只核对镜头与画布未变（地面拾取用 CPU 地形，不依赖模型姿势）。
    [[nodiscard]] Result<Render::TerrainPickResult> PickAt(QPointF point, const Render::ViewProjectionFrame& frame,
        const MapData::TerrainGridSnapshot* fixedTerrain = nullptr, bool cameraOnly = false) const;
    [[nodiscard]] std::optional<std::array<double, 3>> PickSurfaceAt(QPointF point, const Render::ViewProjectionFrame& frame) const;
    void ScheduleHover();
    void UpdateHover();
    void ClearCoordinates(QString reason, bool clearSelection = false, bool preservePlacementPreview = false);
    void SetCoordinateTexts(QString hover, QString selection);
    void FinishClick(QPointF point, Qt::KeyboardModifiers modifiers);
    void FinishPlacement(QPointF point, bool snap, std::uint64_t serial, std::uint64_t cameraSerial, unsigned attempt);
    void FinishSelectionBox(QPointF point);
    void FinishTerrainBlockSelection(QPointF point);
    bool DeferSelection(QPointF point, Qt::KeyboardModifiers modifiers, bool box);
    // 选取在等完成帧：还能重试就排下一次；重试到上限则放弃，在选取提示里写明原因并记运行日志。处理了返回 true。
    bool DeferOrGiveUpSelection(QPointF point, Qt::KeyboardModifiers modifiers, bool box,
        const std::vector<Diagnostic>& diagnostics);
    // 这次单击或框选没有选中：选取提示写明原因，清掉“等待……”悬停提示。
    void ReportSelectionDropped(bool box, const QString& reason);
    bool SubmitOverlay();
    void UpdateSelectionOutline(QPointF point);
    void ClearSelectionOutline();
    void PublishPrepareLease();
    void RetainAnimationPickFrame(AnimationFramePreparation* prepared = nullptr);
    // 退回比最近一次成功呈现的完成帧更旧的点选历史（已不在屏幕上，点选也选不到）。
    void PruneAnimationPickHistory();
    void RetireOldestAnimationPick();
    void RetainBugPreparationFrame(AnimationFramePreparation* prepared = nullptr);
    friend class WorldViewportPickHistoryTestAccess;
    struct ModelPickPolicy {
        std::uint64_t generation = 0, sceneVersion = 0;
        std::vector<std::uint8_t> visible, selectable;
        bool operator==(const ModelPickPolicy&) const noexcept = default;
    };
    struct CompletedModelPickFrame {
        Render::ViewProjectionFrame view;
        War3RenderFrameMetricsV2 metric{};
        Render::ModelPickVisibilitySnapshot visibility;
        std::shared_ptr<const Render::AnimationFrame> frame;
        std::shared_ptr<const Render::WorldModelScene> picking;
        std::shared_ptr<const Services::WorldModelBugPlaceholderFrameSnapshot> preparation;
    };
    struct AnimationCompletionIdentity {
        War3RenderEditorPresentationTargetV2 presentation{};
        std::uint64_t presentationRevision = 0, rendererEpoch = 0, policyRevision = 0;
        std::uint64_t sceneVersion = 0, contentVersion = 0, documentRevision = 0;
        std::size_t instanceCount = 0;
        std::uint32_t particleVertexCount = 0, particleDrawCount = 0;
    };
    struct RetainedAnimationPickFrame : AnimationCompletionIdentity {
        // 与播放器、渲染桥共享同一不可变帧，不另行复制。
        std::shared_ptr<const Render::AnimationFrame> frame;
        std::size_t ownedBytes = 0;
    };
    struct RetainedBugPreparationFrame : AnimationCompletionIdentity {
        std::shared_ptr<const Services::WorldModelBugPlaceholderFrameSnapshot> snapshot;
        std::size_t ownedBytes = 0;
    };
    [[nodiscard]] Result<ModelPickPolicy> ReadModelPickPolicy() const;
    [[nodiscard]] Result<CompletedModelPickFrame> ReadCompletedModelPickFrame(bool forGeometryPick = true,
        bool requireSuccessfulPresent = true) const;
    [[nodiscard]] Result<CompletedModelPickFrame> ReadCompletedAnimationSource(bool preparation,
        bool requireSuccessfulPresent, bool freezeGeometryPolicy = false) const;
    // 完成指标环最后四帧（旧→新），点选与点选历史裁剪共用；插件失败已上报。
    struct RecentFrameMetrics {
        std::array<War3RenderFrameMetricsV2, 4> records{};
        std::uint32_t count = 0;
        std::uint64_t latestFrame = 0;
    };
    enum class RecentMetricsRead { Ok, IndexFailed, PageFailed };
    [[nodiscard]] bool HasPickFrameMetrics() const;
    [[nodiscard]] RecentMetricsRead ReadRecentFrameMetrics(RecentFrameMetrics& out, bool reportFailures = true) const;
    // 完成帧对不上保留姿势时的逐项说明（写运行日志用）。
    [[nodiscard]] std::string ExplainPickSourceMiss(const RecentFrameMetrics& recent,
        const Render::ViewProjectionFrame& currentView, bool preparation, bool requireSuccessfulPresent) const;
    struct PickedRequest {
        std::uint32_t request = 0; // 来源请求编号
        double distance = 0;
        std::uint32_t grade = 0; // 8 三角形，4 碰撞，2 边界（看不见的实例）
    };
    [[nodiscard]] Result<std::vector<PickedRequest>> PickInstancesAt(QPointF point,
        const Render::ViewProjectionFrame& frame) const;
    struct BugPlaceholderPick {
        MapData::PlacementId owner;
        double distance = 0;
    };
    [[nodiscard]] Result<std::optional<BugPlaceholderPick>> PickBugPlaceholderAt(QPointF point,
        const Render::ViewProjectionFrame& view) const;
    struct BugPlaceholderBinding {
        std::uint64_t layer = 0, rendererEpoch = 0;
        std::shared_ptr<const Services::WorldModelBugPlaceholderPlan> plan;
        std::shared_ptr<const Render::AnimatedModelScene> scene;
        std::shared_ptr<const Render::AnimationFrame> frame;
        std::vector<MapData::PlacementId> owners;
        std::function<bool()> live;
        Services::WorldModelBugFlagsReader flags;
    };
    std::shared_ptr<const BugPlaceholderBinding> bugPlaceholderPicking_;
    [[nodiscard]] bool IsInstanceSelectable(std::uint32_t instance) const;
    [[nodiscard]] bool IsRequestSelectable(std::uint32_t request) const;
    [[nodiscard]] std::optional<std::uint32_t> InstanceOfRequest(std::uint32_t request) const;
    [[nodiscard]] std::optional<std::array<double, 3>> ProjectInstanceCenter(std::uint32_t instance,
        const Render::ViewProjectionFrame& frame) const;
    // 按摆放矩阵（行式 3×4，平移在 3/7/11）投影摆放中心；镜头背后、近平面以内、远平面以外和裁剪框外的点返回空。
    [[nodiscard]] std::optional<std::array<double, 3>> ProjectPlacementCenter(const float* transform,
        const Render::ViewProjectionFrame& frame) const;
    // 框选名册的身份：动画场景按场景对象、代数和版本；静态场景按场景对象。按下与松开不同则取消框选。
    struct RosterIdentity {
        const void* source = nullptr;
        std::uint64_t generation = 0, sceneVersion = 0;
        bool operator==(const RosterIdentity&) const noexcept = default;
    };
    [[nodiscard]] RosterIdentity CurrentRosterIdentity() const noexcept;
    // 名册里摆放中心落在框内的可选请求；动画场景与当前帧不一致时返回失败，不退回逐帧点选表。
    [[nodiscard]] Result<std::vector<std::uint32_t>> BoxSelectedRequests(const QRectF& rectangle,
        const Render::ViewProjectionFrame& frame) const;
    void BeginMove(QPointF point, const Render::ViewProjectionFrame& frame, bool rotate);
    void CancelMove();
    void DropModelMove(); // 画面换了一套模型
    void CancelTerrainStroke();
    [[nodiscard]] bool Brushing() const noexcept { return brushMode_ || brushHeld_; }
    void BeginStroke(QPointF position); // 在 position 落笔；画面刚换、还取不到落点时，鼠标再动或松开时重试
    void ExtendStroke(QPointF position); // 笔划里鼠标到了 position：换成落点发出 TerrainStrokeMoved
    [[nodiscard]] std::optional<std::array<double, 2>> AreaStrokePoint(QPointF position, const Render::ViewProjectionFrame& frame) const;
    [[nodiscard]] bool NearPress(QPointF position) const; // 离按下的地方不到系统规定的拖动距离

    QLibrary library_;
    QString backendLoadError_; // 渲染后端没载入的原因（LoadRenderBackendLibrary）
    const War3RenderPluginApiV2* api_ = nullptr;
    War3RendererHandle renderer_ = nullptr;
    bool injected_ = false;
    QString adapterNotice_; // 所选显卡不可用、已退回系统默认时附在状态行后的说明
    // 当前加载的渲染后端；Vulkan 加载或初始化失败后本视口改用 D3D11，原因附在状态行后。
    Modules::RenderBackend renderBackend_ = Modules::RenderBackend::D3D11;
    bool backendFallback_ = false;
    QString backendNotice_;
    bool modulesPinned_ = false; // 当前后端 DLL 已在出帧后钉住
    [[nodiscard]] bool LoadBackendPlugin(Modules::RenderBackend backend);
    // Vulkan 渲染器在出第一帧前失败：销毁它，换 D3D11 插件重建。
    void FallBackToD3D11(const QString& reason);
    [[nodiscard]] QString BackendName() const;
    [[nodiscard]] QString PluginLoadFailure() const;
    bool initializing_ = false;
    bool failed_ = false;
    bool destroying_ = false;
    std::optional<int> attachResult_, statusCallResult_;
    std::optional<War3RenderStatusV2> observedStatus_;
    void CheckClientSize();
    int clientMismatchFrames_ = 0;
    bool clientMismatchReported_ = false;
    std::uint64_t observedStatusRendererEpoch_ = 0;
    bool pickingSuspended_ = false;
    QTimer frameTimer_;
    QTimer hoverTimer_;
    QElapsedTimer renderActivity_, statusRefresh_, pacedRequestClock_;
    std::uint64_t pacedFrameCount_ = 0;
    bool pacedRequestPending_ = false;
    std::vector<War3RenderVertexV2> vertices_;
    std::vector<std::uint32_t> indices_;
    std::uint64_t revision_ = 0;
    War3RenderCameraV2 camera_{sizeof(War3RenderCameraV2), 0, 0, 0, 2048, -0.7853982f, 0.7853982f};
    War3RenderCameraV2 homeCamera_ = camera_;
    bool gameProjection_ = false;
    std::optional<std::array<double, 2>> gameClipPlanes_;
    War3RenderCameraProjectionV2 appliedProjection_{sizeof(War3RenderCameraProjectionV2), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
    QPointF mousePosition_;
    QPointF pressPosition_, hoverPosition_, sampledPosition_;
    Qt::MouseButton dragButton_ = Qt::NoButton;
    bool dragging_ = false;
    bool pointerInside_ = false;
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrain_;
    std::shared_ptr<const MapData::TerrainGridSnapshot> strokeTerrain_; // 一笔始终按按下时地形求交
    std::shared_ptr<const Render::TerrainGroundMesh> ground_;
    std::shared_ptr<const Render::WorldModelScene> models_;
    std::shared_ptr<const Render::AnimatedModelScene> animationScene_;
    std::shared_ptr<const Render::AnimationFrame> animationFrame_;
    std::deque<RetainedAnimationPickFrame> animationPickHistory_;
    std::uint64_t animationPickHistoryBudget_ = 512ull * 1024 * 1024; // 整帧共享历史的驻留上限。
    std::deque<RetainedBugPreparationFrame> bugPreparationHistory_;
    Status bugPreparationFailure_;
    std::uint64_t pickPolicyRevision_ = 1;
    Status animationFailure_;
    Status groundFailure_;
    bool animationPickingCurrent_ = true;
    std::unique_ptr<Render::AnimationRenderer> animationRenderer_;
    std::shared_ptr<RenderPrepareLease> prepareLease_ = std::make_shared<RenderPrepareLease>();
    Render::War3SubmitPreparedEditorVisibilityV1 preparedSubmit_ = nullptr;
    // 截图推迟取像素的两个扩展导出（都在才启用；测试注入的后端没有）。
    Render::War3SetCapturePixelsDeferredV1 setCaptureDeferred_ = nullptr;
    Render::War3CollectDeferredCapturePixelsV1 collectDeferredCapture_ = nullptr;
    std::uint64_t prepareEpoch_ = 0;
    struct PendingInstanceRoster {
        std::uint64_t ticket = 0;
        std::shared_ptr<const Render::AnimatedModelScene> scene;
        std::shared_ptr<const Render::AnimationFrame> frame;
        std::shared_ptr<Render::WorldModelScene> picking;
    };
    std::optional<PendingInstanceRoster> pendingInstanceRoster_;
    Render::WorldModelScene animationPickingScratch_; // 只保留轻量实例，不复制静态模型/包围盒。
    War3RendererHandle modelLayerBridgeHandle_ = nullptr;
    struct ModelLayerBinding {
        std::unique_ptr<Render::ModelSceneLayerRenderer> renderer;
        std::shared_ptr<const Render::AnimatedModelScene> scene;
        Render::AnimationSession source; // 成功提交时冻结；与视口地形呈现序号是不同空间。
    };
    std::map<std::uint64_t, ModelLayerBinding> modelLayerBridges_;
    AcceptedAnimationObserver acceptedAnimationObserver_;
    void NotifyAcceptedAnimationFrame();
    std::shared_ptr<const Render::SceneEnvironment> environment_;
    std::optional<War3RenderEnvironmentV2> lightingOverride_;
    LightingHook lightingHook_;
    bool runningLightingHook_ = false;
    float minNearClip_ = 0;
    void RunLightingHook();
    std::optional<War3RenderSunShadowsV2> sunShadows_;        // 宿主要的阴影设置（地面高度由视口补）
    std::optional<War3RenderSunShadowsV2> appliedSunShadows_; // 插件最后接受的（含地面高度）
    std::uint64_t sunShadowsRevision_ = 0;                    // 本渲染器上被接受的 setSunShadows 次数
    std::optional<War3RenderTerrainLightV2> terrainLight_;        // 宿主要的地表光
    std::optional<War3RenderTerrainLightV2> appliedTerrainLight_; // 插件最后接受的
    std::optional<War3RenderSkyLightV2> skyLight_;        // 天空模型自己的光
    std::optional<War3RenderSkyLightV2> appliedSkyLight_; // 插件最后接受的
    std::shared_ptr<const Render::TerrainWaterAnimation> terrainWater_;        // 宿主要的水面动画
    std::shared_ptr<const Render::TerrainWaterAnimation> appliedTerrainWater_; // 插件最后接受的
    bool terrainWaterLit_ = false;          // 插件里的水面由插件打光
    std::uint32_t terrainWaterFrame_ = 0;   // 插件里的当前帧
    QElapsedTimer terrainWaterClock_;
    std::optional<War3RenderPointLightsV2> pointLights_;        // 宿主要的点光灯表
    std::optional<War3RenderPointLightsV2> appliedPointLights_; // 插件最后接受的
    std::uint64_t pointLightsRevision_ = 0;                     // 本渲染器上被接受的 setPointLights 次数
    std::vector<War3RenderOverlayLineV2> overlay_;
    std::vector<War3RenderOverlayLineV2> selectionOutline_;
    std::optional<std::uint32_t> selectedInstance_; // selectedRequest_ 在当前点选表里的下标
    std::optional<std::uint32_t> selectedRequest_;
    std::optional<std::uint32_t> clickCycleAnchor_; // 来源请求
    bool moving_ = false, moved_ = false; // 按在选中对象上 / 已开始拖动
    bool movingHandle_ = false; // moving_ 的是区域、镜头这些画在地上的，不是模型
    bool rotating_ = false; // 旋转由编辑命令驱动；Ctrl保留给减选。
    bool selectionBox_ = false;
    Qt::KeyboardModifiers selectionModifiers_ = Qt::NoModifier;
    Qt::KeyboardModifiers hoverModifiers_ = Qt::NoModifier;
    bool placing_ = false;
    bool terrainBlockSelection_ = false;
    bool placementHoverActive_ = false;
    bool brushMode_ = false;
    bool brushHeld_ = false;
    bool strokeWanted_ = false; // 按下时画面还没好，落点还没取到
    SurfacePicker surfacePicker_;
    bool strokeActive_ = false;
    bool areaStroke_ = false;
    bool strokeDragged_ = false;
    double strokeHeight_ = 0; // 落笔处的地面高度，拖出地形以后按这个高度算
    QPointF strokeLastPickPixel_;
    std::array<double, 2> pressGround_{};
    std::function<bool(double, double)> handleTest_;
    std::function<bool(std::uint32_t)> instanceSelectable_;
    std::function<bool(std::uint32_t)> instanceVisible_;
    std::optional<War3RenderEditorPresentationTargetV2> editorPresentationTarget_;
    std::uint64_t editorPresentationRevision_ = 0;
    bool editorVisibilityDirty_ = false;
    bool staticShadowCastWarned_ = false; // 静态模型场景：本渲染器已经提示过“不投影位被去掉”，销毁渲染器时清零
    std::optional<Render::ViewFrameIdentity> dropView_;
    std::uint64_t dropRevision_ = 0;
    QPointF lastClickPoint_{-1e9, -1e9};
    bool lastClickWasBugPlaceholder_ = false; // 上一次单击选中的是坏模型占位（原地再点时轮到普通命中）
    std::uint32_t terrainStride_ = 0;
    std::optional<Render::TerrainPickHit> hoverCoordinate_, selectedCoordinate_;
    std::optional<Render::ViewFrameIdentity> hoverView_, pressView_;
    std::optional<ModelPickPolicy> pressModelPolicy_; // 仅 CPU 编辑器标志快照；不是完成帧回执。
    std::uint64_t pressRevision_ = 0;
    RosterIdentity pressRoster_; // 按下时的框选名册
    std::uint64_t selectionGestureSerial_ = 0;
    // 每次提交镜头加一。摆放只要求按下后镜头未变：预览模型与动作每帧推进场景编号，不能因此丢弃单击。
    std::uint64_t cameraSerial_ = 0, pressCameraSerial_ = 0;
    unsigned selectionRetries_ = 0; // 一个待完成手势，禁止不断排队或无限等待GPU。
    static constexpr unsigned kSelectionRetryLimit = 90; // 约 1.4 秒（每次 16 ms）
    mutable std::string lastPickSourceFailure_; // 最后一次完成帧核对没对上的原因，放弃时写进运行日志
    QString status_;
    QString hoverText_, selectionText_;
};

} // namespace War3Map::Modules
