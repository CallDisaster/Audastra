#include "WorldViewport.h"
#include "WorldViewportInternals.h"
#include "WorldFrameRelease.h"
#include "War3MapCore/Feedback/RunLog.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

namespace War3Map::Modules {
namespace {
bool SameView(const Render::ViewFrameIdentity& first, const Render::ViewFrameIdentity& second) {
    return first.surfaceEpoch == second.surfaceEpoch && first.sceneEpoch == second.sceneEpoch && first.viewEpoch == second.viewEpoch;
}
bool SameView(const Render::ViewProjectionFrame& first, const Render::ViewProjectionFrame& second) {
    return SameView(first.identity, second.identity) && first.physicalWidth == second.physicalWidth &&
        first.physicalHeight == second.physicalHeight && first.rowMajorViewProjection == second.rowMajorViewProjection;
}
// 不比较场景编号：模型姿势/图层更新会推进它，但不改变镜头投影。
bool SameCamera(const Render::ViewProjectionFrame& first, const Render::ViewProjectionFrame& second) {
    return first.identity.surfaceEpoch == second.identity.surfaceEpoch && first.identity.viewEpoch == second.identity.viewEpoch
        && first.physicalWidth == second.physicalWidth && first.physicalHeight == second.physicalHeight
        && first.rowMajorViewProjection == second.rowMajorViewProjection;
}
// 完成指标确实画完、姿势上传有效（不论 Present 结果）。
bool DrawnMetric(const War3RenderFrameMetricsV2& metric) {
    constexpr auto drawn = WAR3_RENDER_FRAME_METRICS_DRAW_COMPLETED | WAR3_RENDER_FRAME_METRICS_UPLOAD_VALID;
    return metric.structSize >= sizeof(metric) && !metric.result && (metric.flags & drawn) == drawn;
}
// 点选可用的完成指标：画完且姿势上传有效。精确点选还要求 Present 成功且未遮挡；
// 只有CPU准备允许明确遮挡的非失败Present（且窗口已接上），未知非零状态、负HRESULT仍拒绝。
// 不能从准备计划推导方块已可见。
bool PickableMetric(const War3RenderFrameMetricsV2& metric, bool requireSuccessfulPresent) {
    const bool occluded = (metric.flags & WAR3_RENDER_FRAME_METRICS_PRESENT_OCCLUDED) != 0;
    const bool presentAccepted = requireSuccessfulPresent ? !metric.presentResult && !occluded
        : !metric.presentResult || (occluded && metric.presentResult >= 0);
    return DrawnMetric(metric) && presentAccepted
        && (requireSuccessfulPresent || (metric.flags & WAR3_RENDER_FRAME_METRICS_WINDOW_ATTACHED));
}
bool PickPending(const std::vector<Diagnostic>& diagnostics) {
    if (diagnostics.empty()) return false;
    const auto& code = diagnostics.front().code;
    return code == "WORLD_PICK_FRAME_PENDING" || code == "WORLD_MODEL_PICK_FRAME_PENDING"
        || code == "WORLD_MODEL_PICK_PRESENTATION_PENDING";
}
QString CoordinateText(const Render::TerrainPickHit& hit) {
    const auto coordinate = [](double value) { return QString::number(std::abs(value) < 0.005 ? 0 : value, 'f', 2); };
    return QObject::tr("X %1 · Y %2 · Z %3 · 格 (%4,%5)")
        .arg(coordinate(hit.position[0]), coordinate(hit.position[1]), coordinate(hit.position[2]))
        .arg(hit.tileX).arg(hit.tileY);
}
} // namespace

QString PickDiagnostic(const std::vector<Diagnostic>& diagnostics) {
    return diagnostics.empty() ? QObject::tr("无法取得地形坐标") : QString::fromUtf8(diagnostics.front().message);
}

void WorldViewport::SetCoordinateTexts(QString hover, QString selection) {
    if (hover == hoverText_ && selection == selectionText_) return;
    hoverText_ = std::move(hover); selectionText_ = std::move(selection);
    emit CoordinatesChanged(hoverText_, selectionText_);
}

void WorldViewport::ClearCoordinates(QString reason, bool clearSelection, bool preservePlacementPreview) {
    const bool hadHover = hoverCoordinate_.has_value();
    hoverCoordinate_.reset(); hoverView_.reset();
    // 精确坐标立即失效；预览可以等新回执时保留最后有效位置，不能把它当作新的点击落点。
    if (placing_ && !preservePlacementPreview && (hadHover || placementHoverActive_)) {
        placementHoverActive_ = false;
        emit PlacementHoverLost();
    }
    if (clearSelection) selectedCoordinate_.reset();
    SetCoordinateTexts(std::move(reason), clearSelection ? tr("未选择地形坐标") : selectionText_);
}

Result<Render::ViewProjectionFrame> WorldViewport::ReadPickingFrame() const {
    const auto fail = [](std::string code, std::string message) {
        return Result<Render::ViewProjectionFrame>::Failure("World", std::move(code), std::move(message));
    };
    if (!terrain_) return fail("WORLD_PICK_NO_TERRAIN", "尚未载入可选取的地形。");
    if (terrainStride_ != 1) return fail("WORLD_PICK_SIMPLIFIED", "当前为降采样预览，暂不可精确拾取地形坐标。");
    if (!renderer_ || failed_ || destroying_ || pickingSuspended_ || !CanRender()) return fail("WORLD_PICK_VIEW_UNAVAILABLE", "视口未就绪，无法选取地形坐标。");
    if (!HasViewInfo()) return fail("WORLD_PICK_UNSUPPORTED", "当前渲染插件缺少完成帧回执，暂不可拾取坐标。");
    War3RenderViewInfoV2 info{};
    info.structSize = sizeof(info);
    const auto status = api_->getViewInfo(renderer_, &info);
    if (status == 2) return fail("WORLD_PICK_FRAME_PENDING", "视图更新中，等待完成帧。");
    if (status != 0) {
        ReportPluginFailure("getViewInfo", status);
        return fail("WORLD_PICK_VIEW_FAILED", "无法取得当前视图回执，坐标选取已暂停。");
    }
    const auto size = PhysicalSize();
    if (info.structSize != sizeof(info) || info.documentRevision != revision_ || info.frameCount == 0 ||
        info.surfaceEpoch == 0 || info.sceneEpoch == 0 || info.viewEpoch == 0 ||
        info.width != static_cast<std::uint32_t>(size.width()) || info.height != static_cast<std::uint32_t>(size.height())) {
        return fail("WORLD_PICK_FRAME_STALE", "完成帧与当前地图或物理视口不匹配，坐标结果已丢弃。");
    }
    Render::ViewProjectionFrame frame;
    frame.identity = {info.surfaceEpoch, info.sceneEpoch, info.viewEpoch, info.frameCount};
    frame.physicalWidth = info.width; frame.physicalHeight = info.height;
    std::copy_n(info.viewProjection, frame.rowMajorViewProjection.size(), frame.rowMajorViewProjection.begin());
    return Result<Render::ViewProjectionFrame>::Success(frame);
}

Result<Render::TerrainPickResult> WorldViewport::PickAt(QPointF point, const Render::ViewProjectionFrame& frame,
    const MapData::TerrainGridSnapshot* fixedTerrain, bool cameraOnly) const {
    const auto ray = Render::MakeViewRayFromLogical(frame,
        {static_cast<std::uint32_t>(width()), static_cast<std::uint32_t>(height()), devicePixelRatioF()}, {point.x(), point.y()});
    if (!ray.Succeeded()) return {std::nullopt, ray.diagnostics};
    // 只对 stride=1、受上传预算限制的完整网格执行；50ms 合并且相同视图/鼠标点不重复计算。
    // 无地图 IO/GPU 等待/事件泵，GUI 线程上的有界计算期间不会借用异步 QObject。
    const auto picked = Render::PickTerrainHeightPreview(fixedTerrain ? *fixedTerrain : *terrain_,
        ray.value->ray, {ray.value->maxDistance, 8192});
    if (!picked.Succeeded()) return picked;
    const auto completed = ReadPickingFrame();
    if (!completed.Succeeded()) return {std::nullopt, completed.diagnostics};
    if (cameraOnly ? !SameCamera(frame, *completed.value) : !SameView(frame.identity, completed.value->identity)) {
        return Result<Render::TerrainPickResult>::Failure("World", "WORLD_PICK_FRAME_STALE", "视图已改变，坐标结果已丢弃。");
    }
    return picked;
}

std::optional<std::array<double, 3>> WorldViewport::PickSurfaceAt(QPointF point, const Render::ViewProjectionFrame& frame) const {
    if (!surfacePicker_) return std::nullopt;
    const auto ray = Render::MakeViewRayFromLogical(frame,
        {static_cast<std::uint32_t>(width()), static_cast<std::uint32_t>(height()), devicePixelRatioF()}, {point.x(), point.y()});
    if (!ray.Succeeded()) return std::nullopt;
    return surfacePicker_(ray.value->ray, ray.value->maxDistance);
}

bool WorldViewport::IsInstanceSelectable(std::uint32_t instance) const {
    if (!models_ || instance >= models_->instances.size() || instance >= models_->instanceRequests.size()) return false;
    const auto request = models_->instanceRequests[instance];
    return request != Render::kBakedInstance && IsRequestSelectable(request);
}

bool WorldViewport::IsRequestSelectable(std::uint32_t request) const {
    return (!instanceVisible_ || instanceVisible_(request)) && (!instanceSelectable_ || instanceSelectable_(request));
}

std::optional<std::uint32_t> WorldViewport::InstanceOfRequest(std::uint32_t request) const {
    if (!models_ || request == Render::kBakedInstance) return std::nullopt;
    const auto found = std::find(models_->instanceRequests.begin(), models_->instanceRequests.end(), request);
    if (found == models_->instanceRequests.end()) return std::nullopt;
    return static_cast<std::uint32_t>(found - models_->instanceRequests.begin());
}

std::optional<std::array<double, 3>> WorldViewport::ProjectInstanceCenter(std::uint32_t instance,
    const Render::ViewProjectionFrame& frame) const {
    if (!models_ || instance >= models_->instances.size()) return std::nullopt;
    return ProjectPlacementCenter(models_->instances[instance].transform, frame);
}

std::optional<std::array<double, 3>> WorldViewport::ProjectPlacementCenter(const float* t,
    const Render::ViewProjectionFrame& frame) const {
    // 选择以摆放的世界中心为准，不以可能很大的模型包围盒边缘判定框选。
    const auto& m = frame.rowMajorViewProjection;
    const double x = t[3], y = t[7], z = t[11];
    const double cx = x * m[0] + y * m[4] + z * m[8] + m[12];
    const double cy = x * m[1] + y * m[5] + z * m[9] + m[13];
    const double cz = x * m[2] + y * m[6] + z * m[10] + m[14];
    const double w = x * m[3] + y * m[7] + z * m[11] + m[15];
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz) || !std::isfinite(w)
        || !(w > 1e-6) || cz < 0 || cz > w || std::abs(cx) > w || std::abs(cy) > w) return std::nullopt;
    return std::array<double, 3>{(cx / w * 0.5 + 0.5) * width(), (0.5 - cy / w * 0.5) * height(), cz / w};
}

