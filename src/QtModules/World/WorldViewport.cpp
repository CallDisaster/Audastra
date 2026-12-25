#include "WorldViewport.h"
#include "WorldDiagnosticJson.h"
#include "WorldFrameRelease.h"
#include "WorldRenderAdapter.h"
#include "War3MapCore/Render/RenderAdapterPlugin.h"
#include "War3MapCore/Render/ModelShadowCast.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginReliability.h"
#include "WorldSelectionPresentation.h"
#include "WorldViewportInternals.h"
#include "War3MapCore/Feedback/RunLog.h"

#include <QCoreApplication>
#include <QApplication>
#include <QDir>
#include <QHideEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QWindow>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QWheelEvent>

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>
#include <string_view>
#include <type_traits>

namespace War3Map::Modules {
namespace {
// 编辑器默认镜头：俯角 56°（攻击角 304°），yaw −90° 表示镜头在目标南侧、朝北看。距离 2789 沿用早先把游戏
// FIELD_OF_VIEW 70° 当作竖直视场、按后端 45° 换算的值（1650 × tan35° / tan22.5°）。按 W1 验收，游戏竖直视场其实是
// 0.4902613 × 70° ≈ 34.3°（Render/GameProjection.h），同样地面视野只要约 1230，所以默认视图比游戏宽；
// 打开“按游戏投影”时改用游戏的投影与开局距离 1650。
constexpr War3RenderCameraV2 kGameCamera{sizeof(War3RenderCameraV2), 0, 0, 0, 2789.0f, -1.5707963f, 0.9773844f};

bool ValidApi(const War3RenderPluginApiV2* api) {
    // getViewInfo 是可选尾部。旧 V2 前缀仍能显示地形，只禁用缺乏回执的坐标选取。
    return api && api->structSize >= offsetof(War3RenderPluginApiV2, getViewInfo) && api->apiVersion == WAR3_RENDER_PLUGIN_API_V2 &&
        api->createRenderer && api->destroyRenderer && api->attachNativeWindow && api->resize &&
        api->submitMesh && api->setCamera && api->requestFrame && api->getStatus && api->captureRgba;
}
bool Finite(const War3RenderVertexV2& vertex) {
    return std::isfinite(vertex.x) && std::isfinite(vertex.y) && std::isfinite(vertex.z) &&
        std::abs(vertex.x) <= kMaximumCoordinate && std::abs(vertex.y) <= kMaximumCoordinate && std::abs(vertex.z) <= kMaximumCoordinate &&
        std::isfinite(vertex.red) && std::isfinite(vertex.green) && std::isfinite(vertex.blue) &&
        vertex.red >= 0 && vertex.red <= 1 && vertex.green >= 0 && vertex.green <= 1 && vertex.blue >= 0 && vertex.blue <= 1;
}
bool ValidMesh(const std::vector<War3RenderVertexV2>& vertices, const std::vector<std::uint32_t>& indices) {
    return vertices.size() <= 262144 && indices.size() <= 1572864 && vertices.empty() == indices.empty() &&
        indices.size() % 3 == 0 && std::all_of(vertices.begin(), vertices.end(), Finite) &&
        std::none_of(indices.begin(), indices.end(), [&](std::uint32_t index) { return index >= vertices.size(); });
}
bool MatchesTerrain(const MapData::TerrainGridSnapshot& terrain, std::uint32_t stride,
    const std::vector<War3RenderVertexV2>& vertices, const std::vector<std::uint32_t>& indices) {
    if (stride == 0 || terrain.header.width < 2 || terrain.header.height < 2) return false;
    if (stride != 1) return true; // 降采样只读预览，不能执行精确拾取或笔刷。
    if (terrain.vertices.size() != vertices.size() || terrain.tiles.size() != indices.size() / 6) return false;
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto& p = terrain.vertices[i].position;
        if (p[0] != vertices[i].x || p[1] != vertices[i].y || p[2] != vertices[i].z) return false;
    }
    for (std::size_t i = 0; i < terrain.tiles.size(); ++i) {
        const auto& t = terrain.tiles[i].vertices;
        const std::array<std::uint32_t, 6> expected{t[0], t[1], t[2], t[1], t[3], t[2]};
        if (!std::equal(expected.begin(), expected.end(), indices.begin() + static_cast<std::ptrdiff_t>(i * 6))) return false;
    }
    return true;
}
} // namespace

namespace {
// 进程里活着的世界视口，运行时重启渲染时一起重启。只在界面线程里增删。
QList<WorldViewport*>& LiveViewports() {
    static QList<WorldViewport*> viewports;
    return viewports;
}
} // namespace

WorldViewport::WorldViewport(QWidget* parent, const War3RenderPluginApiV2* backend)
    : QWidget(parent), api_(backend), injected_(backend != nullptr) {
    LiveViewports().append(this);
    qRegisterMetaType<RenderPluginFailure>();
    setObjectName(QStringLiteral("worldViewport"));
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_PaintOnScreen);
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAcceptDrops(true);
    setMinimumSize(160, 120);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    frameTimer_.setInterval(33);
    frameTimer_.setTimerType(Qt::PreciseTimer);
    connect(&frameTimer_, &QTimer::timeout, this, &WorldViewport::Tick);
    hoverTimer_.setInterval(50);
    connect(&hoverTimer_, &QTimer::timeout, this, &WorldViewport::UpdateHover);
    SetStatus(tr("渲染器尚未启动"));
    ClearCoordinates(tr("尚未载入可选取的地形"), true);
}

WorldViewport::~WorldViewport() {
    LiveViewports().removeAll(this);
    destroying_ = true;
    DestroyRenderer(); // 必须先回收插件线程，QWidget 基类随后才销毁 HWND。
    if (!injected_) {
        api_ = nullptr;
        library_.unload();
    }
}

QPaintEngine* WorldViewport::paintEngine() const { return nullptr; }

QSize WorldViewport::PhysicalSize() const {
    const qreal scale = devicePixelRatioF();
    return {std::max(1, qRound(width() * scale)), std::max(1, qRound(height() * scale))};
}

bool WorldViewport::CanRender() const {
    return isVisible() && !window()->isMinimized() && width() > 0 && height() > 0;
}

void WorldViewport::SetStatus(QString text) {
    if (text == status_) return;
    status_ = std::move(text);
    emit StatusChanged(status_);
}

QJsonObject WorldViewport::BackendDiagnosticSnapshot() const {
    const bool valid = ValidApi(api_);
    const auto number = [](std::uint64_t value) { return QString::number(value); };
    QJsonObject result{{"schema_version", 1}, {"injected", injected_}, {"library_loaded", library_.isLoaded()},
        {"api_present", api_ != nullptr}, {"api_valid", valid},
        {"renderer_ready", RendererReady()}, {"renderer_failed", failed_}, {"renderer_initializing", initializing_},
        {"frame_timer_active", frameTimer_.isActive()},
        {"renderer_epoch", number(measurementRendererEpoch_)}, {"viewport_document_revision", number(revision_)},
        {"has_animation_scene", HasAnimationScene()}, {"model_presentation_current", ModelPresentationCurrent()},
        {"gpu_timing_observed", false}, {"diagnostic_only", true}};
    WorldDiagnosticJson::Text(result, "library_path", library_.fileName());
    WorldDiagnosticJson::Text(result, "backend", injected_ ? QStringLiteral("injected") : Modules::RenderBackendKey(renderBackend_));
    WorldDiagnosticJson::Text(result, "backend_notice", backendNotice_);
    WorldDiagnosticJson::Text(result, "status_text", status_);
    // 插件实际用的显卡（帧指标的设备名，只查元数据）；渲染器未就绪或插件没有该尾部时不写。
    if (renderer_ && !failed_ && api_ && api_->structSize >= offsetof(War3RenderPluginApiV2, getFrameMetrics) + sizeof(api_->getFrameMetrics)
        && api_->getFrameMetrics) {
        War3RenderFrameMetricsPageV2 page{};
        page.structSize = sizeof(page);
        if (api_->getFrameMetrics(renderer_, 0, nullptr, 0, &page) == 0) {
            const auto end = std::find(std::begin(page.adapterName), std::end(page.adapterName), '\0');
            WorldDiagnosticJson::Text(result, "adapter", QString::fromUtf8(page.adapterName, end - std::begin(page.adapterName)));
        }
    }
    result.insert("api_struct_size", api_ ? QJsonValue(number(api_->structSize)) : QJsonValue{});
    result.insert("api_version", api_ && api_->structSize >= offsetof(War3RenderPluginApiV2, apiVersion) + sizeof(api_->apiVersion)
        ? QJsonValue(number(api_->apiVersion)) : QJsonValue{});
    result.insert("capabilities", QJsonObject{{"models", valid && HasModelSupport()},
        {"animation", valid && HasAnimationSupport()}, {"particles", valid && HasParticleSupport()},
        {"model_layers", valid && HasModelLayerSupport()}, {"instance_roster", valid && HasInstanceRosterSupport()}});
    result.insert("attach_result", attachResult_ ? QJsonValue(*attachResult_) : QJsonValue{});
    result.insert("status_call_result", statusCallResult_ ? QJsonValue(*statusCallResult_) : QJsonValue{});
    QJsonObject status{{"observed", observedStatus_.has_value()}};
    if (observedStatus_) {
        const auto& observed = *observedStatus_;
        status.insert("renderer_epoch", number(observedStatusRendererEpoch_));
        const auto messageLength = std::find(std::begin(observed.message), std::end(observed.message), '\0')
            - std::begin(observed.message);
        status.insert("result", observed.result);
        status.insert("device_ready", observed.deviceReady != 0);
        status.insert("software", observed.software != 0);
        status.insert("frame_count", number(observed.frameCount));
        status.insert("document_revision", number(observed.documentRevision));
        status.insert("message", QString::fromUtf8(observed.message, static_cast<qsizetype>(messageLength)));
    }
    result.insert("observed_renderer_status", status);
    const auto failures = WorldDiagnosticJson::Diagnostics(animationFailure_.diagnostics);
    result.insert("animation_failure", failures);
    result.insert("animation_failure_page", WorldDiagnosticJson::Page(animationFailure_.diagnostics.size(),
        0, static_cast<std::size_t>(failures.size()), 64));
    const auto groundFailures = WorldDiagnosticJson::Diagnostics(groundFailure_.diagnostics);
    result.insert("ground_failure", groundFailures);
    result.insert("ground_failure_page", WorldDiagnosticJson::Page(groundFailure_.diagnostics.size(),
        0, static_cast<std::size_t>(groundFailures.size()), 64));
    return result;
}

void WorldViewport::EnsureRenderer() {
    if (renderer_ || initializing_ || destroying_ || failed_ || !CanRender()) return;
    const QSize pixels = PhysicalSize();
    if (pixels.width() > 4096 || pixels.height() > 4096) {
        SetStatus(tr("视口物理尺寸超过 4096 × 4096，请缩小窗口"));
        return;
    }
    initializing_ = true;
    attachResult_.reset(); statusCallResult_.reset(); observedStatus_.reset();
    if (!LoadPluginApi()) {
        failed_ = true;
        SetStatus(tr("无法加载兼容的 %1 渲染插件：%2").arg(BackendName(), PluginLoadFailure()));
    } else {
        // Vulkan 后端是 warvk 插件的渲染后端：选卡、建渲染器和挂窗口时崩溃归到它（P3 设计稿 §8）。
        std::optional<War3Map::Plugins::PluginCallScope> pluginCall;
        if (!injected_ && renderBackend_ == Modules::RenderBackend::Vulkan)
            pluginCall.emplace(War3Map::Plugins::kWarVKPluginId, War3Map::Plugins::kRenderBackendsContribution, "vulkan");
        // 编辑器设置的显卡（或命令行 --render-adapter）；测试注入的后端不经插件选卡。
        adapterNotice_ = injected_ ? QString() : ApplyRenderAdapterPreference(library_);
        const War3RenderCreateInfoV2 info{sizeof(War3RenderCreateInfoV2), static_cast<std::uint32_t>(pixels.width()),
            static_cast<std::uint32_t>(pixels.height()), 0};
        renderer_ = api_->createRenderer(&info);
        if (renderer_) attachResult_ = api_->attachNativeWindow(renderer_, reinterpret_cast<void*>(winId()));
        pluginCall.reset();
        if (!renderer_ || *attachResult_ != 0) {
            ReportPluginFailure(renderer_ ? "attachNativeWindow" : "createRenderer",
                renderer_ ? *attachResult_ : -1);
            failed_ = true;
            DestroyRenderer();
            SetStatus(tr("%1 渲染窗口初始化失败").arg(BackendName()));
        } else if (!SubmitMesh()) {
            failed_ = true;
            DestroyRenderer();
        } else {
            (void)SubmitModels(); // 模型失败不影响地形视图，状态行给出原因
            (void)SubmitEnvironment();
            (void)SubmitTerrainLight();
            (void)SubmitSkyLight();
            (void)SubmitTerrainWater();
            (void)SubmitPointLights();
            (void)SubmitOverlay();
            SubmitCamera();
            PublishPrepareLease();
            SetStatus(tr("%1 正在初始化").arg(BackendName()));
            frameTimer_.start();
            Tick();
            initializing_ = false;
            emit RendererCreated(); // 能力要有渲染器才能查询；接收方据此复核依赖能力的设置
            return;
        }
    }
    initializing_ = false;
}

bool WorldViewport::LoadBackendPlugin(Modules::RenderBackend backend) {
    renderBackend_ = backend;
    // 加载 Vulkan 后端（warvk 插件）时崩溃归到它；D3D11 后端随编辑器自带，不记。
    std::optional<War3Map::Plugins::PluginCallScope> pluginCall;
    if (backend == Modules::RenderBackend::Vulkan)
        pluginCall.emplace(War3Map::Plugins::kWarVKPluginId, War3Map::Plugins::kRenderBackendsContribution, "vulkan");
    backendLoadError_ = Modules::LoadRenderBackendLibrary(backend, library_);
    if (backendLoadError_.isEmpty() && library_.isLoaded()) {
        const auto getApi = reinterpret_cast<War3GetRenderPluginApiV2>(library_.resolve("War3MapEditor_GetRenderPluginApiV2"));
        if (getApi) api_ = getApi(WAR3_RENDER_PLUGIN_API_V2);
    }
    return ValidApi(api_);
}

bool WorldViewport::LoadPluginApi() {
    if (!api_ && !injected_) {
        auto wanted = backendFallback_ ? Modules::RenderBackend::D3D11 : Modules::ReadRenderBackendPreference();
        if (wanted == Modules::RenderBackend::Vulkan) {
            if (const auto blocked = Modules::RenderBackendBlockedThisProcess(Modules::RenderBackend::Vulkan)) {
                wanted = Modules::RenderBackend::D3D11;
                backendNotice_ = tr("本次运行中 Vulkan 出过问题，重启编辑器后再用：%1").arg(*blocked);
                emit BackendFellBack(backendNotice_);
            }
        }
        // 设置里选过 Vulkan、这次却没有这个后端：照用 D3D11，状态行说明一句。
        if (!backendFallback_ && wanted == Modules::RenderBackend::D3D11 && backendNotice_.isEmpty())
            backendNotice_ = Modules::RenderBackendPreferenceNotice();
        if (!LoadBackendPlugin(wanted) && wanted == Modules::RenderBackend::Vulkan) {
            // Vulkan 插件缺失或与编辑器不兼容：本视口改用 D3D11。
            backendNotice_ = tr("Vulkan 插件无法加载，已改用 D3D11：%1").arg(PluginLoadFailure());
            Modules::BlockRenderBackendThisProcess(Modules::RenderBackend::Vulkan, PluginLoadFailure());
            emit BackendFellBack(backendNotice_);
            api_ = nullptr;
            if (library_.isLoaded()) library_.unload();
            backendFallback_ = true;
            (void)LoadBackendPlugin(Modules::RenderBackend::D3D11);
        }
    }
    return ValidApi(api_);
}

QString WorldViewport::BackendName() const { return Modules::RenderBackendDisplayName(renderBackend_); }

QString WorldViewport::PluginLoadFailure() const {
    // DLL 已载入但接口校验不过时 QLibrary 只给 "Unknown error"，直接说明是版本不兼容。
    if (!backendLoadError_.isEmpty()) return backendLoadError_;
    return library_.isLoaded() ? tr("插件版本与编辑器不兼容") : library_.errorString();
}

void WorldViewport::FallBackToD3D11(const QString& reason) {
    backendNotice_ = tr("Vulkan 初始化失败，已改用 D3D11：%1").arg(reason);
    Modules::BlockRenderBackendThisProcess(Modules::RenderBackend::Vulkan, reason);
    DestroyRenderer();
    api_ = nullptr;
    if (library_.isLoaded()) library_.unload();
    backendFallback_ = true;
    failed_ = false;
    (void)LoadPluginApi(); // 理由同 RestartRenderer
    // 可能正处在 EnsureRenderer 末尾的 Tick 里（initializing_ 仍为真，直接重进会被挡回、视口空白），
    // 所以排到事件循环下一轮再建 D3D11 渲染器。
    QTimer::singleShot(0, this, [this] { EnsureRenderer(); });
    emit BackendFellBack(backendNotice_);
}

bool WorldViewport::RestartRenderer() {
    if (destroying_) return false;
    DestroyRenderer();
    if (!injected_) {
        // 出过帧的后端 DLL 已经钉在进程里，这里只放掉本视口的那份引用；没出过帧的照常卸掉。
        api_ = nullptr;
        if (library_.isLoaded()) library_.unload();
        backendFallback_ = false;
        modulesPinned_ = false;
        backendNotice_.clear();
        adapterNotice_.clear();
        backendLoadError_.clear();
        // 新后端当场载入：世界页藏着时要等它再显示才建渲染器，这中间来的摆放改动和重新载入都要先知道后端会什么，
        // 问不到就会当成“不支持模型”，报错并停在旧画面。
        (void)LoadPluginApi();
    }
    failed_ = false;
    SetStatus(tr("渲染器正在重启"));
    // 换一个新的原生窗口再建（渲染会话 12-09）。QWindow::destroy 先送 SurfaceAboutToBeDestroyed（渲染器已经销毁），
    // Qt 随即把控件标为未创建；create 建好新窗口句柄后发 WinIdChange，event() 里原有的那条路排一次 EnsureRenderer。
    // QWindow::destroy 会先把窗口设为不可见，Qt 跟着把控件也隐藏；原来显示着的要重新显示，否则 CanRender 一直不成立。
    // 重新显示时 showEvent 当场就重建渲染器，下面排队的 EnsureRenderer 届时不做事。
    if (testAttribute(Qt::WA_WState_Created)) {
        const bool wasVisible = isVisible();
        if (auto* window = windowHandle()) window->destroy();
        create();
        if (wasVisible && !isVisible()) setVisible(true);
    }
    QTimer::singleShot(0, this, [this] { EnsureRenderer(); });
    return true;
}

int WorldViewport::RestartAll() {
    int restarted = 0;
    QList<QPointer<WorldViewport>> viewports;
    for (auto* viewport : LiveViewports()) viewports.append(viewport);
    for (const auto& viewport : viewports)
        if (viewport && viewport->RestartRenderer()) ++restarted;
    return restarted;
}

bool WorldViewport::AnyRendererActive() {
    return std::any_of(LiveViewports().begin(), LiveViewports().end(),
        [](const WorldViewport* viewport) { return viewport->renderer_ != nullptr; });
}

void WorldViewport::PublishPrepareLease() {
    // 两个导出都在才启用；测试注入的后端没有预备导出，照常在界面线程完整提交。
    const auto prepare = injected_ ? nullptr
        : reinterpret_cast<Render::War3PrepareEditorUpdateV1>(library_.resolve(Render::kPrepareEditorUpdateExportV1));
    const auto submit = injected_ ? nullptr
        : reinterpret_cast<Render::War3SubmitPreparedEditorVisibilityV1>(library_.resolve(Render::kSubmitPreparedEditorVisibilityExportV1));
    const auto prepareChanges = injected_ ? nullptr
        : reinterpret_cast<Render::War3PrepareEditorUpdateChangesV1>(library_.resolve(Render::kPrepareEditorUpdateChangesExportV1));
    const auto setDeferred = injected_ ? nullptr
        : reinterpret_cast<Render::War3SetCapturePixelsDeferredV1>(library_.resolve(Render::kSetCapturePixelsDeferredExportV1));
    const auto collectDeferred = injected_ ? nullptr
        : reinterpret_cast<Render::War3CollectDeferredCapturePixelsV1>(library_.resolve(Render::kCollectDeferredCapturePixelsExportV1));
    setCaptureDeferred_ = setDeferred && collectDeferred ? setDeferred : nullptr;
    collectDeferredCapture_ = setDeferred && collectDeferred ? collectDeferred : nullptr;
    preparedSubmit_ = prepare && submit ? submit : nullptr;
    if (!preparedSubmit_) return;
    std::unique_lock lock(prepareLease_->mutex);
    prepareLease_->handle = renderer_; prepareLease_->prepare = prepare; prepareLease_->prepareChanges = prepareChanges;
    prepareLease_->epoch = ++prepareEpoch_;
}

void WorldViewport::DestroyRenderer() {
    {
        // 先收回后台借用：正在预备的线程结束后才继续销毁渲染器。
        std::unique_lock lock(prepareLease_->mutex);
        prepareLease_->handle = nullptr; prepareLease_->prepare = nullptr; prepareLease_->prepareChanges = nullptr;
    }
    preparedSubmit_ = nullptr; setCaptureDeferred_ = nullptr; collectDeferredCapture_ = nullptr;
    ++measurementRendererEpoch_;
    animationPickHistory_.clear();
    bugPreparationHistory_.clear(); bugPreparationFailure_ = {};
    selectionOutline_.clear();
    CancelTerrainStroke();
    CancelMove();
    frameTimer_.stop();
    hoverTimer_.stop();
    dragButton_ = Qt::NoButton;
    dragging_ = false; pressView_.reset();
    ClearCoordinates(tr("视口未就绪"), true);
    animationRenderer_.reset();
    modelLayerBridges_.clear(); modelLayerBridgeHandle_ = nullptr;
    editorPresentationTarget_.reset(); editorPresentationRevision_ = 0;
    editorVisibilityDirty_ = static_cast<bool>(instanceVisible_);
    staticShadowCastWarned_ = false; // 新渲染器可能是另一个插件，重新判断并提示一次
    appliedProjection_ = {sizeof(War3RenderCameraProjectionV2), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0}; // 新渲染器从旧投影开始
    appliedSunShadows_.reset(); sunShadowsRevision_ = 0; // 新渲染器里阴影是关的，随镜头重交
    appliedTerrainLight_.reset(); // 新渲染器里没有地表光，建好后重交
    appliedSkyLight_.reset(); // 天空光同上
    appliedTerrainWater_.reset(); // 水面动画同上
    appliedPointLights_.reset(); pointLightsRevision_ = 0; // 新渲染器里没有点光，建好后重交
    if (renderer_) {
        api_->destroyRenderer(renderer_);
        renderer_ = nullptr;
        pendingInstanceRoster_.reset(); // 票据属于刚销毁的渲染器，不会再有结果
        if (!destroying_) emit RendererDestroyed();
    }
}