std::vector<std::pair<std::uint32_t, QPointF>> WorldViewport::ProjectedSelectableInstances(std::size_t limit) const {
    std::vector<std::pair<std::uint32_t, QPointF>> result;
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded() || !models_) return result;
    for (std::uint32_t index = 0; index < models_->instances.size() && result.size() < limit; ++index) {
        if (!IsInstanceSelectable(index)) continue;
        const auto center = ProjectInstanceCenter(index, *frame.value);
        if (center) result.emplace_back(index, QPointF((*center)[0], (*center)[1]));
    }
    return result;
}

std::optional<std::array<float, 3>> WorldViewport::SelectableInstancePosition(std::uint32_t instance) const {
    if (!IsInstanceSelectable(instance)) return std::nullopt;
    const auto* t = models_->instances[instance].transform;
    return std::array<float, 3>{t[3], t[7], t[11]};
}

Result<WorldViewport::ModelPickPolicy> WorldViewport::ReadModelPickPolicy() const try {
    using Output = Result<ModelPickPolicy>;
    if (!animationScene_)
        return Output::Failure("World", "WORLD_MODEL_PICK_BUDGET", "精确点选需要有界的当前动画场景。");
    ModelPickPolicy policy; policy.generation = animationScene_->generation; policy.sceneVersion = animationScene_->sceneVersion;
    policy.visible.reserve(animationScene_->specs.size()); policy.selectable.reserve(animationScene_->specs.size());
    for (std::uint32_t request = 0; request < animationScene_->specs.size(); ++request) {
        policy.visible.push_back(static_cast<std::uint8_t>(!instanceVisible_ || instanceVisible_(request)));
        policy.selectable.push_back(static_cast<std::uint8_t>(!instanceSelectable_ || instanceSelectable_(request)));
    }
    return Output::Success(std::move(policy));
} catch (...) {
    return Result<ModelPickPolicy>::Failure("World", "WORLD_MODEL_PICK_POLICY", "无法冻结当前显隐/锁定标志，点选已取消。");
}

Result<WorldViewport::CompletedModelPickFrame> WorldViewport::ReadCompletedModelPickFrame(bool forGeometryPick,
    bool requireSuccessfulPresent) const try {
    auto completed = ReadCompletedAnimationSource(false, requireSuccessfulPresent, forGeometryPick);
    if (!completed.Succeeded()) return completed;
    if (forGeometryPick) completed.value->picking = Render::AnimationPickingScene(*animationScene_, *completed.value->frame);
    return completed;
} catch (...) {
    return Result<CompletedModelPickFrame>::Failure("World", "WORLD_MODEL_PICK_OWNER_FAILED", "无法拥有实际完成帧的点选数据，未改用最新提交姿势。");
}

bool WorldViewport::HasPickFrameMetrics() const {
    return api_ && api_->apiVersion == WAR3_RENDER_PLUGIN_API_V2 &&
        api_->structSize >= offsetof(War3RenderPluginApiV2, getFrameMetrics) + sizeof(api_->getFrameMetrics) &&
        api_->getFrameMetrics && HasEditorVisibilitySupport();
}

// getEditorCompletedFrame只接受“最新提交已经完成”，持续播放时可能永远追不上。
// 完成指标环保留同次Draw/Present的不可变身份；仅查询最后四帧。
WorldViewport::RecentMetricsRead WorldViewport::ReadRecentFrameMetrics(RecentFrameMetrics& out, bool reportFailures) const {
    War3RenderFrameMetricsPageV2 page{}; page.structSize = sizeof(page);
    const auto indexResult = api_->getFrameMetrics(renderer_, 0, nullptr, 0, &page);
    if (indexResult != 0 && reportFailures) ReportPluginFailure("getFrameMetrics", indexResult);
    if (indexResult != 0 || page.structSize < sizeof(page)) return RecentMetricsRead::IndexFailed;
    out.latestFrame = page.latestFrame; out.count = 0;
    if (!page.latestFrame) return RecentMetricsRead::Ok;
    const auto afterFrame = page.latestFrame > out.records.size() ? page.latestFrame - out.records.size() : 0;
    const auto pageResult = api_->getFrameMetrics(renderer_, afterFrame, out.records.data(),
        static_cast<std::uint32_t>(out.records.size()), &page);
    if (pageResult != 0 && reportFailures) ReportPluginFailure("getFrameMetrics", pageResult);
    if (pageResult != 0 || page.structSize < sizeof(page) || page.count > out.records.size()) return RecentMetricsRead::PageFailed;
    out.count = page.count;
    return RecentMetricsRead::Ok;
}

void WorldViewport::RetireOldestAnimationPick() {
    auto retired = std::move(animationPickHistory_.front().frame);
    animationPickHistory_.pop_front();
    ReleaseAnimationFrameInBackground(std::move(retired));
}