void WorldViewport::Tick() {
    if (!renderer_ || !CanRender()) return;
    // 插件提交画面不等垂直同步。镜头、动画的每次提交插件都会各画一帧；这里只是补画，活跃时最多跟显示器刷新率，静止时按 33 ms。
    const bool active = renderActivity_.isValid() && renderActivity_.elapsed() < 250;
    if (!active && frameTimer_.interval() != 33) frameTimer_.setInterval(33);
    War3RenderStatusV2 status{};
    status.structSize = sizeof(status);
    statusCallResult_ = api_->getStatus(renderer_, &status);
    observedStatus_ = status;
    CheckClientSize();
    if (!injected_ && !modulesPinned_ && *statusCallResult_ == 0 && status.result == 0 && status.frameCount > 0) {
        Modules::PinRenderBackendModules(renderBackend_, library_.fileName());
        modulesPinned_ = true;
    }
    observedStatusRendererEpoch_ = measurementRendererEpoch_;
    if (*statusCallResult_ != 0 || status.result != 0) {
        ReportPluginFailure("getStatus", *statusCallResult_ != 0 ? *statusCallResult_ : status.result,
            &status, *statusCallResult_);
        frameTimer_.stop();
        failed_ = true;
        const auto end = std::find(std::begin(status.message), std::end(status.message), '\0');
        const auto message = QString::fromUtf8(status.message, end - std::begin(status.message));
        // Vulkan 在出第一帧前失败（设备或窗口不满足要求等）：退回 D3D11，原因留在状态行。之后的失败照常报告。
        if (!injected_ && renderBackend_ == Modules::RenderBackend::Vulkan && *statusCallResult_ == 0 && status.frameCount == 0) {
            FallBackToD3D11(message);
            return;
        }
        if (!injected_ && renderBackend_ == Modules::RenderBackend::Vulkan)
            Modules::BlockRenderBackendThisProcess(Modules::RenderBackend::Vulkan, message);
        SetStatus(tr("%1 渲染失败：%2").arg(BackendName(), message));
        hoverTimer_.stop(); ClearCoordinates(tr("渲染失败，无法选取地形坐标"), true);
        return;
    }
    // 状态行、动画上传状态与悬停仍按 33 ms 节奏，不随出帧频率增加界面线程工作。
    const bool refresh = !active || !statusRefresh_.isValid() || statusRefresh_.elapsed() >= 33;
    if (refresh) {
        statusRefresh_.restart();
        if (status.deviceReady && status.frameCount && status.documentRevision == revision_) {
            if (std::string_view(status.message, sizeof(status.message)).starts_with("Model upload failed:"))
                SetStatus(tr("模型上传失败：%1").arg(QString::fromUtf8(status.message,
                    std::find(std::begin(status.message), std::end(status.message), '\0') - std::begin(status.message))));
            else {
                // 选定的显卡在建设备时已不存在：插件退回系统默认并在状态消息里注明，这里如实显示。
                if (adapterNotice_.isEmpty() && std::string_view(status.message, sizeof(status.message))
                        .find(Render::kRenderAdapterFallbackMessage) != std::string_view::npos)
                    adapterNotice_ = tr("所选显卡不可用，已使用系统默认显卡");
                auto text = status.software ? tr("%1 · 软件渲染").arg(BackendName()) : tr("%1 · 硬件渲染").arg(BackendName());
                if (!adapterNotice_.isEmpty()) text += QStringLiteral(" · ") + adapterNotice_;
                if (!backendNotice_.isEmpty()) text += QStringLiteral(" · ") + backendNotice_;
                // 作者选了非默认阴影图分辨率：阴影边缘与游戏（4096）不同。点光的立方阴影图建不出请求的尺寸、
                // 插件减半后画时同样与游戏不同。
                const bool sunDiffers = appliedSunShadows_ && appliedSunShadows_->shadowResolution != 0
                    && appliedSunShadows_->shadowResolution != 4096;
                const auto points = appliedPointLights_ ? PointLightStatus() : std::nullopt;
                if (sunDiffers || (points && (points->flags & WAR3_RENDER_POINT_LIGHTS_RESOLUTION_REDUCED)))
                    text += QStringLiteral(" · ") + tr("阴影与游戏不同");
                SetStatus(text);
            }
        }
        if (animationRenderer_) {
            const auto skin = animationRenderer_->StatusNow();
            if (!skin.Succeeded()) {
                animationFailure_.diagnostics = skin.diagnostics;
                SetStatus(tr("模型上传失败：动画 GPU 上传或绘制失败"));
                return;
            }
        }
    }
    if (active) {
        // 上一次请求的帧尚未完成时不重复请求；超过 100 ms 未完成仍补一次，避免卡住。
        if (pacedRequestPending_ && status.frameCount == pacedFrameCount_ && pacedRequestClock_.elapsed() < 100) return;
        pacedFrameCount_ = status.frameCount; pacedRequestPending_ = true; pacedRequestClock_.restart();
    } else pacedRequestPending_ = false;
    if (!AdvanceTerrainWater()) api_->requestFrame(renderer_); // 换水面帧时插件已经会重画，不再多要一帧
    if (refresh) ScheduleHover();
}

void WorldViewport::MarkRenderActivity() {
    renderActivity_.restart();
    if (const int interval = ActiveFrameInterval(); frameTimer_.isActive() && frameTimer_.interval() != interval)
        frameTimer_.setInterval(interval);
}

// 补画再快屏幕上也看不到，只会让显卡空转（测试机上曾到每秒上千帧）。
int WorldViewport::ActiveFrameInterval() const {
    const auto* shown = screen();
    const double rate = shown ? shown->refreshRate() : 0;
    return std::clamp(static_cast<int>(1000.0 / (rate >= 1 ? rate : 60.0)), 4, 33);
}

void WorldViewport::ReportPluginFailure(const char* operation, std::int32_t result,
    const War3RenderStatusV2* observed, std::optional<std::int32_t> statusCall) const {
    if (result == 0 || destroying_) return;
    RenderPluginFailure failure;
    failure.operation = QString::fromLatin1(operation);
    failure.result = result;
    War3RenderStatusV2 status{sizeof(status)};
    if (observed) {
        status = *observed;
        failure.statusCallResult = statusCall.value_or(0);
        failure.statusAvailable = status.structSize >= sizeof(status);
    } else if (renderer_ && api_ && api_->getStatus) {
        failure.statusCallResult = api_->getStatus(renderer_, &status);
        failure.statusAvailable = status.structSize >= sizeof(status);
    }
    if (failure.statusAvailable) {
        failure.statusResult = status.result;
        const auto end = std::find(std::begin(status.message), std::end(status.message), '\0');
        failure.message = QString::fromUtf8(status.message, end - std::begin(status.message));
    }
    emit const_cast<WorldViewport*>(this)->PluginFailed(failure);
}

bool WorldViewport::SubmitMesh() {
    if (!renderer_) return true;
    const bool sharedGrid = ground_ && ground_->representation == Render::TerrainGroundRepresentation::SharedGrid;
    if (sharedGrid && !HasTerrainGridSupport()) return false;
    if (ground_ && api_->structSize >= offsetof(War3RenderPluginApiV2, submitTerrainScene) + sizeof(api_->submitTerrainScene) && api_->submitTerrainScene) {
        std::vector<War3RenderTerrainVertexV2> vertices;
        vertices.reserve(ground_->vertices.size());
        for (const auto& v : ground_->vertices) vertices.push_back({v.x, v.y, v.z, v.red, v.green, v.blue, v.u, v.v});
        std::vector<War3RenderTerrainBatchV2> batches;
        batches.reserve(ground_->batches.size());
        for (const auto& b : ground_->batches) batches.push_back({b.firstIndex, b.indexCount,
            b.textureIndex | (b.alphaBlend ? WAR3_RENDER_TERRAIN_ALPHA_BLEND : 0u) | (b.translucent ? WAR3_RENDER_TERRAIN_TRANSLUCENT : 0u)});
        if (HasTerrainMips()) {
            std::vector<std::vector<War3RenderMipRgbaV2>> mipLists(ground_->textures.size());
            std::vector<War3RenderTextureMipChainV2> chains;
            chains.reserve(ground_->textures.size());
            const auto describeChain = [](const Render::TerrainAtlasSnapshot& texture, std::vector<War3RenderMipRgbaV2>& mips) {
                mips.reserve(1 + texture.additionalMips.size());
                const auto append = [&](const Image::DecodedImage& mip) {
                    mips.push_back({sizeof(War3RenderMipRgbaV2), mip.width, mip.height, mip.rgba.size(), mip.rgba.data()});
                };
                append(texture.image);
                for (const auto& mip : texture.additionalMips) append(mip);
                std::uint32_t maximum = 0;
                for (std::size_t level = 1; level < mips.size(); ++level) {
                    if (mips[level].width < texture.columns || mips[level].height < texture.rows
                        || mips[level].width % texture.columns != 0 || mips[level].height % texture.rows != 0) break;
                    maximum = static_cast<std::uint32_t>(level);
                }
                return War3RenderTextureMipChainV2{sizeof(War3RenderTextureMipChainV2), static_cast<std::uint32_t>(mips.size()),
                    maximum, texture.columns, texture.rows, mips.data()};
            };
            for (std::size_t index = 0; index < ground_->textures.size(); ++index)
                chains.push_back(describeChain(*ground_->textures[index], mipLists[index]));
            const War3RenderTerrainMipSceneV2 scene{sizeof(War3RenderTerrainMipSceneV2), static_cast<std::uint32_t>(vertices.size()),
                static_cast<std::uint32_t>(ground_->indices.size()), static_cast<std::uint32_t>(chains.size()),
                static_cast<std::uint32_t>(batches.size()), revision_, vertices.data(), ground_->indices.data(), chains.data(), batches.data()};
            if (sharedGrid) {
                // 同一owned候选直接借出正式ABI池，不展开/复制base或water，也不向旧入口降交。
                if (!HasTerrainGridSupport() || Render::TerrainGroundGridWorkingBytes(*ground_) > Render::TerrainGroundMeshLimits{}.maxWorkingBytes) return false;
                std::vector<War3RenderTerrainBatchV2> baseBatches;
                baseBatches.reserve(ground_->baseBatches.size());
                for (const auto& b : ground_->baseBatches) baseBatches.push_back({b.firstIndex, b.indexCount, b.textureIndex});
                std::vector<War3RenderTerrainBlightBatchV2> blightBatches;
                blightBatches.reserve(ground_->blightBatches.size());
                for (const auto& b : ground_->blightBatches)
                    blightBatches.push_back({b.firstIndex, b.indexCount, b.uvLeft, b.uvRight, b.uvTop, b.uvBottom});
                std::vector<War3RenderMipRgbaV2> blightMips, waterMips;
                War3RenderTextureMipChainV2 blightChain{}, waterChain{};
                if (ground_->blightTexture) blightChain = describeChain(*ground_->blightTexture, blightMips);
                if (ground_->waterTexture) waterChain = describeChain(*ground_->waterTexture, waterMips);
                std::size_t extraCapacity = (vertices.capacity() - vertices.size()) * sizeof(War3RenderTerrainVertexV2)
                    + (batches.capacity() - batches.size() + baseBatches.capacity() - baseBatches.size()) * sizeof(War3RenderTerrainBatchV2)
                    + (blightBatches.capacity() - blightBatches.size()) * sizeof(War3RenderTerrainBlightBatchV2)
                    + (chains.capacity() - chains.size()) * sizeof(War3RenderTextureMipChainV2)
                    + (mipLists.capacity() - mipLists.size()) * sizeof(std::vector<War3RenderMipRgbaV2>)
                    + (blightMips.capacity() - blightMips.size() + waterMips.capacity() - waterMips.size()) * sizeof(War3RenderMipRgbaV2);
                for (const auto& mips : mipLists) extraCapacity += (mips.capacity() - mips.size()) * sizeof(War3RenderMipRgbaV2);
                if (Render::TerrainGroundGridWorkingBytes(*ground_, extraCapacity) > Render::TerrainGroundMeshLimits{}.maxWorkingBytes) return false;
                auto transition = scene;
                if (vertices.empty()) transition.vertices = nullptr;
                if (ground_->indices.empty()) transition.indices = nullptr;
                if (chains.empty()) transition.textures = nullptr;
                if (batches.empty()) transition.batches = nullptr;
                const War3RenderTerrainGridFrameV2 frame{sizeof(War3RenderTerrainGridFrameV2), GridFormatFor(*ground_),
                    ground_->sourceWidth, ground_->sourceHeight, static_cast<std::uint32_t>(ground_->groundGrid.size()),
                    static_cast<std::uint32_t>(ground_->baseQuads.size()), static_cast<std::uint32_t>(ground_->baseIndices.size()),
                    static_cast<std::uint32_t>(baseBatches.size()), static_cast<std::uint32_t>(ground_->blightIndices.size()),
                    static_cast<std::uint32_t>(blightBatches.size()), static_cast<std::uint32_t>(ground_->waterQuads.size()),
                    static_cast<std::uint32_t>(ground_->waterIndices.size()), transition,
                    ground_->groundGrid.data(), ground_->waterGrid.empty() ? nullptr : ground_->waterGrid.data(),
                    ground_->baseQuads.empty() ? nullptr : ground_->baseQuads.data(), ground_->baseIndices.empty() ? nullptr : ground_->baseIndices.data(),
                    baseBatches.empty() ? nullptr : baseBatches.data(), ground_->blightIndices.empty() ? nullptr : ground_->blightIndices.data(),
                    blightBatches.empty() ? nullptr : blightBatches.data(), ground_->blightTexture ? &blightChain : nullptr,
                    ground_->waterQuads.empty() ? nullptr : ground_->waterQuads.data(), ground_->waterIndices.empty() ? nullptr : ground_->waterIndices.data(),
                    ground_->waterTexture ? &waterChain : nullptr};
                if (!HasTerrainGridSupport()) return false;
                const auto result = api_->submitTerrainGridFrame(renderer_, &frame);
                if (result == 0) return true;
                ReportPluginFailure("submitTerrainGridFrame", result);
                SetStatus(tr("渲染器拒绝了完整共享地表帧，保留此前视图"));
                return false;
            }
            if (ground_->blightPolicy == Render::TerrainGroundBlightPolicy::SharedBase) {
                // 能力可能在worker之后失效；绝不把已经去近似色的base退交旧入口。
                if (!HasTerrainBlightSupport()) return false;
                std::vector<War3RenderMipRgbaV2> blightMips;
                War3RenderTextureMipChainV2 blightChain{};
                if (ground_->blightTexture) blightChain = describeChain(*ground_->blightTexture, blightMips);
                std::vector<War3RenderTerrainBlightBatchV2> blightBatches;
                blightBatches.reserve(ground_->blightBatches.size());
                for (const auto& b : ground_->blightBatches)
                    blightBatches.push_back({b.firstIndex, b.indexCount, b.uvLeft, b.uvRight, b.uvTop, b.uvBottom});
                const War3RenderTerrainBlightFrameV2 frame{sizeof(War3RenderTerrainBlightFrameV2),
                    static_cast<std::uint32_t>(ground_->budget.base.displayed), scene,
                    static_cast<std::uint32_t>(ground_->blightIndices.size()), static_cast<std::uint32_t>(blightBatches.size()),
                    ground_->blightIndices.empty() ? nullptr : ground_->blightIndices.data(),
                    blightBatches.empty() ? nullptr : blightBatches.data(), ground_->blightTexture ? &blightChain : nullptr};
                const auto result = api_->submitTerrainBlightFrame(renderer_, &frame);
                if (result == 0) return true;
                ReportPluginFailure("submitTerrainBlightFrame", result);
                SetStatus(tr("渲染器拒绝了完整地表与荒芜帧，保留此前视图"));
                return false;
            }
            const auto result = api_->submitTerrainMipScene(renderer_, &scene);
            if (result == 0) return true;
            ReportPluginFailure("submitTerrainMipScene", result);
            SetStatus(tr("渲染器拒绝了地表 mip 场景，保留此前视图"));
            return false;
        }
        std::vector<War3RenderTextureRgbaV2> textures;
        for (const auto& texture : ground_->textures) textures.push_back({sizeof(War3RenderTextureRgbaV2),
            texture->image.width, texture->image.height, texture->image.rgba.size(), texture->image.rgba.data()});
        const War3RenderTerrainSceneV2 scene{sizeof(War3RenderTerrainSceneV2), static_cast<std::uint32_t>(vertices.size()),
            static_cast<std::uint32_t>(ground_->indices.size()), static_cast<std::uint32_t>(textures.size()),
            static_cast<std::uint32_t>(batches.size()), revision_, vertices.data(), ground_->indices.data(), textures.data(), batches.data()};
        const auto result = api_->submitTerrainScene(renderer_, &scene);
        if (result == 0) return true;
        ReportPluginFailure("submitTerrainScene", result);
        SetStatus(tr("渲染器拒绝了地表贴图，保留高度预览"));
        return false;
    }
    const War3RenderMeshV2 mesh{sizeof(War3RenderMeshV2), static_cast<std::uint32_t>(vertices_.size()),
        static_cast<std::uint32_t>(indices_.size()), revision_, vertices_.data(), indices_.data()};
    const auto result = api_->submitMesh(renderer_, &mesh);
    if (result == 0) return true;
    ReportPluginFailure("submitMesh", result);
    SetStatus(tr("渲染器拒绝了地形网格"));
    return false;
}