// 屏幕上是最近一次成功呈现、未遮挡的完成帧（或更新的帧）；精确点选从新到旧取第一条可用且有历史的完成帧。
// 比屏幕上这一帧更旧的历史已不可能被点选选中，随新帧接收退回帧池，不必等三帧上限挤出；
// 显示中的帧与尚未画完的新帧都保留。最近四条都没有成功呈现（窗口被遮挡）时以最近画完的帧为准：
// 渲染端此后只画它或更新的内容，更旧的历史不会再有成功呈现的完成帧，指标环里也没有可用的那条。
// 读不到完成指标或找不到对应那一帧的历史时不裁剪；裁剪只是旁路，读失败不在接收帧途中发插件失败信号
// （点选读取照常上报）。
void WorldViewport::PruneAnimationPickHistory() {
    if (animationPickHistory_.size() < 2 || !renderer_ || failed_ || destroying_ || !HasPickFrameMetrics()) return;
    RecentFrameMetrics recent;
    if (ReadRecentFrameMetrics(recent, false) != RecentMetricsRead::Ok) return;
    const auto newest = [&](auto usable) -> const War3RenderFrameMetricsV2* {
        for (std::size_t i = recent.count; i > 0; --i)
            if (usable(recent.records[i - 1])) return &recent.records[i - 1];
        return nullptr;
    };
    const auto* anchor = newest([](const auto& metric) { return PickableMetric(metric, true); });
    if (!anchor) anchor = newest([](const auto& metric) { return DrawnMetric(metric); });
    if (!anchor) return;
    const auto& completed = anchor->completed;
    const auto shown = std::find_if(animationPickHistory_.rbegin(), animationPickHistory_.rend(), [&](const auto& owner) {
        return owner.frame && owner.rendererEpoch == measurementRendererEpoch_
            && owner.sceneVersion == completed.skin.sceneVersion && owner.contentVersion == completed.skin.contentVersion
            && owner.presentationRevision == completed.presentation.presentationRevision;
    });
    if (shown == animationPickHistory_.rend()) return;
    for (auto older = std::distance(shown, animationPickHistory_.rend()) - 1; older > 0; --older) RetireOldestAnimationPick();
}

std::string WorldViewport::ExplainPickSourceMiss(const RecentFrameMetrics& recent,
    const Render::ViewProjectionFrame& currentView, bool preparation, bool requireSuccessfulPresent) const {
    std::string why = std::string(preparation ? "占位准备历史" : "姿势历史") + "无匹配；完成帧";
    const War3RenderEditorCompletedFrameV2* comparable = nullptr;
    for (std::uint32_t i = 0; i < recent.count; ++i) {
        const auto& metric = recent.records[i]; const auto& c = metric.completed;
        why += " #" + std::to_string(c.view.frameCount) + "(内容" + std::to_string(c.skin.contentVersion)
            + " 显隐修订" + std::to_string(c.presentation.presentationRevision)
            + " 模型代次" + std::to_string(c.presentation.modelEpoch);
        if (!PickableMetric(metric, requireSuccessfulPresent)) {
            why += " 不可用 present=" + std::to_string(metric.presentResult) + " flags=" + std::to_string(metric.flags) + ")"; continue;
        }
        Render::ViewProjectionFrame view;
        view.identity = {c.view.surfaceEpoch, c.view.sceneEpoch, c.view.viewEpoch, c.view.frameCount};
        view.physicalWidth = c.view.width; view.physicalHeight = c.view.height;
        std::copy_n(c.view.viewProjection, view.rowMajorViewProjection.size(), view.rowMajorViewProjection.begin());
        if (!SameView(view, currentView)) { why += " 视图不同)"; continue; }
        if (c.view.documentRevision != revision_) { why += " 地图修订不同)"; continue; }
        why += " 可比)"; comparable = &c;
    }
    const auto describe = [&](const auto& history) {
        std::uint64_t contentMin = ~0ull, contentMax = 0, revisionMin = ~0ull, revisionMax = 0;
        for (const auto& h : history) {
            contentMin = std::min(contentMin, h.contentVersion); contentMax = std::max(contentMax, h.contentVersion);
            revisionMin = std::min(revisionMin, h.presentationRevision); revisionMax = std::max(revisionMax, h.presentationRevision);
        }
        why += "；保留 " + std::to_string(history.size()) + " 条";
        if (!history.empty()) why += "，内容 " + std::to_string(contentMin) + ".." + std::to_string(contentMax)
            + "，显隐修订 " + std::to_string(revisionMin) + ".." + std::to_string(revisionMax);
        if (!comparable) { why += "；没有可比的完成帧"; return; }
        const auto& c = *comparable;
        const AnimationCompletionIdentity* same = nullptr;
        for (const auto& h : history) if (h.contentVersion == c.skin.contentVersion) same = &h;
        if (!same) { why += "；没有与最新可比完成帧同内容版本(" + std::to_string(c.skin.contentVersion) + ")的历史"; return; }
        const auto& o = *same;
        const char* field = o.rendererEpoch != measurementRendererEpoch_ ? "渲染器代次"
            : o.policyRevision != pickPolicyRevision_ ? "点选策略修订"
            : o.sceneVersion != animationScene_->sceneVersion ? "场景版本"
            : o.documentRevision != animationScene_->documentRevision ? "地图修订"
            : o.presentation.modelEpoch != editorPresentationTarget_->modelEpoch ? "模型代次(对当前目标)"
            : o.presentation.modelEpoch != c.presentation.modelEpoch ? "模型代次(对回执)"
            : o.presentation.mode != c.presentation.mode ? "显隐模式"
            : o.presentation.sceneVersion != c.presentation.sceneVersion ? "显隐场景版本"
            : o.presentation.contentVersion != c.presentation.contentVersion ? "显隐内容版本"
            : o.presentationRevision != c.presentation.presentationRevision ? "显隐修订" : "无";
        why += "；同内容版本历史第一项不一致：" + std::string(field);
    };
    if (preparation) describe(bugPreparationHistory_); else describe(animationPickHistory_);
    return why;
}