bool WorldViewport::HasModelSupport() const noexcept {
    return api_ && api_->structSize >= offsetof(War3RenderPluginApiV2, submitModelScene)
        + sizeof(api_->submitModelScene) && api_->submitModelScene;
}

bool WorldViewport::SubmitModels() {
    if (animationScene_) return SubmitAnimation();
    return SubmitModels(models_.get());
}

bool WorldViewport::SubmitModels(const Render::WorldModelScene* models) {
    if (!renderer_) return true;
    if (!HasModelSupport()) return models == nullptr;
    static const Render::WorldModelScene empty;
    if (const auto status = Render::CheckStaticModelSamplerSupport(api_, renderer_, models ? *models : empty); !status.Succeeded()) {
        SetStatus(QString::fromStdString(status.diagnostics.front().code + ": " + status.diagnostics.front().message));
        return false;
    }
    auto descriptor = Render::DescribeModelScene(models ? *models : empty);
    // 编辑器辅助模型带“不投影”位；插件没报这个能力时提交去掉这一位的层表（旧插件收到会整份拒绝）。
    // 描述符可能带采样器尾部，所以两处的层指针一起换，不另拷基础结构体。
    Render::ModelShadowCastLayers shadowCast;
    const auto* layers = shadowCast.Prepare(descriptor.scene.layers, descriptor.scene.layerCount,
        Render::ModelNoShadowCastSupported(api_, renderer_), staticShadowCastWarned_);
    descriptor.scene.layers = layers; descriptor.samplerScene.base.layers = layers;
    const auto* input = descriptor.StaticScene();
    if (!input) return false;
    if (!shadowCast.Warning().diagnostics.empty())
        SetStatus(QString::fromStdString(shadowCast.Warning().diagnostics.front().message));
    // 静态显示路径没有表面材质尾部：照旧着色，并说明材质未显示。
    const auto noteSurfaces = [&] {
        if (models && !models->modelSurfaces.empty()) SetStatus(tr("静态模型显示不含地图表面材质，法线/ORM 未显示"));
        return true;
    };
    if (HasEditorVisibilitySupport()) {
        if (SubmitStaticVisibility(models, *input)) return noteSurfaces();
        SetStatus(tr("渲染器拒绝了模型与显隐组合场景，未替换当前视图"));
        return false;
    }
    if (instanceVisible_) {
        EditorVisibilityBuffers masks;
        if (!BuildEditorVisibility(models, nullptr, masks)
            || std::find(masks.instances.begin(), masks.instances.end(), 0) != masks.instances.end()) {
            SetStatus(tr("当前渲染插件不支持编辑器显隐，未显示被隐藏的模型"));
            return false;
        }
    }
    const auto result = api_->submitModelScene(renderer_, input);
    if (result == 0) {
        editorPresentationTarget_.reset(); editorVisibilityDirty_ = false;
        return noteSurfaces();
    }
    ReportPluginFailure("submitModelScene", result);
    SetStatus(tr("渲染器拒绝了模型场景，未替换当前视图"));
    return false;
}

bool WorldViewport::HasEnvironmentSupport() const noexcept {
    return api_ && api_->structSize >= offsetof(War3RenderPluginApiV2, setEnvironment)
        + sizeof(api_->setEnvironment) && api_->setEnvironment;
}

Status WorldViewport::CheckCliffSamplerSupport(std::span<const Render::BakedModelMesh> baked, bool layered) const {
    if (std::any_of(baked.begin(), baked.end(), [](const auto& mesh) { return mesh.samplerFlags > 3; }))
        return Status::Failure("Render.World", "WORLD_STATIC_SAMPLER_INVALID", "悬崖来源 sampler 含未知标志。");
    if (std::none_of(baked.begin(), baked.end(), [](const auto& mesh) { return mesh.samplerFlags != 3; })) return {};
    if (layered || animationScene_) {
        War3RenderSkinMaterialStateCapabilitiesV2 capabilities{};
        capabilities.base.base.base.base.base.structSize = sizeof(capabilities);
        if (!api_ || api_->structSize < offsetof(War3RenderPluginApiV2, getSkinStatus) + sizeof(api_->getSkinStatus)
            || !api_->getSkinStatus || api_->getSkinStatus(renderer_, &capabilities.base.base.base.base.base) != 0
            || capabilities.materialStateFormat != WAR3_RENDER_DYNAMIC_MATERIAL_STATE_V1 || capabilities.reserved
            || capabilities.base.layerAlphaFormat != WAR3_RENDER_DYNAMIC_LAYER_ALPHA_V1 || capabilities.base.reserved
            || (layered && !HasModelLayerSupport()))
            return Status::Failure("Render.World", "WORLD_STATIC_SAMPLER_UNSUPPORTED",
                "渲染插件不支持悬崖材质 sampler，未替换配对地面与悬崖。");
        return {};
    }
    return Render::CheckStaticModelSamplerCapability(api_, renderer_);
}

bool WorldViewport::SubmitEnvironment() {
    if (!renderer_ || !environment_) return true;
    if (!HasEnvironmentSupport()) return false;
    auto descriptor = Render::DescribeSceneEnvironment(*environment_);
    if (lightingOverride_) {
        std::copy(std::begin(lightingOverride_->towardLight), std::end(lightingOverride_->towardLight), descriptor.towardLight);
        std::copy(std::begin(lightingOverride_->lightColor), std::end(lightingOverride_->lightColor), descriptor.lightColor);
        std::copy(std::begin(lightingOverride_->ambientColor), std::end(lightingOverride_->ambientColor), descriptor.ambientColor);
    }
    const auto result = api_->setEnvironment(renderer_, &descriptor);
    if (result == 0) return true;
    ReportPluginFailure("setEnvironment", result);
    SetStatus(tr("渲染器拒绝了光照/雾/阴影设置，按默认光照显示"));
    return false;
}

bool WorldViewport::SetEnvironment(std::shared_ptr<const Render::SceneEnvironment> environment) {
    environment_ = std::move(environment);
    if (!renderer_) return !api_ || HasEnvironmentSupport();
    return SubmitEnvironment();
}

bool WorldViewport::SetLightingOverride(std::optional<War3RenderEnvironmentV2> values) {
    lightingOverride_ = std::move(values);
    (void)SubmitSkyLight(); // 覆盖期间天空也用覆盖的光
    if (!environment_) return !lightingOverride_;
    if (!renderer_) return !api_ || HasEnvironmentSupport();
    return SubmitEnvironment();
}

bool WorldViewport::UpdateModelInstances() {
    if (animationScene_) { emit AnimationTransformsChanged(); return true; }
    if (!renderer_ || !models_) return true;
    if (HasEditorVisibilitySupport()) {
        editorVisibilityDirty_ = true;
        if (UpdateStaticVisibility(true)) return true;
        return SubmitModels(); // 实例数量/模型布局变化复用完整提交；仍携同次初始掩码
    }
    if (instanceVisible_) {
        EditorVisibilityBuffers masks;
        if (!BuildEditorVisibility(models_.get(), nullptr, masks)
            || std::find(masks.instances.begin(), masks.instances.end(), 0) != masks.instances.end()) return false;
    }
    const bool partial = api_->structSize >= offsetof(War3RenderPluginApiV2, updateModelInstances)
        + sizeof(api_->updateModelInstances) && api_->updateModelInstances;
    if (partial) {
        const auto result = api_->updateModelInstances(renderer_, models_->instances.data(),
            static_cast<std::uint32_t>(models_->instances.size()));
        if (result == 0) {
            editorPresentationTarget_.reset(); editorVisibilityDirty_ = false;
            return true;
        }
        ReportPluginFailure("updateModelInstances", result);
    }
    return SubmitModels();
}

bool WorldViewport::HasOverlaySupport() const noexcept {
    return api_ && api_->structSize >= offsetof(War3RenderPluginApiV2, setOverlayLines)
        + sizeof(api_->setOverlayLines) && api_->setOverlayLines;
}

bool WorldViewport::SubmitOverlay() {
    if (!renderer_) return true;
    if (!HasOverlaySupport()) return overlay_.empty() && selectionOutline_.empty();
    auto lines = overlay_;
    lines.insert(lines.end(), selectionOutline_.begin(), selectionOutline_.end());
    const auto result = api_->setOverlayLines(renderer_, lines.data(), static_cast<std::uint32_t>(lines.size()));
    if (result != 0) ReportPluginFailure("setOverlayLines", result);
    return result == 0;
}

void WorldViewport::UpdateSelectionOutline(QPointF point) {
    const auto completed = ReadPickingFrame();
    if (!completed.Succeeded()) { ClearSelectionOutline(); return; }
    auto outline = BuildWorldSelectionOutline(*completed.value,
        {static_cast<std::uint32_t>(width()), static_cast<std::uint32_t>(height()), devicePixelRatioF()},
        {pressPosition_.x(), pressPosition_.y()}, {point.x(), point.y()});
    if (!outline.Succeeded()) { ClearSelectionOutline(); return; }
    selectionOutline_ = std::move(*outline.value);
    (void)SubmitOverlay();
}