Result<WorldViewport::CompletedModelPickFrame> WorldViewport::ReadCompletedAnimationSource(bool preparation,
    bool requireSuccessfulPresent, bool freezeGeometryPolicy) const try {
    using Output = Result<CompletedModelPickFrame>;
    const auto fail = [](const char* code, const char* message) { return Output::Failure("World", code, message); };
    if (!ModelPresentationCurrent())
        return fail("WORLD_MODEL_PICK_SOURCE_INVALID", "动画画面已冻结，只读；旧姿势不能用于当前点选。");
    if (!renderer_ || !CanRender() || failed_ || destroying_ || pickingSuspended_ || !animationScene_ || !animationFrame_)
        return fail("WORLD_MODEL_PICK_UNAVAILABLE", "当前没有可精确点选的动画场景。");
    if (!HasPickFrameMetrics())
        return fail("WORLD_MODEL_PICK_UNSUPPORTED", "当前插件缺少同帧姿势/显隐绘制回执，不能精确点选模型。");
    if (!editorPresentationTarget_ || editorVisibilityDirty_) {
        lastPickSourceFailure_ = !editorPresentationTarget_ ? "显隐目标未建立" : "编辑器显隐待呈现";
        return fail("WORLD_MODEL_PICK_PRESENTATION_PENDING", "编辑器显隐仍待呈现，点选已取消。");
    }
    const auto currentView = ReadPickingFrame();
    if (!currentView.Succeeded()) return {std::nullopt, currentView.diagnostics};
    auto policy = freezeGeometryPolicy ? ReadModelPickPolicy() : Result<ModelPickPolicy>::Success({});
    if (!policy.Succeeded()) return {std::nullopt, std::move(policy.diagnostics)};
    // 最后四条完成指标绑定拥有的CPU姿势。
    RecentFrameMetrics recent;
    const auto read = ReadRecentFrameMetrics(recent);
    if (read == RecentMetricsRead::IndexFailed)
        return fail("WORLD_MODEL_PICK_FRAME_FAILED", "无法读取完成帧索引，点选已取消。");
    if (!recent.latestFrame) {
        lastPickSourceFailure_ = "还没有任何完成帧";
        return fail("WORLD_MODEL_PICK_FRAME_PENDING", "等待首个实际完成的模型画面。");
    }
    if (read != RecentMetricsRead::Ok)
        return fail("WORLD_MODEL_PICK_FRAME_FAILED", "无法读取同次绘制完成身份，点选已取消。");
    const auto& metrics = recent.records;
    const AnimationCompletionIdentity* retained = nullptr;
    std::shared_ptr<const Render::AnimationFrame> ownedFrame;
    std::shared_ptr<const Services::WorldModelBugPlaceholderFrameSnapshot> ownedPreparation;
    const War3RenderEditorCompletedFrameV2* accepted = nullptr;
    const War3RenderFrameMetricsV2* acceptedMetric = nullptr;
    for (std::size_t i = recent.count; i > 0 && !retained; --i) {
        const auto& metric = metrics[i - 1]; const auto& candidate = metric.completed;
        if (!PickableMetric(metric, requireSuccessfulPresent)) continue;
        Render::ViewProjectionFrame candidateView;
        candidateView.identity = {candidate.view.surfaceEpoch, candidate.view.sceneEpoch, candidate.view.viewEpoch, candidate.view.frameCount};
        candidateView.physicalWidth = candidate.view.width; candidateView.physicalHeight = candidate.view.height;
        std::copy_n(candidate.view.viewProjection, candidateView.rowMajorViewProjection.size(), candidateView.rowMajorViewProjection.begin());
        if (!SameView(candidateView, *currentView.value) || candidate.view.documentRevision != revision_) continue;
        const auto matches = [&](const AnimationCompletionIdentity& owner) {
            return owner.rendererEpoch == measurementRendererEpoch_ && owner.policyRevision == pickPolicyRevision_
                && owner.sceneVersion == animationScene_->sceneVersion && owner.documentRevision == animationScene_->documentRevision
                && owner.contentVersion == candidate.skin.contentVersion
                && owner.presentation.modelEpoch == editorPresentationTarget_->modelEpoch
                && owner.presentation.modelEpoch == candidate.presentation.modelEpoch
                && owner.presentation.mode == candidate.presentation.mode
                && owner.presentation.sceneVersion == candidate.presentation.sceneVersion
                && owner.presentation.contentVersion == candidate.presentation.contentVersion
                && owner.presentationRevision == candidate.presentation.presentationRevision;
        };
        if (preparation) {
            for (auto history = bugPreparationHistory_.rbegin(); history != bugPreparationHistory_.rend(); ++history) {
                if (!history->snapshot || history->snapshot->sourceScene.lock() != animationScene_ || !matches(*history)) continue;
                retained = &*history; ownedPreparation = history->snapshot; break;
            }
        } else {
            for (auto history = animationPickHistory_.rbegin(); history != animationPickHistory_.rend(); ++history) {
                if (!history->frame || !matches(*history)) continue;
                retained = &*history; ownedFrame = history->frame; break;
            }
        }
        if (retained) { accepted = &candidate; acceptedMetric = &metric; }
    }
    if ((!retained || !accepted) && preparation && !bugPreparationFailure_.Succeeded())
        return {std::nullopt, bugPreparationFailure_.diagnostics};
    if (!retained || !accepted) {
        // 逐项说明只给待完成的手势用（放弃时写进运行日志）；占位准备等每帧调用的路径不拼字符串。
        if (pressView_ && selectionRetries_ > 0)
            lastPickSourceFailure_ = ExplainPickSourceMiss(recent, *currentView.value, preparation, requireSuccessfulPresent);
        // 最近几帧都画完了却没显示出来（Present 被遮挡或失败）：窗口被挡住、最小化或桌面不可见，说清楚而不是只说“还在等”。
        const bool nothingShown = recent.count && std::all_of(metrics.begin(), metrics.begin() + recent.count, [&](const auto& metric) {
            return DrawnMetric(metric) && !PickableMetric(metric, requireSuccessfulPresent)
                && ((metric.flags & WAR3_RENDER_FRAME_METRICS_PRESENT_OCCLUDED) || metric.presentResult);
        });
        if (nothingShown)
            return fail("WORLD_MODEL_PICK_FRAME_PENDING", "画面被遮挡或窗口不可见，最近几帧都没有显示出来。");
        return fail("WORLD_MODEL_PICK_FRAME_PENDING", "当前视图尚无拥有姿势与显隐的实际完成帧。");
    }
    const auto& completed = *accepted;
    const auto& view = completed.view; const auto& skin = completed.skin; const auto& presentation = completed.presentation;
    const auto& target = retained->presentation; const auto& frame = *retained; const auto size = PhysicalSize();
    const float cameraFields[]{completed.camera.targetX, completed.camera.targetY, completed.camera.targetZ,
        completed.camera.distance, completed.camera.yawRadians, completed.camera.pitchRadians};
    // 逐项核对并报告第一项不一致，便于定位；任何一项失败都不使用该回执。
    const char* mismatch = nullptr;
    const auto check = [&](bool ok, const char* name) { if (!ok && !mismatch) mismatch = name; };
    check(completed.structSize >= sizeof(completed) && view.structSize >= sizeof(view) && skin.structSize >= sizeof(skin) &&
        completed.camera.structSize >= sizeof(completed.camera) && presentation.structSize >= sizeof(presentation) && !presentation.reserved, "结构版本");
    check(view.frameCount && view.surfaceEpoch && view.sceneEpoch && view.viewEpoch, "视图代次");
    check(view.documentRevision == revision_, "视图地图修订");
    check(view.width == static_cast<std::uint32_t>(size.width()) && view.height == static_cast<std::uint32_t>(size.height()), "视口尺寸");
    check(skin.active == 1 && skin.result == 0, "姿势上传状态");
    check(skin.frameCount == view.frameCount, "姿势帧号");
    check(skin.sceneVersion == animationScene_->sceneVersion && skin.sceneVersion == frame.sceneVersion, "姿势场景版本");
    check(skin.contentVersion == frame.contentVersion, "姿势内容版本");
    // revision_ 是视口的地形显示计数，动画场景携带的是地图编辑修订：两者不是同一个编号，不能互相比较
    // （真实地图上二者几乎总不相等，点选因此从未成功）。场景随地图修订的失效由世界模块负责：
    // 修订变化时先 InvalidateAnimationPicking 再换场景；这里只核对帧与场景属于同一修订。
    check(frame.documentRevision == animationScene_->documentRevision, "动画地图修订");
    check(presentation.mode == target.mode && presentation.modelEpoch == target.modelEpoch, "显隐模式/模型代次");
    check(presentation.sceneVersion == skin.sceneVersion && presentation.contentVersion == skin.contentVersion, "显隐与姿势版本");
    check(target.sceneVersion == skin.sceneVersion && target.contentVersion == skin.contentVersion, "显隐目标版本");
    check(retained->presentationRevision && presentation.presentationRevision == retained->presentationRevision, "显隐修订");
    check(presentation.instanceCount == frame.instanceCount, "显隐实例数");
    check(presentation.particleDrawCount == retained->particleDrawCount, "显隐粒子批次数");
    check(presentation.visibleInstanceCount <= presentation.instanceCount && presentation.visibleParticleDrawCount <= presentation.particleDrawCount
        && presentation.drawCallCount <= 262144, "显隐计数范围");
    check(std::all_of(std::begin(view.viewProjection), std::end(view.viewProjection), [](float v) { return std::isfinite(v); }) &&
        std::all_of(std::begin(cameraFields), std::end(cameraFields), [](float v) { return std::isfinite(v); }), "视图矩阵");
    if (mismatch)
        return Output::Failure("World", "WORLD_MODEL_PICK_FRAME_STALE",
            std::string("绘制回执与当前目标不一致（") + mismatch + "）。");
    if (animationScene_->particlesEnabled && animationScene_->particleInstanceCount) {
        const auto& particle = completed.particles;
        if (particle.structSize < sizeof(particle) || particle.reserved || particle.sceneVersion != skin.sceneVersion ||
            particle.contentVersion != skin.contentVersion || particle.vertexCount != retained->particleVertexCount ||
            particle.drawCount != retained->particleDrawCount)
            return fail("WORLD_MODEL_PICK_FRAME_STALE", "粒子与模型不属于同一次绘制回执。");
    }
    CompletedModelPickFrame result;
    result.metric = *acceptedMetric;
    result.frame = std::move(ownedFrame); result.preparation = std::move(ownedPreparation);
    result.view.identity = {view.surfaceEpoch, view.sceneEpoch, view.viewEpoch, view.frameCount};
    result.view.physicalWidth = view.width; result.view.physicalHeight = view.height;
    std::copy_n(view.viewProjection, result.view.rowMajorViewProjection.size(), result.view.rowMajorViewProjection.begin());
    // 绑定使用动画场景自身的地图修订（不是视口地形显示计数 revision_），与 PickAnimatedModelInstances 的核对同一编号。
    result.visibility.binding = {animationScene_->documentRevision, animationScene_->generation, skin.sceneVersion, skin.contentVersion,
        presentation.modelEpoch, presentation.presentationRevision, result.view.identity};
    result.visibility.visible = std::move(policy.value->visible); result.visibility.selectable = std::move(policy.value->selectable);
    return Output::Success(std::move(result));
} catch (...) {
    return Result<CompletedModelPickFrame>::Failure("World", "WORLD_MODEL_PICK_OWNER_FAILED", "无法拥有实际完成帧的点选数据，未改用最新提交姿势。");
}

WorldViewport::RosterIdentity WorldViewport::CurrentRosterIdentity() const noexcept {
    if (animationScene_) return {animationScene_.get(), animationScene_->generation, animationScene_->sceneVersion};
    return {models_.get(), 0, 0};
}

Result<std::vector<std::uint32_t>> WorldViewport::BoxSelectedRequests(const QRectF& rectangle,
    const Render::ViewProjectionFrame& frame) const try {
    using Output = Result<std::vector<std::uint32_t>>;
    std::vector<std::uint32_t> requests;
    const auto inside = [&](const float* transform) {
        const auto center = ProjectPlacementCenter(transform, frame);
        return center && rectangle.contains(QPointF((*center)[0], (*center)[1]));
    };
    if (animationScene_) {
        // 名册是动画场景的全部来源请求，用每个请求自己的摆放矩阵（帧里的实例状态）；
        // 这一帧有没有可见几何、在不在视野里都不影响，烘焙网格不在名册里。
        if (!animationFrame_ || animationFrame_->states.size() != animationScene_->specs.size()
            || animationFrame_->sceneVersion != animationScene_->sceneVersion)
            return Output::Failure("World", "WORLD_BOX_ROSTER_STALE", "动画帧与当前场景名册不一致，本次框选已取消。");
        for (std::uint32_t request = 0; request < animationFrame_->states.size(); ++request)
            if (IsRequestSelectable(request) && inside(animationFrame_->states[request].transform.data())) requests.push_back(request);
        return Output::Success(std::move(requests));
    }
    if (!models_) return Output::Success(std::move(requests));
    for (std::uint32_t index = 0; index < models_->instances.size(); ++index)
        if (IsInstanceSelectable(index) && inside(models_->instances[index].transform))
            requests.push_back(models_->instanceRequests[index]);
    return Output::Success(std::move(requests));
} catch (const std::bad_alloc&) {
    return Result<std::vector<std::uint32_t>>::Failure("World", "WORLD_BOX_ALLOCATION", "框选结果内存不足，本次框选已取消。");
}

Result<std::vector<WorldViewport::PickedRequest>> WorldViewport::PickInstancesAt(QPointF point,
    const Render::ViewProjectionFrame& requestedView) const {
    using Output = Result<std::vector<PickedRequest>>;
    if (!models_) {
        if (!animationScene_) return Output::Success({});
        return Output::Failure("World", "WORLD_MODEL_PICK_UNAVAILABLE", "当前动画帧没有摆放映射。");
    }
    if (animationScene_ ? animationScene_->specs.empty() : std::all_of(models_->instanceRequests.begin(),
        models_->instanceRequests.end(), [](auto request) { return request == Render::kBakedInstance; })) return Output::Success({});
    const auto completed = ReadCompletedModelPickFrame();
    if (!completed.Succeeded()) return {std::nullopt, completed.diagnostics};
    const auto& pick = *completed.value;
    const auto policyRevision = pickPolicyRevision_;
    const auto rendererEpoch = measurementRendererEpoch_;
    const auto scene = animationScene_;
    if (!SameView(requestedView, pick.view) || (pressModelPolicy_ &&
        (pressModelPolicy_->generation != pick.visibility.binding.generation || pressModelPolicy_->sceneVersion != pick.visibility.binding.sceneVersion ||
        pressModelPolicy_->visible != pick.visibility.visible || pressModelPolicy_->selectable != pick.visibility.selectable)))
        return Output::Failure("World", "WORLD_MODEL_PICK_FRAME_STALE", "按下后相机、场景或显隐/锁定标志已改变，点选已取消。");
    const auto ray = Render::MakeViewRayFromLogical(pick.view,
        {static_cast<std::uint32_t>(width()), static_cast<std::uint32_t>(height()), devicePixelRatioF()}, {point.x(), point.y()});
    if (!ray.Succeeded()) return {std::nullopt, ray.diagnostics};
    Render::ModelPickLimits limits;
    if (animationScene_->specs.size() > std::numeric_limits<std::uint32_t>::max())
        return Output::Failure("World", "WORLD_MODEL_PICK_BUDGET", "实例请求编号无法由当前点选接口表达。");
    limits.maxInstances = static_cast<std::uint32_t>(animationScene_->specs.size());
    // 看不见的实例（本帧没有可见几何、或采样失败）按摆放中心的带上限盒排在最后；
    // 有坏模型占位的采样失败实例走占位点选，不在这里重复给边界级。
    limits.boundaryHits = true;
    auto visibility = pick.visibility;
    if (const auto owned = bugPlaceholderPicking_; owned && owned->plan && owned->plan->sourceScene == scene) {
        visibility.boundaryExcluded.assign(scene->specs.size(), 0);
        for (const auto& marker : owned->plan->markers)
            if (marker.request < visibility.boundaryExcluded.size()) visibility.boundaryExcluded[marker.request] = 1;
    }
    const auto queried = Render::PickAnimatedModelInstances(*scene, *pick.frame, visibility,
        pick.visibility.binding, ray.value->ray, ray.value->maxDistance, limits);
    if (!queried.Succeeded()) return {std::nullopt, queried.diagnostics};
    const auto afterView = ReadPickingFrame();
    if (!afterView.Succeeded()) return {std::nullopt, afterView.diagnostics};
    const auto afterPolicy = ReadModelPickPolicy();
    if (!afterPolicy.Succeeded()) return {std::nullopt, afterPolicy.diagnostics};
    // 查询拥有真正完成的姿势。异步重画下一姿势不使它失效；来源、模型槽、相机或策略改变则拒绝。
    if (!ModelPresentationCurrent() || scene != animationScene_ || rendererEpoch != measurementRendererEpoch_ ||
        policyRevision != pickPolicyRevision_ || editorVisibilityDirty_ || !editorPresentationTarget_ ||
        editorPresentationTarget_->modelEpoch != pick.visibility.binding.modelEpoch ||
        !SameView(*afterView.value, pick.view) || afterPolicy.value->visible != pick.visibility.visible ||
        afterPolicy.value->selectable != pick.visibility.selectable || queried.value->binding != pick.visibility.binding)
        return Output::Failure("World", "WORLD_MODEL_PICK_FRAME_STALE", "查询期间绘制帧或显隐/锁定已改变，本次结果已丢弃。");
    const auto& result = *queried.value;
    // 个别模型无法精确判定（坏资源、未知选择标志、预算）只影响那些模型：其余已证实的网格/碰撞命中照常使用，
    // 不能让一个坏模型使整张图都点不中。未命中时如实说明覆盖不完整，不冒称确定未命中。
    // 命中按来源请求交出：边界级和只有碰撞命中的姿势本来就不在当前帧点选表里，不经点选表下标转换。
    std::vector<PickedRequest> hits; hits.reserve(result.hits.size());
    for (const auto& hit : result.hits) {
        if ((hit.grade != 8 && hit.grade != 4 && hit.grade != 2) || hit.renderedInstance >= pick.frame->instances.size() ||
            hit.requestIndex >= scene->specs.size() || scene->specs[hit.requestIndex].identity != hit.identity)
            return Output::Failure("World", "WORLD_MODEL_PICK_IDENTITY", "精确命中的实例身份与当前请求不一致。");
        hits.push_back({hit.requestIndex, hit.distance, hit.grade});
    }
    const bool incomplete = result.budgetExceeded || !result.meshComplete || !result.collisionComplete;
    const bool empty = hits.empty();
    auto output = Output::Success(std::move(hits));
    if (incomplete && empty) output.diagnostics.push_back({DiagnosticSeverity::Info, "Render.Picking",
        "WORLD_MODEL_PICK_INCOMPLETE", "此处没有可证实的模型命中；部分模型无法精确判定（坏资源或预算）。", std::nullopt});
    if (result.hitsTruncated) output.diagnostics.push_back({DiagnosticSeverity::Info, "Render.Picking",
        "WORLD_MODEL_PICK_HITS_TRUNCATED", "重叠命中超过显示上限，只在返回的前 16 项之间轮换。", std::nullopt});
    return output;
}