void WorldViewport::ClearSelectionOutline() {
    if (selectionOutline_.empty()) return;
    selectionOutline_.clear();
    (void)SubmitOverlay();
}

void WorldViewport::RetainBugPreparationFrame(AnimationFramePreparation* prepared) try {
    if (!animationScene_ || !animationFrame_ || !editorPresentationTarget_ || !animationPickingCurrent_) return;
    if (!bugPreparationHistory_.empty()) {
        const auto& last = bugPreparationHistory_.back();
        if (last.snapshot->sourceScene.lock() == animationScene_ && last.rendererEpoch == measurementRendererEpoch_
            && last.policyRevision == pickPolicyRevision_ && last.contentVersion == animationFrame_->contentVersion
            && last.sceneVersion == animationFrame_->sceneVersion && last.presentationRevision == editorPresentationRevision_) return;
    }
    // 后台已对同一场景与这一帧取得的快照直接采用；否则在此计算。
    auto captured = prepared && prepared->scene == animationScene_ && prepared->bugSnapshot
        ? std::move(*std::exchange(prepared->bugSnapshot, std::nullopt))
        : Services::CaptureWorldModelBugPlaceholderFrame(animationScene_, *animationFrame_);
    if (!captured.Succeeded()) {
        bugPreparationHistory_.clear(); bugPreparationFailure_ = {std::move(captured.diagnostics)}; return;
    }
    auto snapshot = std::make_shared<const Services::WorldModelBugPlaceholderFrameSnapshot>(std::move(*captured.value));
    const auto bytes = snapshot->ownedBytes;
    std::size_t retained = 0; for (const auto& owned : bugPreparationHistory_) retained += owned.ownedBytes;
    while (!bugPreparationHistory_.empty() && (bugPreparationHistory_.size() >= 4
        || retained > Services::kMaximumWorldModelBugSnapshotBytes - bytes)) {
        retained -= bugPreparationHistory_.front().ownedBytes; bugPreparationHistory_.pop_front();
    }
    const AnimationCompletionIdentity identity{*editorPresentationTarget_, editorPresentationRevision_, measurementRendererEpoch_,
        pickPolicyRevision_, animationFrame_->sceneVersion, animationFrame_->contentVersion, animationFrame_->documentRevision,
        animationFrame_->instances.size(), static_cast<std::uint32_t>(animationFrame_->particleVertices.size()),
        static_cast<std::uint32_t>(animationFrame_->particleDraws.size())};
    bugPreparationHistory_.push_back({identity, std::move(snapshot), bytes}); bugPreparationFailure_ = {};
} catch (...) {
    bugPreparationHistory_.clear();
    bugPreparationFailure_ = Status::Failure("World.BugPlaceholder", "WORLD_BUG_PLACEHOLDER_SNAPSHOT_FAILED",
        "无法拥有有界占位来源快照，未借用几何拾取历史或伪造完成帧。");
}

void WorldViewport::RetainAnimationPickFrame(AnimationFramePreparation* prepared) try {
    if (!animationScene_ || !animationFrame_ || !editorPresentationTarget_ || !animationPickingCurrent_) return;
    RetainBugPreparationFrame(prepared); // 独立稀疏来源；完整几何历史超预算不能阻止CPU占位准备。
    const auto& source = *animationFrame_;
    if (!animationPickHistory_.empty() && animationPickHistory_.back().frame->contentVersion == source.contentVersion &&
        animationPickHistory_.back().frame->sceneVersion == source.sceneVersion &&
        animationPickHistory_.back().presentationRevision == editorPresentationRevision_) return;
    // 已发布的动画帧不可变：历史直接共享这一帧，不再逐帧复制点选数组（最新一帧本就由 animationFrame_ 持有）。
    // 共享帧连同粒子、材质与检查点一起驻留，按整帧实际占用计费；至多保留最近三帧。
    const auto budget = animationPickHistoryBudget_;
    constexpr std::size_t maximumFrames = 3;
    const auto bytes = prepared && prepared->retainedFrame == &source ? prepared->retainedBytes
        : Render::AnimationFrameRetainedBytes(source);
    if (bytes > budget) { while (!animationPickHistory_.empty()) RetireOldestAnimationPick(); return; }
    std::uint64_t retained = 0;
    for (const auto& owner : animationPickHistory_) retained += owner.ownedBytes;
    while (!animationPickHistory_.empty() && (animationPickHistory_.size() >= maximumFrames || retained > budget - bytes)) {
        retained -= animationPickHistory_.front().ownedBytes; RetireOldestAnimationPick();
    }
    const AnimationCompletionIdentity identity{*editorPresentationTarget_, editorPresentationRevision_, measurementRendererEpoch_,
        pickPolicyRevision_, source.sceneVersion, source.contentVersion, source.documentRevision, source.instances.size(),
        static_cast<std::uint32_t>(source.particleVertices.size()), static_cast<std::uint32_t>(source.particleDraws.size())};
    animationPickHistory_.push_back({identity, animationFrame_, static_cast<std::size_t>(bytes)});
    PruneAnimationPickHistory();
} catch (...) {
    // 点选历史是有界旁路；分配失败时拒绝点选，不能中止仍有效的播放/绘制。
    animationPickHistory_.clear();
}

bool WorldViewport::SetOverlayLines(std::vector<War3RenderOverlayLineV2> lines) {
    overlay_ = std::move(lines);
    if (!renderer_) return !api_ || HasOverlaySupport() || overlay_.empty();
    return SubmitOverlay();
}

void WorldViewport::SetSelectedRequest(std::optional<std::uint32_t> request) {
    if (request != selectedRequest_) CancelMove();
    selectedRequest_ = request;
    selectedInstance_ = request ? InstanceOfRequest(*request) : std::nullopt;
}

void WorldViewport::SetSelectedInstance(std::optional<std::uint32_t> instance) {
    if (instance != selectedInstance_) CancelMove();
    selectedInstance_ = instance;
    selectedRequest_.reset();
    if (instance && models_ && *instance < models_->instanceRequests.size()
        && models_->instanceRequests[*instance] != Render::kBakedInstance) selectedRequest_ = models_->instanceRequests[*instance];
}

void WorldViewport::SetPlacing(bool placing) {
    if (placing_ == placing) return;
    placing_ = placing;
    if (placing) terrainBlockSelection_ = false;
    placementHoverActive_ = placing && hoverCoordinate_.has_value();
    hoverView_.reset();
    if (placing_) ScheduleHover();
    else emit PlacementHoverLost();
}

void WorldViewport::BeginMove(QPointF point, const Render::ViewProjectionFrame& frame, bool rotate) {
    moving_ = moved_ = rotating_ = false;
    if (placing_) return;
    // 拖动按地面点差值移动：按下处必须能拾取到地面。
    const auto ground = PickAt(point, frame);
    if (!ground.Succeeded() || !ground.value->hit) return;
    pressGround_ = {ground.value->hit->position[0], ground.value->hit->position[1]};
    if (selectedRequest_ && models_) {
        const auto hits = PickInstancesAt(point, frame);
        if (hits.Succeeded()) moving_ = std::any_of(hits.value->begin(), hits.value->end(),
            [&](const auto& hit) { return hit.request == *selectedRequest_; });
        else ClearCoordinates(PickDiagnostic(hits.diagnostics));
        rotating_ = moving_ && rotate;
    }
    movingHandle_ = !moving_ && handleTest_ && handleTest_(pressGround_[0], pressGround_[1]);
    moving_ = moving_ || movingHandle_;
}

// 按住的模型不在了，这一次拖动到此为止，剩下的一段也不当作转镜头。区域和镜头跟模型没有关系，接着拖。
void WorldViewport::DropModelMove() {
    if (moving_ && movingHandle_) return;
    const bool dragged = moving_ && moved_;
    CancelMove();
    if (dragged) { dragButton_ = Qt::NoButton; dragging_ = false; }
}

void WorldViewport::CancelMove() {
    const bool notify = moving_ && moved_;
    const bool rotate = rotating_;
    moving_ = moved_ = rotating_ = false;
    if (notify) {
        if (rotate) emit RotateCancelled();
        else emit MoveCancelled();
    }
}

bool WorldViewport::SetModelScene(std::shared_ptr<const Render::WorldModelScene> models) {
    // submitModelScene 的返回值只证明插件已接收 CPU 数据；完成帧另以回执为准。
    // 在该接收门禁前不能换掉拾取所用场景，也不能取消正在进行的选择/拖动。
    if (renderer_) {
        if (!SubmitModels(models.get())) return false;
    } else if (models && api_ && !HasModelSupport()) {
        return false;
    }
    animationRenderer_.reset(); animationScene_.reset(); animationFrame_.reset();
    if (models != models_) { DropModelMove(); selectedInstance_.reset(); selectedRequest_.reset(); }
    models_ = std::move(models);
    return true;
}

bool WorldViewport::SetMesh(std::vector<War3RenderVertexV2> vertices, std::vector<std::uint32_t> indices,
    std::uint64_t documentRevision) {
    CancelTerrainStroke();
    groundFailure_ = {};
    ground_.reset();
    animationRenderer_.reset(); animationScene_.reset(); animationFrame_.reset();
    if (models_) { models_.reset(); (void)SubmitModels(); } // 地形换代时旧模型一并清除
    terrain_.reset(); terrainStride_ = 0; pressView_.reset();
    ClearCoordinates(tr("正在更新地形坐标数据…"), true);
    if (!ValidMesh(vertices, indices)) {
        SetStatus(tr("地形网格无效"));
        ClearCoordinates(tr("地形网格无效，无法选取坐标"), true);
        return false;
    }
    vertices_ = std::move(vertices); indices_ = std::move(indices); revision_ = documentRevision;
    homeCamera_ = kGameCamera;
    if (!vertices_.empty()) {
        // 与原版编辑器一致：对准地图中心、朝北的游戏视角，不把全图塞进视口（大地图不会一次铺满屏幕）。
        float minX = vertices_.front().x, maxX = minX, minY = vertices_.front().y, maxY = minY;
        for (const auto& vertex : vertices_) {
            minX = std::min(minX, vertex.x); maxX = std::max(maxX, vertex.x);
            minY = std::min(minY, vertex.y); maxY = std::max(maxY, vertex.y);
        }
        homeCamera_.targetX = minX * 0.5f + maxX * 0.5f;
        homeCamera_.targetY = minY * 0.5f + maxY * 0.5f;
        // 目标高度取离中心最近的地形顶点，镜头落在地面上。
        const auto nearest = std::min_element(vertices_.begin(), vertices_.end(), [&](const auto& a, const auto& b) {
            return std::hypot(a.x - homeCamera_.targetX, a.y - homeCamera_.targetY)
                < std::hypot(b.x - homeCamera_.targetX, b.y - homeCamera_.targetY);
        });
        homeCamera_.targetZ = nearest->z;
    }
    const bool accepted = SubmitMesh();
    ResetCamera();
    return accepted;
}

void WorldViewport::ClearMesh(std::uint64_t documentRevision) { (void)SetMesh({}, {}, documentRevision); }

bool WorldViewport::SetPickingTerrain(std::shared_ptr<const MapData::TerrainGridSnapshot> terrain,
    std::uint32_t stride, std::uint64_t documentRevision) {
    terrain_.reset(); terrainStride_ = 0; pressView_.reset();
    ClearCoordinates(tr("正在更新地形坐标数据…"), true);
    const bool matches = terrain && documentRevision == revision_ && MatchesTerrain(*terrain, stride, vertices_, indices_);
    if (!matches) {
        ClearCoordinates(tr("地形拾取数据与显示网格不一致，无法选取坐标"), true); return false;
    }
    terrain_ = std::move(terrain); terrainStride_ = stride;
    SubmitSunShadows(); // 地面高度按新地形重求
    if (stride > 1) ClearCoordinates(tr("当前每 %1 格取样，暂不可精确拾取地形坐标").arg(stride), true);
    else if (api_ && !HasViewInfo()) ClearCoordinates(tr("当前渲染插件缺少完成帧回执，暂不可拾取坐标"), true);
    else ClearCoordinates(tr("悬停查看地形坐标，左键单击固定所选坐标"), true);
    ScheduleHover();
    return true;
}

bool WorldViewport::HasViewInfo() const {
    return api_ && api_->structSize >= offsetof(War3RenderPluginApiV2, getViewInfo) + sizeof(api_->getViewInfo) && api_->getViewInfo;
}

bool WorldViewport::HasTerrainMips() const noexcept {
    return api_ && api_->structSize >= offsetof(War3RenderPluginApiV2, submitTerrainMipScene)
        + sizeof(api_->submitTerrainMipScene) && api_->submitTerrainMipScene;
}

bool WorldViewport::HasTerrainBlightSupport() {
    if (!LoadPluginApi() || !HasGroundSupport() || !HasTerrainMips()
        || api_->structSize < offsetof(War3RenderPluginApiV2, submitTerrainBlightFrame) + sizeof(api_->submitTerrainBlightFrame)
        || !api_->getTerrainBlightCapabilities || !api_->submitTerrainBlightFrame) return false;
    War3RenderTerrainBlightCapabilitiesV2 caps{};
    caps.structSize = sizeof(caps);
    return api_->getTerrainBlightCapabilities(renderer_, &caps) == 0 && caps.structSize == sizeof(caps)
        && caps.blightFormat == WAR3_RENDER_TERRAIN_BLIGHT_SHARED_BASE_V1
        && caps.maxBlightBatches == WAR3_RENDER_TERRAIN_BLIGHT_MAX_BATCHES && caps.reserved == 0;
}

bool WorldViewport::HasTerrainGridSupport() {
    if (!LoadPluginApi()) return false;
    return static_cast<const WorldViewport&>(*this).HasTerrainGridSupport();
}

bool WorldViewport::HasTerrainGridSupport() const {
    if (!HasGroundSupport() || !HasTerrainMips()
        || api_->structSize < offsetof(War3RenderPluginApiV2, getTerrainGridCaptureFacts) + sizeof(api_->getTerrainGridCaptureFacts)
        || !api_->getTerrainGridCapabilities || !api_->submitTerrainGridFrame || !api_->getTerrainGridCaptureFacts) return false;
    War3RenderTerrainGridCapabilitiesV2 caps{};
    caps.structSize = sizeof(caps);
    return api_->getTerrainGridCapabilities(renderer_, &caps) == 0 && caps.structSize == sizeof(caps)
        && caps.gridFormat == WAR3_RENDER_TERRAIN_GRID_FETCH_V1 && caps.maxGroundTextures == 16
        && caps.maxBlightBatches == 32 && caps.maxWaterTextures == 1 && caps.reserved == 0;
}

bool WorldViewport::HasGroundSupport() const noexcept {
    return api_ && api_->structSize >= offsetof(War3RenderPluginApiV2, submitTerrainScene)
        + sizeof(api_->submitTerrainScene) && api_->submitTerrainScene;
}

bool WorldViewport::ReplaceTerrainPresentation(std::vector<War3RenderVertexV2> vertices,
    std::vector<std::uint32_t> indices, std::shared_ptr<const MapData::TerrainGridSnapshot> terrain,
    std::uint32_t stride, std::shared_ptr<const Render::TerrainGroundMesh> ground, std::uint64_t documentRevision,
    std::span<const Render::BakedModelMesh> cliffs, bool layeredCliffs) {
    if (ground) {
        const auto support = CheckCliffSamplerSupport(cliffs, layeredCliffs);
        if (!support.Succeeded()) {
            groundFailure_ = support;
            SetStatus(QString::fromStdString(support.diagnostics.front().code + ": " + support.diagnostics.front().message));
            return false; // 不提交/回滚任何新ground，不触碰旧CPU来源和完成帧。
        }
    }
    if (!terrain || !ValidMesh(vertices, indices) || vertices.empty() ||
        !MatchesTerrain(*terrain, stride, vertices, indices) || (ground && !HasGroundSupport())) return false;
    auto oldVertices = std::move(vertices_);
    auto oldIndices = std::move(indices_);
    auto oldTerrain = std::move(terrain_);
    auto oldGround = std::move(ground_);
    const auto oldStride = terrainStride_;
    const auto oldRevision = revision_;
    const bool compositeBlight = ground && ground->blightPolicy == Render::TerrainGroundBlightPolicy::SharedBase;
    vertices_ = std::move(vertices); indices_ = std::move(indices);
    terrain_ = std::move(terrain); terrainStride_ = stride; revision_ = documentRevision;
    ground_.reset();
    const bool accepted = ground ? SetGroundMesh(std::move(ground)) : SubmitMesh();
    if (!accepted) {
        vertices_ = std::move(oldVertices); indices_ = std::move(oldIndices);
        terrain_ = std::move(oldTerrain); ground_ = std::move(oldGround);
        terrainStride_ = oldStride; revision_ = oldRevision;
        // 新入口拒绝保证旧完整帧不变；再次提交旧帧会无故推进sceneEpoch并丢弃完成帧身份。
        if (!compositeBlight) (void)SubmitMesh();
        return false;
    }
    pressView_.reset();
    ClearCoordinates(tr("地表视图更新中…"), true);
    ScheduleHover();
    return true;
}

void WorldViewport::SetBrushMode(bool enabled) {
    if (brushMode_ == enabled) return;
    if (!brushHeld_) CancelTerrainStroke(); // 等着补画的一笔不受笔刷放下、拿起的影响
    CancelMove();
    brushMode_ = enabled;
    if (enabled) { placing_ = false; terrainBlockSelection_ = false; selectedInstance_.reset(); selectedRequest_.reset(); }
}

void WorldViewport::SetBrushHeld(bool held) {
    if (brushHeld_ == held) return;
    brushHeld_ = held;
    if (held) { CancelMove(); selectionBox_ = false; ClearSelectionOutline(); }
    else if (brushMode_) strokeTerrain_ = strokeActive_ ? terrain_ : nullptr; // 从这里起是普通的一笔：落点固定在这份地形上取
    else CancelTerrainStroke();
}

void WorldViewport::SetSurfacePicker(SurfacePicker picker) {
    CancelTerrainStroke();
    surfacePicker_ = std::move(picker);
    hoverView_.reset();
    ScheduleHover();
}

void WorldViewport::SetAreaStroke(bool area) {
    if (areaStroke_ == area) return;
    CancelTerrainStroke();
    areaStroke_ = area;
}

void WorldViewport::SetTerrainBlockSelection(bool enabled) {
    if (terrainBlockSelection_ == enabled && !placing_) return;
    CancelTerrainStroke(); CancelMove();
    terrainBlockSelection_ = enabled;
    selectionBox_ = false; dragButton_ = Qt::NoButton; dragging_ = false; pressView_.reset();
    ClearSelectionOutline();
    if (enabled) { brushMode_ = false; SetPlacing(false); selectedInstance_.reset(); selectedRequest_.reset(); }
}

void WorldViewport::CancelTerrainStroke() {
    strokeWanted_ = false;
    if (!strokeActive_) return;
    strokeActive_ = false;
    strokeTerrain_.reset();
    dragButton_ = Qt::NoButton;
    dragging_ = false;
    pressView_.reset();
    emit TerrainStrokeCancelled();
}

bool WorldViewport::NearPress(QPointF position) const {
    const auto displacement = position - pressPosition_;
    return std::abs(displacement.x()) + std::abs(displacement.y()) < QApplication::startDragDistance();
}

std::optional<std::array<double, 2>> WorldViewport::AreaStrokePoint(QPointF position, const Render::ViewProjectionFrame& frame) const {
    if (!strokeTerrain_) return std::nullopt;
    const QPointF inside(std::clamp(position.x(), 0.0, std::max(0.0, width() - 1.0)),
        std::clamp(position.y(), 0.0, std::max(0.0, height() - 1.0)));
    const auto picked = PickAt(inside, frame, strokeTerrain_.get());
    if (!picked.Succeeded()) return std::nullopt;
    if (picked.value->hit) return std::array{picked.value->hit->position[0], picked.value->hit->position[1]};
    // 鼠标下面没有地形：取视线落到落笔高度的那一点，再收回到地形的边上。看向天上时没有这样的点，留在上一个位置。
    const auto view = Render::MakeViewRayFromLogical(frame,
        {static_cast<std::uint32_t>(width()), static_cast<std::uint32_t>(height()), devicePixelRatioF()}, {inside.x(), inside.y()});
    if (!view.Succeeded()) return std::nullopt;
    const auto& [origin, direction] = view.value->ray;
    if (direction[2] > -1e-6 || origin[2] <= strokeHeight_) return std::nullopt;
    const double distance = (strokeHeight_ - origin[2]) / direction[2];
    const auto& header = strokeTerrain_->header;
    const auto along = [&](std::size_t axis, std::uint32_t vertices) {
        const double low = header.offset[axis], high = low + (double(vertices) - 1) * MapData::TerrainGridSnapshot::tileSize;
        return std::clamp(origin[axis] + distance * direction[axis], low, std::max(low, high));
    };
    return std::array{along(0, header.width), along(1, header.height)};
}

void WorldViewport::BeginStroke(QPointF position) {
    strokeWanted_ = false;
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded()) { strokeWanted_ = brushHeld_; ClearCoordinates(PickDiagnostic(frame.diagnostics)); return; }
    std::optional<std::array<double, 2>> point;
    if (surfacePicker_) {
        const auto surface = PickSurfaceAt(position, *frame.value);
        if (!surface) { ClearCoordinates(tr("鼠标处没有可落点的表面")); return; }
        point = {(*surface)[0], (*surface)[1]};
    } else {
        const auto picked = PickAt(position, *frame.value);
        if (!picked.Succeeded() || !picked.value->hit) {
            strokeWanted_ = brushHeld_ && !picked.Succeeded();
            ClearCoordinates(picked.Succeeded() ? tr("鼠标处未命中地形") : PickDiagnostic(picked.diagnostics));
            return;
        }
        point = {picked.value->hit->position[0], picked.value->hit->position[1]};
        strokeDragged_ = false;
        strokeTerrain_ = brushHeld_ ? nullptr : terrain_; // 等着补画时地形还会换，每次按眼前的取点
        strokeHeight_ = picked.value->hit->position[2];
    }
    strokeActive_ = true;
    strokeLastPickPixel_ = position;
    dragging_ = true;
    emit TerrainStrokeStarted((*point)[0], (*point)[1]);
}

void WorldViewport::ExtendStroke(QPointF position) {
    if (areaStroke_ && !strokeDragged_) {
        if (NearPress(position)) return;
        strokeDragged_ = true;
    }
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded()) return;
    std::optional<std::array<double, 2>> point;
    if (surfacePicker_) {
        if (const auto surface = PickSurfaceAt(position, *frame.value)) point = {(*surface)[0], (*surface)[1]};
    } else if (areaStroke_) {
        point = AreaStrokePoint(position, *frame.value);
    } else if (const auto picked = PickAt(position, *frame.value, strokeTerrain_.get()); picked.Succeeded() && picked.value->hit) {
        point = {picked.value->hit->position[0], picked.value->hit->position[1]};
    }
    if (!point) return;
    strokeLastPickPixel_ = position;
    emit TerrainStrokeMoved((*point)[0], (*point)[1]);
}