Result<std::shared_ptr<const Services::WorldModelBugPlaceholderFrameSnapshot>> WorldViewport::ReadCompletedBugPlaceholderSnapshot(
    const std::shared_ptr<const Render::AnimatedModelScene>& expected) const {
    if (!expected || expected != animationScene_)
        return Result<std::shared_ptr<const Services::WorldModelBugPlaceholderFrameSnapshot>>::Failure("World.BugPlaceholder",
            "WORLD_BUG_PLACEHOLDER_SOURCE_STALE", "占位原始动画来源已改变。");
    auto completed = ReadCompletedAnimationSource(true, false);
    if (!completed.Succeeded()) return {std::nullopt, std::move(completed.diagnostics)};
    return Result<std::shared_ptr<const Services::WorldModelBugPlaceholderFrameSnapshot>>::Success(std::move(completed.value->preparation));
}

Result<std::optional<WorldViewport::BugPlaceholderPick>> WorldViewport::PickBugPlaceholderAt(QPointF point,
    const Render::ViewProjectionFrame& requestedView) const try {
    using Output = Result<std::optional<BugPlaceholderPick>>;
    const auto owned = bugPlaceholderPicking_;
    if (!owned) return Output::Success(std::nullopt);
    const auto stale = [] { return Output::Failure("World.BugPlaceholder", "WORLD_BUG_PLACEHOLDER_PICK_STALE",
        "方块来源、显隐、锁定或同次完成层已改变，本次点选已取消。"); };
    if (!owned->plan || !owned->scene || !owned->frame || !owned->live || !owned->flags || !owned->live()
        || owned->plan->sourceScene != animationScene_ || owned->rendererEpoch != measurementRendererEpoch_
        || modelLayerBridgeHandle_ != renderer_ || !HasModelLayerSupport()) return stale();
    const auto layer = modelLayerBridges_.find(owned->layer);
    if (layer == modelLayerBridges_.end() || layer->second.scene != owned->scene
        || !layer->second.renderer || layer->second.renderer->Target() != owned->frame) return stale();
    const auto layerRevision = layer->second.renderer->Revision();
    War3RenderModelLayersTargetV2 before{sizeof(before)};
    if (api_->getModelLayersTarget(renderer_, &before) != 0 || !before.parentModelEpoch || !before.layersRevision) return stale();
    const auto policyRevision = pickPolicyRevision_, rendererEpoch = measurementRendererEpoch_;
    const auto sourceScene = animationScene_;
    auto completed = ReadCompletedAnimationSource(true, true, true);
    if (!completed.Succeeded()) return {std::nullopt, std::move(completed.diagnostics)};
    if (!SameView(completed.value->view, requestedView)
        || before.parentModelEpoch != completed.value->visibility.binding.modelEpoch
        || (pressModelPolicy_ && (pressModelPolicy_->generation != completed.value->visibility.binding.generation
            || pressModelPolicy_->sceneVersion != completed.value->visibility.binding.sceneVersion
            || pressModelPolicy_->visible != completed.value->visibility.visible
            || pressModelPolicy_->selectable != completed.value->visibility.selectable))) return stale();
    // ReadPickingFrame只接收当前sceneEpoch实际完成的画面；共用完成来源门同时核
    // 同次Draw/Present成功及全层UPLOAD_VALID聚合。无需RGBA读回，也不将待上传目标当成完成。
    auto current = Services::PlanWorldModelBugPlaceholders(animationScene_, *completed.value->preparation,
        owned->plan->registry, owned->owners, owned->flags);
    if (!current.Succeeded() || current.value->binding != owned->plan->binding
        || current.value->markers != owned->plan->markers) return stale();
    const auto ray = Render::MakeViewRayFromLogical(completed.value->view,
        {static_cast<std::uint32_t>(width()), static_cast<std::uint32_t>(height()), devicePixelRatioF()}, {point.x(), point.y()});
    if (!ray.Succeeded()) return {std::nullopt, ray.diagnostics};
    Render::ModelPickVisibilitySnapshot masks;
    masks.binding = {owned->scene->documentRevision, owned->scene->generation, owned->scene->sceneVersion,
        owned->frame->contentVersion, before.parentModelEpoch, layerRevision, completed.value->view.identity};
    masks.visible.assign(owned->plan->markers.size(), 1);
    for (const auto& marker : owned->plan->markers) masks.selectable.push_back(marker.selectable ? 1 : 0);
    auto queried = Render::PickAnimatedModelInstances(*owned->scene, *owned->frame, masks, masks.binding,
        ray.value->ray, ray.value->maxDistance);
    if (!queried.Succeeded()) return {std::nullopt, std::move(queried.diagnostics)};
    War3RenderModelLayersTargetV2 after{sizeof(after)};
    const auto actual = ReadCompletedAnimationSource(true, true, true);
    if (!actual.Succeeded()) return {std::nullopt, actual.diagnostics};
    auto endPlan = Services::PlanWorldModelBugPlaceholders(animationScene_, *actual.value->preparation,
        owned->plan->registry, owned->owners, owned->flags);
    const bool live = owned->live();
    // 分类与live均为宿主回调；最后再读完整policy，不能只使用回调之前的快照。
    const auto afterPolicy = ReadModelPickPolicy();
    if (!afterPolicy.Succeeded()) return {std::nullopt, afterPolicy.diagnostics};
    const auto view = ReadPickingFrame();
    if (bugPlaceholderPicking_ != owned || !live || !view.Succeeded() || !SameView(*view.value, requestedView)
        || sourceScene != animationScene_ || rendererEpoch != measurementRendererEpoch_ || policyRevision != pickPolicyRevision_
        || actual.value->visibility.binding.generation != completed.value->visibility.binding.generation
        || actual.value->visibility.binding.sceneVersion != completed.value->visibility.binding.sceneVersion
        || actual.value->visibility.visible != completed.value->visibility.visible
        || actual.value->visibility.selectable != completed.value->visibility.selectable
        || afterPolicy.value->generation != completed.value->visibility.binding.generation
        || afterPolicy.value->sceneVersion != completed.value->visibility.binding.sceneVersion
        || afterPolicy.value->visible != completed.value->visibility.visible
        || afterPolicy.value->selectable != completed.value->visibility.selectable
        || api_->getModelLayersTarget(renderer_, &after) != 0 || before.parentModelEpoch != after.parentModelEpoch
        || before.layersRevision != after.layersRevision || before.layerCount != after.layerCount
        || !endPlan.Succeeded() || endPlan.value->binding != owned->plan->binding
        || endPlan.value->markers != owned->plan->markers) return stale();
    if (!Services::WorldModelBugLayerFrameQualified(before, after, completed.value->view, completed.value->metric)
        || !Services::WorldModelBugLayerFrameQualified(before, after, actual.value->view, actual.value->metric)) return stale();
    if (queried.value->hits.empty()) return Output::Success(std::nullopt);
    const auto& hit = queried.value->hits.front();
    if (hit.grade != 8 || hit.requestIndex >= owned->plan->markers.size()
        || hit.identity != owned->plan->markers[hit.requestIndex].identity) return stale();
    return Output::Success(BugPlaceholderPick{owned->plan->markers[hit.requestIndex].owner, hit.distance});
} catch (...) {
    return Result<std::optional<BugPlaceholderPick>>::Failure("World.BugPlaceholder", "WORLD_BUG_PLACEHOLDER_PICK_FAILED",
        "无法拥有当前方块点选数据，未使用原模型实例下标兜底。");
}