bool WorldViewport::SetGroundMesh(std::shared_ptr<const Render::TerrainGroundMesh> ground) {
    const auto reject = [this](const char* code, const char* message) {
        groundFailure_ = Status::Failure("World", code, message);
        return false;
    };
    if (!ground || !terrain_ || terrainStride_ != 1)
        return reject("WORLD_GROUND_SOURCE", "地表贴图网格未绑定完整分辨率的地形来源。");
    if (!HasGroundSupport())
        return reject("WORLD_GROUND_UNSUPPORTED", "当前渲染插件未提供地表贴图接口。");
    if (ground->representation == Render::TerrainGroundRepresentation::SharedGrid) {
        if (!HasTerrainGridSupport()) return reject("WORLD_GROUND_GRID_UNSUPPORTED", "当前插件共享 grid 能力已失效，整帧保留此前视图。");
        const auto valid = Render::ValidateTerrainGroundGrid(*ground, *terrain_);
        if (!valid.Succeeded()) { groundFailure_ = valid; return false; }
        const auto previous = ground_;
        ground_ = std::move(ground);
        if (!SubmitMesh()) {
            ground_ = previous;
            return reject("WORLD_GROUND_PLUGIN_REJECTED", "渲染插件拒绝共享 grid 完整帧，保留此前地形。");
        }
        groundFailure_ = {};
        pressView_.reset(); ClearCoordinates(tr("地表视图更新中…"), true);
        return true;
    }
    if (ground->representation != Render::TerrainGroundRepresentation::Expanded || !ground->groundGrid.empty()
        || !ground->waterGrid.empty() || !ground->baseQuads.empty() || !ground->baseIndices.empty() || !ground->baseBatches.empty()
        || !ground->waterQuads.empty() || !ground->waterIndices.empty() || ground->waterTexture)
        return reject("WORLD_GROUND_GRID_MODE", "旧地表入口不能接收共享 pool。");
    const bool sharedBlight = ground->blightPolicy == Render::TerrainGroundBlightPolicy::SharedBase;
    if (ground->blightPolicy != Render::TerrainGroundBlightPolicy::Legacy && !sharedBlight)
        return reject("WORLD_GROUND_BLIGHT_POLICY", "荒芜通道策略无效。");
    if (sharedBlight && !HasTerrainBlightSupport())
        return reject("WORLD_GROUND_BLIGHT_UNSUPPORTED", "当前插件未实际报告共享基础层荒芜能力，保留此前视图。");
    if (!sharedBlight && (!ground->blightIndices.empty() || !ground->blightBatches.empty() || ground->blightTexture))
        return reject("WORLD_GROUND_BLIGHT_POLICY", "旧地表模式不能携带独立荒芜数据。");
    const auto tiles = terrain_->tiles.size();
    // 悬崖覆盖表仍对应原格；紧缩基础层映射必须恰好为它的有序补集。
    if (!ground->hiddenTiles.empty() && ground->hiddenTiles.size() != tiles)
        return reject("WORLD_GROUND_HIDDEN_LAYOUT", "悬崖覆盖表与地形格数不一致。");
    if (std::any_of(ground->hiddenTiles.begin(), ground->hiddenTiles.end(), [](std::uint8_t hidden) { return hidden > 1; })
        || static_cast<std::size_t>(std::count_if(ground->hiddenTiles.begin(), ground->hiddenTiles.end(),
        [](std::uint8_t hidden) { return hidden != 0; })) != ground->hiddenTileCount)
        return reject("WORLD_GROUND_HIDDEN_COUNT", "悬崖覆盖计数与覆盖表不一致。");
    const auto baseQuads = tiles - ground->hiddenTileCount;
    if (ground->hiddenTileCount ? ground->baseTiles.size() != baseQuads : !ground->baseTiles.empty())
        return reject("WORLD_GROUND_BASE_LAYOUT", "基础层原格映射与悬崖覆盖数量不一致。");
    if (ground->hiddenTileCount) {
        std::size_t base = 0;
        for (std::size_t tile = 0; tile < tiles; ++tile) if (!ground->hiddenTiles[tile]) {
            if (ground->baseTiles[base++] != tile)
                return reject("WORLD_GROUND_BASE_LAYOUT", "基础层原格映射必须按原格顺序完整覆盖所有未隐藏格。");
        }
    }
    const auto layered = baseQuads + ground->overlayTiles.size();
    const auto quads = layered + ground->waterTiles.size();
    if (ground->vertices.size() != quads * 4 || ground->indices.size() != quads * 6 ||
        ground->vertices.size() > Render::TerrainGroundMeshLimits{}.maxVertices || ground->sourceWidth != terrain_->header.width ||
        ground->sourceHeight != terrain_->header.height)
        return reject("WORLD_GROUND_LAYOUT", "地表网格尺寸、顶点数或索引数与当前地形不一致，或已超出预算。");
    // 基础层通过完整原格或显式 baseTiles 映射，过渡层对应 overlayTiles，坐标必须与原始高度网格一致；
    // 水面对应 waterTiles，XY 一致、Z 为水面高度。
    for (std::size_t quad = 0; quad < quads; ++quad) {
        const auto tile = quad < baseQuads ? (ground->hiddenTileCount ? ground->baseTiles[quad] : quad)
            : quad < layered ? ground->overlayTiles[quad - baseQuads]
            : ground->waterTiles[quad - layered];
        if (tile >= tiles)
            return reject("WORLD_GROUND_TILE_RANGE", "地表过渡层或水面引用的地形格越界。");
        for (std::size_t corner = 0; corner < 4; ++corner) {
            const auto& p = terrain_->vertices[terrain_->tiles[tile].vertices[corner]].position;
            const auto& v = ground->vertices[quad * 4 + corner];
            if (v.x != p[0] || v.y != p[1] || (quad < layered ? v.z != p[2] : !std::isfinite(v.z)))
                return reject("WORLD_GROUND_POSITION", "地表顶点坐标与当前地形不一致，或水面高度无效。");
        }
    }
    // 分组只能重排整 quad，不能换对角线、遗漏或重复显示面；拾取仍共用原始高度网格。
    std::vector<bool> seen(quads);
    for (std::size_t i = 0; i < ground->indices.size(); i += 6) {
        const auto first = ground->indices[i];
        const auto quad = first / 4;
        if (first % 4 != 0 || quad >= quads || seen[quad])
            return reject("WORLD_GROUND_FACE_LAYOUT", "地表索引重复、越界或包含应由悬崖遮住的面。");
        const std::array<std::uint32_t, 6> expected{first, first + 1, first + 2, first + 1, first + 3, first + 2};
        if (!std::equal(expected.begin(), expected.end(), ground->indices.begin() + static_cast<std::ptrdiff_t>(i)))
            return reject("WORLD_GROUND_FACE_ORDER", "地表三角形与拾取网格的对角线不一致。");
        seen[quad] = true;
    }
    if (!std::all_of(seen.begin(), seen.end(), [](bool visible) { return visible; }))
        return reject("WORLD_GROUND_FACE_LAYOUT", "地表索引没有完整覆盖全部基础层、过渡层和水面。");
    if (sharedBlight) {
        const auto& limits = Render::TerrainGroundMeshLimits{};
        const auto& indices = ground->blightIndices;
        const auto& batches = ground->blightBatches;
        if (ground->budget.base.displayed != baseQuads || ground->indices.size() + indices.size() > limits.maxIndices
            || ground->batches.size() + batches.size() > limits.maxBatches || batches.size() > WAR3_RENDER_TERRAIN_BLIGHT_MAX_BATCHES)
            return reject("WORLD_GROUND_BLIGHT_LAYOUT", "荒芜与基础层的完整索引、批次或基础前缀身份无效。");
        if (indices.empty() != batches.empty() || indices.empty() != !ground->blightTexture || indices.size() % 6 != 0)
            return reject("WORLD_GROUND_BLIGHT_LAYOUT", "荒芜空帧必须清空全部数据，非空帧必须完整。");
        std::fill(seen.begin(), seen.end(), false);
        for (const auto& batch : ground->batches) {
            if (batch.firstIndex > ground->indices.size() || batch.indexCount > ground->indices.size() - batch.firstIndex
                || batch.firstIndex % 6 || batch.indexCount % 6)
                return reject("WORLD_GROUND_BLIGHT_BASE", "基础批次索引范围无效。");
            if (batch.alphaBlend || batch.translucent || batch.textureIndex >= ground->textures.size()) continue;
            for (std::size_t i = batch.firstIndex; i < batch.firstIndex + batch.indexCount; i += 6) {
                const auto quad = ground->indices[i] / 4;
                if (quad < baseQuads) seen[quad] = true;
            }
        }
        std::size_t requested = 0;
        for (std::size_t quad = 0; quad < baseQuads; ++quad) if (seen[quad]) {
            const auto tile = ground->hiddenTileCount ? ground->baseTiles[quad] : quad;
            const auto& corners = terrain_->tiles[tile].vertices;
            requested += Render::TerrainBlightCell(*terrain_, corners).has_value();
        }
        if (ground->budget.blight.requested != requested
            || (ground->blightTexture ? indices.size() / 6 != requested : ground->blightApproximationTiles != requested))
            return reject("WORLD_GROUND_BLIGHT_SOURCE", "荒芜请求数量必须绑定当前完整原格来源，不允许部分pass或陈旧标记。");
        std::array<bool, 32> cells{};
        std::size_t nextIndex = 0;
        for (const auto& batch : batches) {
            const auto& atlas = *ground->blightTexture;
            if (atlas.columns != 8 || atlas.rows != 4 || !atlas.image.Valid() || atlas.additionalMips.size() > 11 || atlas.image.height % 4
                || atlas.image.width != atlas.image.height / 4 * 8 || atlas.cells.size() != 32
                || batch.firstIndex != nextIndex || batch.indexCount == 0 || batch.indexCount % 6
                || batch.indexCount > indices.size() - nextIndex)
                return reject("WORLD_GROUND_BLIGHT_LAYOUT", "荒芜图集或连续 cell 批次无效。");
            bool canonical = false;
            std::size_t selectedCell = 0;
            for (std::size_t cell = 0; cell < 32; ++cell) {
                const auto uv = Render::ResolveTerrainAtlasCellUv(atlas.image.width, atlas.image.height, 8, 4,
                    static_cast<std::uint32_t>(cell % 8), static_cast<std::uint32_t>(cell / 8));
                if (uv && batch.uvLeft == uv->left && batch.uvRight == uv->right
                    && batch.uvTop == uv->top && batch.uvBottom == uv->bottom) {
                    if (cells[cell]) return reject("WORLD_GROUND_BLIGHT_CELL", "同一荒芜 cell 不能重复分批。");
                    cells[cell] = canonical = true; selectedCell = cell; break;
                }
            }
            if (!canonical) return reject("WORLD_GROUND_BLIGHT_CELL", "荒芜 UV 必须精确对应半 texel 内缩的原版 cell。");
            std::uint32_t previous = 0;
            for (std::size_t i = nextIndex; i < nextIndex + batch.indexCount; i += 6) {
                const auto first = indices[i], quad = first / 4;
                const std::array<std::uint32_t, 6> expected{first, first + 1, first + 2, first + 1, first + 3, first + 2};
                if (first % 4 || quad >= baseQuads || !seen[quad] || (i != nextIndex && first <= previous)
                    || !std::equal(expected.begin(), expected.end(), indices.begin() + static_cast<std::ptrdiff_t>(i)))
                    return reject("WORLD_GROUND_BLIGHT_FACE", "荒芜只能按原格稳定顺序引用一次不透明贴图基础面。");
                const auto tile = ground->hiddenTileCount ? ground->baseTiles[quad] : quad;
                const auto& corners = terrain_->tiles[tile].vertices;
                const auto coordinate = Render::TerrainBlightCell(*terrain_, corners);
                if (!coordinate || (*coordinate)[1] * 8 + (*coordinate)[0] != selectedCell)
                    return reject("WORLD_GROUND_BLIGHT_SOURCE", "荒芜cell必须匹配同一原格的当前mask与SW variation。");
                seen[quad] = false; previous = first;
            }
            nextIndex += batch.indexCount;
        }
        if (nextIndex != indices.size()) return reject("WORLD_GROUND_BLIGHT_LAYOUT", "荒芜批次没有完整覆盖索引。");
    }
    if (std::any_of(ground->textures.begin(), ground->textures.end(), [](const auto& p) {
        return !p || (p->columns != 4 && p->columns != 8) || !p->image.Valid() || p->additionalMips.size() > 11;
    })) return reject("WORLD_GROUND_TEXTURE", "地表图集尺寸、像素或 mip 层数不符合提交要求。");
    const auto previous = ground_;
    ground_ = std::move(ground);
    if (!SubmitMesh()) {
        ground_ = previous;
        return reject("WORLD_GROUND_PLUGIN_REJECTED", "渲染插件拒绝了地表贴图提交；保留此前地形，插件返回值见同次诊断。");
    }
    groundFailure_ = {};
    pressView_.reset(); ClearCoordinates(tr("地表视图更新中…"), true);
    return true;
}

bool WorldViewport::event(QEvent* event) {
    if (event->type() == QEvent::FocusOut || event->type() == QEvent::WindowDeactivate) {
        CancelTerrainStroke();
        CancelMove();
        pointerInside_ = false; dragButton_ = Qt::NoButton; dragging_ = false; pressView_.reset();
        hoverTimer_.stop(); ClearCoordinates(tr("悬停坐标已清除"));
    }
    if (event->type() == QEvent::ParentAboutToChange) DestroyRenderer();
    if (event->type() == QEvent::PlatformSurface &&
        static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
        DestroyRenderer();
    }
    const bool handled = QWidget::event(event);
    if (!destroying_ && event->type() == QEvent::WinIdChange)
        QTimer::singleShot(0, this, [this] { EnsureRenderer(); });
    if (event->type() == QEvent::DevicePixelRatioChange) ResizeRenderer();
    return handled;
}