void WorldViewport::ScheduleHover() {
    const auto pixels = PhysicalSize();
    if (pointerInside_ && dragButton_ == Qt::NoButton && CanRender() && renderer_ && !failed_ && !destroying_ && !pickingSuspended_ &&
        pixels.width() <= 4096 && pixels.height() <= 4096 &&
        terrain_ && terrainStride_ == 1 && HasViewInfo()) {
        if (!hoverTimer_.isActive()) {
            // 第一次有效落点立即核对实际完成视图，后续移动仍按50ms合并。
            // 先启动周期以避免信号回调重复进入；没有完成帧时由原路径继续等待。
            hoverTimer_.start();
            if (placing_) UpdateHover();
        }
    } else hoverTimer_.stop();
}

void WorldViewport::UpdateHover() {
    if (!pointerInside_ || dragButton_ != Qt::NoButton || !CanRender() || failed_ || destroying_ || pickingSuspended_) {
        hoverTimer_.stop(); ClearCoordinates(tr("悬停坐标已清除")); return;
    }
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded()) {
        const bool pending = !frame.diagnostics.empty() && frame.diagnostics.front().code == "WORLD_PICK_FRAME_PENDING";
        ClearCoordinates(PickDiagnostic(frame.diagnostics), !pending, pending); return;
    }
    if (hoverView_ && SameView(*hoverView_, frame.value->identity) && sampledPosition_ == hoverPosition_) return;
    if (brushMode_ && surfacePicker_) {
        if (const auto surface = PickSurfaceAt(hoverPosition_, *frame.value)) emit SurfaceHovered((*surface)[0], (*surface)[1], (*surface)[2]);
        else emit SurfaceHoverLost();
    }
    const auto picked = PickAt(hoverPosition_, *frame.value, nullptr, placing_);
    if (!picked.Succeeded()) {
        ClearCoordinates(PickDiagnostic(picked.diagnostics), true); return;
    }
    hoverCoordinate_ = picked.value->hit;
    hoverView_ = frame.value->identity; sampledPosition_ = hoverPosition_;
    SetCoordinateTexts(hoverCoordinate_ ? tr("悬停：%1").arg(CoordinateText(*hoverCoordinate_)) : tr("鼠标处未命中地形"), selectionText_);
    if (placing_) {
        placementHoverActive_ = hoverCoordinate_.has_value();
        if (hoverCoordinate_) emit PlacementHovered(hoverCoordinate_->position[0],
            hoverCoordinate_->position[1], hoverCoordinate_->position[2],
            hoverModifiers_.testFlag(Qt::ControlModifier));
        else emit PlacementHoverLost();
    }
}

bool WorldViewport::DeferSelection(QPointF point, Qt::KeyboardModifiers modifiers, bool box) {
    if (!pressView_ || selectionRetries_ >= kSelectionRetryLimit || placing_ || brushMode_) return false;
    ++selectionRetries_;
    const auto serial = selectionGestureSerial_, revision = pressRevision_;
    const auto view = pressView_; const auto policy = pressModelPolicy_; const auto anchor = pressPosition_;
    const auto roster = pressRoster_;
    QTimer::singleShot(16, this, [this, serial, revision, view, policy, anchor, roster, point, modifiers, box] {
        if (serial != selectionGestureSerial_ || destroying_) return; // 新手势自己写提示；正在销毁不再动界面
        // 同一手势等到一半条件变了：写明没选中及原因，提示不能停在“等待……”。
        QString why;
        if (revision != revision_) why = tr("视图已更新");
        else if (!isVisible()) why = tr("窗口不可见");
        else if (pickingSuspended_) why = tr("点选已暂停");
        else if (failed_) why = tr("渲染失败");
        else if (dragButton_ != Qt::NoButton) why = tr("又按下了鼠标");
        else if (placing_ || brushMode_) why = tr("已切换到摆放或笔刷");
        if (!why.isEmpty()) {
            War3Map::RunLog::Info("世界点选", std::string("延迟选取中止（") + (box ? "框选" : "单击") + "）：" + why.toStdString());
            ReportSelectionDropped(box, why);
            return;
        }
        // 只重试同一手势；新相机/来源/显隐仍由完成帧核对拒绝，不混用旧姿势。
        const auto oldView = pressView_; const auto oldPolicy = pressModelPolicy_;
        const auto oldAnchor = pressPosition_; const auto oldModifiers = selectionModifiers_; const auto oldRoster = pressRoster_;
        pressView_ = view; pressRevision_ = revision; pressModelPolicy_ = policy; pressRoster_ = roster;
        pressPosition_ = anchor; selectionModifiers_ = modifiers;
        if (box) FinishSelectionBox(point); else FinishClick(point, modifiers);
        pressView_ = oldView; pressModelPolicy_ = oldPolicy; pressPosition_ = oldAnchor; pressRoster_ = oldRoster;
        selectionModifiers_ = oldModifiers;
    });
    ClearCoordinates(tr("等待当前姿势完成绘制后选取…"));
    return true;
}

bool WorldViewport::DeferOrGiveUpSelection(QPointF point, Qt::KeyboardModifiers modifiers, bool box,
    const std::vector<Diagnostic>& diagnostics) {
    if (DeferSelection(point, modifiers, box)) return true;
    if (!pressView_ || selectionRetries_ < kSelectionRetryLimit || placing_ || brushMode_) return false;
    const auto reason = PickDiagnostic(diagnostics);
    War3Map::RunLog::Info("世界点选", std::string("延迟选取放弃（") + (box ? "框选" : "单击") + "）：已重试 "
        + std::to_string(selectionRetries_) + " 次；" + reason.toStdString() + "；最后一次完成帧核对：" + lastPickSourceFailure_);
    ReportSelectionDropped(box, reason);
    return true;
}

void WorldViewport::ReportSelectionDropped(bool box, const QString& reason) {
    // 放弃写在选取提示（状态栏）里：悬停提示随鼠标和新帧刷新，会马上被盖掉；还停在“等待……”的悬停提示一并清掉。
    selectedCoordinate_.reset();
    const auto hover = hoverText_ == tr("等待当前姿势完成绘制后选取…") ? QString() : hoverText_;
    SetCoordinateTexts(hover, (box ? tr("这次框选没有选中：%1") : tr("这次单击没有选中：%1")).arg(reason));
}

void WorldViewport::FinishPlacement(QPointF point, bool snap, std::uint64_t serial, std::uint64_t cameraSerial,
    unsigned attempt) {
    if (serial != selectionGestureSerial_ || !placing_ || destroying_) return;
    if (cameraSerial != cameraSerial_) {
        ClearCoordinates(tr("按下后镜头已改变，本次摆放已取消"), false, true); return;
    }
    // 预览模型和动作在持续出帧，读取可能正处于“等待完成帧”；同一单击短暂重试，不让作者反复点。
    const auto retry = [&](const std::vector<Diagnostic>& diagnostics) {
        if (PickPending(diagnostics) && attempt < 60) {
            QTimer::singleShot(16, this, [this, point, snap, serial, cameraSerial, attempt] {
                if (dragButton_ == Qt::NoButton) FinishPlacement(point, snap, serial, cameraSerial, attempt + 1);
            });
            return;
        }
        ClearCoordinates(PickDiagnostic(diagnostics), false, true);
    };
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded()) { retry(frame.diagnostics); return; }
    const auto ground = PickAt(point, *frame.value, nullptr, true);
    if (!ground.Succeeded()) { retry(ground.diagnostics); return; }
    if (!ground.value->hit) { ClearCoordinates(tr("鼠标处未命中地形"), false, true); return; }
    emit PlaceRequested(ground.value->hit->position[0], ground.value->hit->position[1], snap);
}