void WorldViewport::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    EnsureRenderer();
    if (renderer_ && !failed_) ResizeRenderer();
}

void WorldViewport::hideEvent(QHideEvent* event) {
    CancelTerrainStroke();
    CancelMove();
    frameTimer_.stop(); hoverTimer_.stop(); dragButton_ = Qt::NoButton;
    dragging_ = false; pointerInside_ = false; pressView_.reset(); ClearCoordinates(tr("视口已隐藏，悬停坐标已清除"));
    QWidget::hideEvent(event);
}

void WorldViewport::ResizeRenderer() {
    pressView_.reset(); ClearCoordinates(tr("视口尺寸更新中，等待完成帧"), false, true);
    const auto pixels = PhysicalSize();
    if (pixels.width() > 4096 || pixels.height() > 4096) {
        frameTimer_.stop(); hoverTimer_.stop(); SetStatus(tr("视口物理尺寸超过 4096 × 4096，请缩小窗口"));
        ClearCoordinates(tr("物理视口尺寸超过上限，无法选取坐标"), true); return;
    }
    if (!renderer_) { EnsureRenderer(); return; }
    const auto result = api_->resize(renderer_, static_cast<std::uint32_t>(pixels.width()), static_cast<std::uint32_t>(pixels.height()));
    if (result != 0) {
        ReportPluginFailure("resize", result);
        frameTimer_.stop(); failed_ = true;
        SetStatus(tr("渲染窗口尺寸更新失败"));
        hoverTimer_.stop(); ClearCoordinates(tr("视口尺寸更新失败，无法选取坐标"), true);
    } else {
        if (CanRender() && !failed_) frameTimer_.start();
        RunLightingHook(); // 视口大小变了：取阴影地面高度的像素跟着变
    }
    ScheduleHover();
}

void WorldViewport::resizeEvent(QResizeEvent* event) { QWidget::resizeEvent(event); ResizeRenderer(); }

void WorldViewport::CheckClientSize() {
    // 交给渲染器的尺寸和窗口客户区连续 60 帧对不上（例如高 DPI 下取整不同）时，呈现会把画面拉伸到窗口大小，
    // 看起来变形。运行日志记一次，作者发回日志就能看到。
    if (clientMismatchReported_ || !testAttribute(Qt::WA_NativeWindow)) return;
    RECT client{};
    const auto pixels = PhysicalSize();
    if (!GetClientRect(reinterpret_cast<HWND>(winId()), &client)) return;
    const int width = client.right - client.left, height = client.bottom - client.top;
    if (width <= 0 || height <= 0 || (width == pixels.width() && height == pixels.height())) {
        clientMismatchFrames_ = 0;
        return;
    }
    if (++clientMismatchFrames_ < 60) return;
    clientMismatchReported_ = true;
    War3Map::RunLog::Warning("世界页", QStringLiteral("交给渲染器的尺寸 %1×%2 和窗口客户区 %3×%4 连续 60 帧不一致（缩放 %5），画面会被拉伸")
        .arg(pixels.width()).arg(pixels.height()).arg(width).arg(height).arg(devicePixelRatioF()).toStdString());
}

void WorldViewport::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton || event->button() == Qt::RightButton) {
        if (placing_ && event->button() == Qt::RightButton) {
            placing_ = false; emit PlacingCancelled(); event->accept(); return;
        }
        if (strokeActive_ && areaStroke_ && event->button() != dragButton_) { CancelTerrainStroke(); event->accept(); return; }
        setFocus();
        ++selectionGestureSerial_; selectionRetries_ = 0; lastPickSourceFailure_.clear();
        selectionBox_ = false;
        selectionModifiers_ = hoverModifiers_ = event->modifiers();
        ClearSelectionOutline();
        pressCameraSerial_ = cameraSerial_;
        dragButton_ = event->button(); mousePosition_ = pressPosition_ = hoverPosition_ = event->position();
        pointerInside_ = true; dragging_ = dragButton_ != Qt::LeftButton; pressView_.reset(); pressModelPolicy_.reset();
        hoverTimer_.stop(); ClearCoordinates(tr("拖动时暂停悬停坐标"), false, true);
        CancelMove();
        if (!dragging_) {
            const auto frame = ReadPickingFrame();
            if (frame.Succeeded()) {
                pressView_ = frame.value->identity; pressRevision_ = revision_; pressRoster_ = CurrentRosterIdentity();
                if (!Brushing() && !placing_ && !terrainBlockSelection_ && animationScene_) {
                    const auto policy = ReadModelPickPolicy();
                    if (!policy.Succeeded()) { ClearCoordinates(PickDiagnostic(policy.diagnostics)); event->accept(); return; }
                    pressModelPolicy_ = *policy.value;
                }
                if (dragButton_ == Qt::LeftButton && Brushing()) BeginStroke(pressPosition_);
                else if (!terrainBlockSelection_ && dragButton_ == Qt::LeftButton &&
                    !(event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)))
                    BeginMove(pressPosition_, *frame.value, event->modifiers().testFlag(Qt::AltModifier));
            } else {
                strokeWanted_ = brushHeld_ && dragButton_ == Qt::LeftButton;
                ClearCoordinates(PickDiagnostic(frame.diagnostics), false, placing_);
            }
        }
        event->accept(); return;
    }
    QWidget::mousePressEvent(event);
}

void WorldViewport::mouseMoveEvent(QMouseEvent* event) {
    pointerInside_ = true; hoverPosition_ = event->position(); hoverModifiers_ = event->modifiers();
    if (dragButton_ == Qt::NoButton || !(event->buttons() & dragButton_)) {
        CancelTerrainStroke();
        selectionBox_ = false;
        ClearSelectionOutline();
        dragButton_ = Qt::NoButton; dragging_ = false; pressView_.reset();
        if (event->buttons() == Qt::NoButton) {
            if (!terrain_ || terrainStride_ != 1 || !HasViewInfo()) {
                const auto frame = ReadPickingFrame();
                if (!frame.Succeeded()) ClearCoordinates(PickDiagnostic(frame.diagnostics));
            }
            ScheduleHover();
        } else { hoverTimer_.stop(); ClearCoordinates(tr("拖动时暂停悬停坐标"), false, true); }
        event->accept(); return;
    }
    if (strokeWanted_) BeginStroke(pressPosition_);
    if (strokeActive_) {
        mousePosition_ = event->position();
        ExtendStroke(event->position());
        event->accept(); return;
    }
    if (Brushing() && dragButton_ == Qt::LeftButton) { event->accept(); return; }
    if (!dragging_) {
        if (NearPress(event->position())) { event->accept(); return; }
        dragging_ = true;
        if (dragButton_ == Qt::LeftButton && !moving_ && !placing_ && !Brushing()
            && !selectionModifiers_.testFlag(Qt::AltModifier)) {
            selectionBox_ = true;
        } else pressView_.reset();
    }
    if (selectionBox_) {
        UpdateSelectionOutline(event->position());
        event->accept(); return;
    }
    if (moving_) {
        // 拖动选中对象：给出光标下的地面点；视图未完成时跳过本次，不改镜头。
        if (!moved_) {
            moved_ = true;
            if (rotating_) emit RotateStarted(pressGround_[0], pressGround_[1]);
            else emit MoveStarted(pressGround_[0], pressGround_[1]);
        }
        mousePosition_ = event->position();
        const auto frame = ReadPickingFrame();
        if (frame.Succeeded()) {
            const auto ground = PickAt(event->position(), *frame.value);
            if (ground.Succeeded() && ground.value->hit)
                if (rotating_) emit RotateDragged(ground.value->hit->position[0], ground.value->hit->position[1]);
                else emit MoveDragged(ground.value->hit->position[0], ground.value->hit->position[1]);
        }
        event->accept(); return;
    }
    const QPointF delta = event->position() - mousePosition_;
    mousePosition_ = event->position();
    const float dx = static_cast<float>(std::clamp(delta.x(), -10000.0, 10000.0));
    const float dy = static_cast<float>(std::clamp(delta.y(), -10000.0, 10000.0));
    // 原版 WE：Ctrl+右键拖动旋转视角；Alt+左键拖动空处同样旋转。其余右键/中键拖动为平移。
    const bool rotateCamera = dragButton_ == Qt::LeftButton
        || (dragButton_ == Qt::RightButton && selectionModifiers_.testFlag(Qt::ControlModifier));
    if (rotateCamera) {
        camera_.yawRadians = std::remainder(camera_.yawRadians - dx * 0.006f, 2.0f * std::numbers::pi_v<float>);
        camera_.pitchRadians = std::clamp(camera_.pitchRadians + dy * 0.006f, kMinimumPitch, kMaximumPitch);
    } else {
        const float scale = camera_.distance / static_cast<float>(std::max(height(), 1));
        const float sine = std::sin(camera_.yawRadians), cosine = std::cos(camera_.yawRadians);
        // 抓取式平移：地面跟着鼠标走。屏幕右方在地面上为 (−sin, cos)，屏幕下方为 (cos, sin)。
        camera_.targetX = std::clamp(camera_.targetX + (dx * sine - dy * cosine) * scale, -kMaximumCoordinate, kMaximumCoordinate);
        camera_.targetY = std::clamp(camera_.targetY + (-dx * cosine - dy * sine) * scale, -kMaximumCoordinate, kMaximumCoordinate);
    }
    SubmitCamera(); event->accept();
}

void WorldViewport::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == dragButton_) {
        hoverPosition_ = event->position();
        if (selectionBox_) {
            selectionBox_ = false;
            ClearSelectionOutline();
            if (terrainBlockSelection_) FinishTerrainBlockSelection(event->position());
            else FinishSelectionBox(event->position());
            dragButton_ = Qt::NoButton; dragging_ = false; pressView_.reset();
            ScheduleHover(); event->accept(); return;
        }
        if (strokeWanted_) BeginStroke(pressPosition_);
        strokeWanted_ = false;
        if (strokeActive_) {
            if (event->position() != strokeLastPickPixel_) ExtendStroke(event->position());
            strokeActive_ = false;
            strokeTerrain_.reset();
            emit TerrainStrokeFinished();
            dragButton_ = Qt::NoButton; dragging_ = false; pressView_.reset();
            ScheduleHover(); event->accept(); return;
        }
        if (moving_ && moved_) {
            const bool rotate = rotating_;
            rotating_ = false;
            moving_ = moved_ = false;
            if (rotate) emit RotateFinished();
            else emit MoveFinished();
            dragButton_ = Qt::NoButton; dragging_ = false; pressView_.reset();
            ScheduleHover(); event->accept(); return;
        }
        moving_ = rotating_ = false;
        if (dragButton_ == Qt::LeftButton && !Brushing() && !dragging_ && NearPress(event->position())) {
            if (terrainBlockSelection_) FinishTerrainBlockSelection(event->position());
            else if (placing_) FinishPlacement(event->position(), event->modifiers().testFlag(Qt::ControlModifier),
                selectionGestureSerial_, pressCameraSerial_, 0);
            else FinishClick(event->position(), event->modifiers());
        }
        dragButton_ = Qt::NoButton; dragging_ = false; pressView_.reset();
        ScheduleHover(); event->accept(); return;
    }
    QWidget::mouseReleaseEvent(event);
}

void WorldViewport::wheelEvent(QWheelEvent* event) {
    ++selectionGestureSerial_;
    pressView_.reset(); ClearCoordinates(tr("视图缩放中，等待完成帧"), false, true);
    const double steps = std::clamp(static_cast<double>(event->angleDelta().y()) / 120.0, -10.0, 10.0);
    camera_.distance = std::clamp(camera_.distance * static_cast<float>(std::exp(-steps * 0.15)), kMinimumDistance, kMaximumDistance);
    SubmitCamera(); event->accept();
}

void WorldViewport::leaveEvent(QEvent* event) {
    pointerInside_ = false; hoverTimer_.stop(); ClearCoordinates(tr("鼠标已离开地形视口"));
    QWidget::leaveEvent(event);
}

void WorldViewport::keyReleaseEvent(QKeyEvent* event) {
    if (placing_ && event->key() == Qt::Key_Control) {
        hoverModifiers_ &= ~Qt::ControlModifier; hoverView_.reset(); ScheduleHover();
    }
    QWidget::keyReleaseEvent(event);
}

} // namespace War3Map::Modules