void WorldViewport::FinishClick(QPointF point, Qt::KeyboardModifiers modifiers) {
    if (!pressView_ || pressRevision_ != revision_) {
        const auto available = ReadPickingFrame();
        ClearCoordinates(available.Succeeded() ? tr("视图已改变，请再次单击") : PickDiagnostic(available.diagnostics)); return;
    }
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded()) {
        if (PickPending(frame.diagnostics) && DeferOrGiveUpSelection(point, modifiers, false, frame.diagnostics)) return;
        ClearCoordinates(PickDiagnostic(frame.diagnostics), true); return;
    }
    if (!SameView(*pressView_, frame.value->identity)) {
        ClearCoordinates(tr("按下后视图已改变，本次坐标选择已取消")); return;
    }
    const auto picked = PickAt(point, *frame.value);
    if (!picked.Succeeded()) { ClearCoordinates(PickDiagnostic(picked.diagnostics), true); return; }
    // 摆放点选：同一位置再次单击时在重叠的实例间轮换。
    // 地面查询先完成；模型查询最后核对 release 的同帧身份，不将旧按下姿势拼接到新相机。
    const auto hits = PickInstancesAt(point, *frame.value);
    // 占位拥有独立的完成来源和三角形；普通几何history超预算不能挡住其严格命中。
    // 普通查询失败仍是未知，不能折成空命中；两边都有结果时继续比较距离。
    const auto bug = PickBugPlaceholderAt(point, *frame.value);
    if (!bug.Succeeded()) {
        if (PickPending(bug.diagnostics) && DeferOrGiveUpSelection(point, modifiers, false, bug.diagnostics)) return;
        ClearCoordinates(PickDiagnostic(bug.diagnostics), true); return;
    }
    if (!hits.Succeeded() && !*bug.value) {
        if (PickPending(hits.diagnostics) && DeferOrGiveUpSelection(point, modifiers, false, hits.diagnostics)) return;
        ClearCoordinates(PickDiagnostic(hits.diagnostics), true); return;
    }
    // 原地再次单击时在重叠的命中间轮换，坏模型占位也在其中：占位被点中后原地再点轮到普通命中，普通命中轮完再回到占位。
    // 这样站在占位方块里的单位也点得到。
    const auto again = point - lastClickPoint_;
    const bool sameSpot = std::abs(again.x()) + std::abs(again.y()) < 3;
    const bool afterBug = sameSpot && lastClickWasBugPlaceholder_;
    const auto anchor = selectedRequest_ ? selectedRequest_ : clickCycleAnchor_;
    // 占位方块是严格命中，排在边界级（看不见的实例）前面：只和最前面的三角形/碰撞命中比距离。
    const auto strict = hits.Succeeded() ? std::find_if(hits.value->begin(), hits.value->end(),
        [](const auto& hit) { return hit.grade != 2; }) : std::vector<PickedRequest>::const_iterator{};
    bool chooseBug = false;
    if (*bug.value && (!hits.Succeeded() || strict == hits.value->cend() || (*bug.value)->distance <= strict->distance)) {
        if (!hits.Succeeded() || hits.value->empty() || !sameSpot) chooseBug = true;
        else if (!afterBug) {
            const auto current = anchor ? std::find_if(hits.value->begin(), hits.value->end(),
                [&](const auto& hit) { return hit.request == *anchor; }) : hits.value->end();
            chooseBug = current == hits.value->end() || current + 1 == hits.value->end();
        }
    }
    if (chooseBug) {
        selectedCoordinate_ = picked.value->hit;
        lastClickPoint_ = point; lastClickWasBugPlaceholder_ = true;
        auto selection = tr("命中：模型无法绘制的绿色占位方块；原地再点轮到重叠的其他对象，真实原因见模型诊断。");
        if (!hits.Succeeded()) selection += QStringLiteral(" · ") + PickDiagnostic(hits.diagnostics);
        SetCoordinateTexts(hoverText_, std::move(selection));
        const auto owner = (*bug.value)->owner; // signal回调可重建视口，不借用绑定内存。
        emit BugPlaceholderClicked(owner, static_cast<int>(modifiers)); return;
    }
    lastClickWasBugPlaceholder_ = false;
    int chosen = -1;
    if (!hits.value->empty()) {
        std::size_t next = 0;
        if (anchor && sameSpot && !afterBug) {
            const auto current = std::find_if(hits.value->begin(), hits.value->end(), [&](const auto& hit) { return hit.request == *anchor; });
            if (current != hits.value->end()) next = static_cast<std::size_t>(current - hits.value->begin() + 1) % hits.value->size();
        }
        chosen = static_cast<int>((*hits.value)[next].request);
    }
    lastClickPoint_ = point;
    selectedCoordinate_ = picked.value->hit;
    auto selection = selectedCoordinate_ ? tr("已选：%1").arg(CoordinateText(*selectedCoordinate_)) : tr("未选择地形坐标");
    if (!hits.diagnostics.empty()) selection += QStringLiteral(" · ") + PickDiagnostic(hits.diagnostics);
    SetCoordinateTexts(hoverText_, std::move(selection));
    if (chosen >= 0) emit RequestClicked(chosen, static_cast<int>(modifiers));
    else if (selectedCoordinate_)
        emit GroundClicked(selectedCoordinate_->position[0], selectedCoordinate_->position[1], static_cast<int>(modifiers));
    else emit RequestClicked(-1, static_cast<int>(modifiers));
}

void WorldViewport::FinishSelectionBox(QPointF point) {
    if (!pressView_ || pressRevision_ != revision_ || !models_) return;
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded()) {
        if (PickPending(frame.diagnostics)) (void)DeferOrGiveUpSelection(point, selectionModifiers_, true, frame.diagnostics);
        return;
    }
    if (!SameView(*pressView_, frame.value->identity)) {
        ClearCoordinates(tr("按下后视图已改变，本次框选已取消")); return;
    }
    if (pressRoster_ != CurrentRosterIdentity()) {
        ClearCoordinates(tr("按下后场景已重建，本次框选已取消")); return;
    }
    // 框选按摆放中心的屏幕投影判定（与原版一致），只依赖当前完成帧的视图矩阵与显隐/锁定标志；
    // 不要求动画姿势回执，动画失败或静态回退时同样可用。名册不随逐帧可见性变。
    const QRectF rectangle = QRectF(pressPosition_, point).normalized();
    const auto requests = BoxSelectedRequests(rectangle, *frame.value);
    if (!requests.Succeeded()) { ClearCoordinates(PickDiagnostic(requests.diagnostics)); return; }
    QVector<int> selected; selected.reserve(static_cast<qsizetype>(requests.value->size()));
    for (const auto request : *requests.value) selected.push_back(static_cast<int>(request));
    emit RequestsBoxSelected(selected, static_cast<int>(selectionModifiers_));
}

void WorldViewport::FinishTerrainBlockSelection(QPointF point) {
    if (!terrainBlockSelection_ || !pressView_ || pressRevision_ != revision_ || pressCameraSerial_ != cameraSerial_) return;
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded() || !SameView(*pressView_, frame.value->identity)) {
        ClearCoordinates(tr("地面完成帧已变化，本次地形选区已取消")); return;
    }
    const auto start = PickAt(pressPosition_, *frame.value, nullptr, true);
    const auto finish = PickAt(point, *frame.value, nullptr, true);
    if (!start.Succeeded() || !finish.Succeeded() || !start.value->hit || !finish.value->hit) {
        ClearCoordinates(tr("选区两个端点都必须命中已显示的地面")); return;
    }
    emit TerrainBlockSelected(start.value->hit->position[0], start.value->hit->position[1],
        finish.value->hit->position[0], finish.value->hit->position[1]);
}

} // namespace War3Map::Modules
