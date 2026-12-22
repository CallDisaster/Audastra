#include "WorldViewport.h"
#include "WorldViewportInternals.h"

#include "War3MapCore/Render/GameProjection.h"
#include "War3MapCore/Render/RenderPluginStatus.h"


#include <QScopeGuard>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <new>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace War3Map::Modules {
namespace {
bool ValidCamera(const War3RenderCameraV2& camera) {
    const auto coordinate = [](float value) { return std::isfinite(value) && std::abs(value) <= kMaximumCoordinate; };
    return camera.structSize == sizeof(camera) && coordinate(camera.targetX) && coordinate(camera.targetY) &&
        coordinate(camera.targetZ) && coordinate(camera.yawRadians) && std::isfinite(camera.distance) &&
        camera.distance >= kMinimumDistance && camera.distance <= kMaximumDistance &&
        std::isfinite(camera.pitchRadians) && camera.pitchRadians >= kMinimumPitch && camera.pitchRadians <= kMaximumPitch;
}
bool SameCamera(const War3RenderCameraV2& first, const War3RenderCameraV2& second) {
    return first.targetX == second.targetX && first.targetY == second.targetY && first.targetZ == second.targetZ &&
        first.distance == second.distance && first.yawRadians == second.yawRadians && first.pitchRadians == second.pitchRadians;
}
// 游戏默认镜头（1.27a）：FIELD_OF_VIEW 70°、近 100、远 5000、距离 1650。近裁剪面按 W1 实测（比约 100 更近的网格不画），
// 16 是后来补丁 Blizzard.j 的默认值，1.27a 没有 NEARZ 字段。视场与宽高比按游戏投影（Render/GameProjection.h）。
constexpr double kGameFieldOfViewDegrees = 70;
constexpr double kGameNearZ = 100, kGameFarZ = 5000;
constexpr float kGameDistance = 1650;
constexpr War3RenderCameraProjectionV2 kDefaultProjection{sizeof(War3RenderCameraProjectionV2), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
bool SameProjection(const War3RenderCameraProjectionV2& first, const War3RenderCameraProjectionV2& second) {
    return first.mode == second.mode && first.verticalFovRadians == second.verticalFovRadians && first.aspect == second.aspect
        && first.nearZ == second.nearZ && first.farZ == second.farZ;
}
bool SameParticleFrame(const War3RenderParticleStatusV2& particles, const Render::AnimationFrame& frame,
    const War3RenderCameraV2& camera) {
    const auto actualCamera = Render::AnimationWorldCamera(camera);
    return particles.structSize >= sizeof(particles) && !particles.reserved && particles.dynamicUploadCount
        && particles.sceneVersion == frame.sceneVersion && particles.contentVersion == frame.contentVersion
        && particles.vertexCount == frame.particleVertices.size() && particles.drawCount == frame.particleDraws.size()
        && frame.worldCamera && frame.worldCamera->eye == actualCamera.eye && frame.worldCamera->up == actualCamera.up;
}
} // namespace

War3RenderCameraProjectionV2 WorldViewport::DesiredProjection() const {
    if (!gameProjection_) {
        // 光照提供者要求了最小近裁剪面（WarVK 光照开着时跟镜头距离走）：近裁剪面取它；视场、宽高比与远裁剪面同旧投影。
        // 没有要求时仍是旧投影。
        if (!(minNearClip_ > 0)) return kDefaultProjection;
        return {sizeof(War3RenderCameraProjectionV2), WAR3_RENDER_PROJECTION_PERSPECTIVE,
            static_cast<float>(std::numbers::pi / 4.0), 0.0f, minNearClip_, 1000000.0f};
    }
    double nearZ = kGameNearZ, farZ = kGameFarZ;
    if (gameClipPlanes_) { nearZ = (*gameClipPlanes_)[0]; farZ = (*gameClipPlanes_)[1]; }
    // 游戏距离内用游戏的远裁剪面，画面与游戏一致；拉得更远时远裁剪面跟着延长，地图仍看得见。
    farZ = std::min(std::max(farZ, 2.0 * static_cast<double>(camera_.distance)), 1.0e7);
    War3RenderCameraProjectionV2 projection{sizeof(projection), WAR3_RENDER_PROJECTION_PERSPECTIVE,
        static_cast<float>(Render::GameVerticalFovRadians(kGameFieldOfViewDegrees)), static_cast<float>(Render::kGameProjectionAspect),
        static_cast<float>(nearZ), static_cast<float>(farZ)};
    if (!(projection.nearZ < projection.farZ)) projection.nearZ = static_cast<float>(kGameNearZ);
    return projection;
}

std::uint32_t WorldViewport::ViewportLightingCapabilities() const {
    if (!renderer_ || !api_ || api_->structSize < offsetof(War3RenderPluginApiV2, setCameraProjection) + sizeof(api_->setCameraProjection)
        || !api_->getViewportLightingCapabilities || !api_->setCameraProjection) return 0;
    std::uint32_t flags = 0;
    return api_->getViewportLightingCapabilities(renderer_, &flags) == 0 ? flags : 0u;
}

bool WorldViewport::HasViewportProjection() const {
    return (ViewportLightingCapabilities() & WAR3_RENDER_VIEWPORT_CAP_PROJECTION) != 0;
}

bool WorldViewport::HasTerrainGridUnlitSupport() const {
    return (ViewportLightingCapabilities() & WAR3_RENDER_VIEWPORT_CAP_TERRAIN_GRID_UNLIT) != 0;
}

// 不含烘焙光照的地表只在设了光照覆盖（WarVK 光照预览）且插件支持时按格式 2 提交，由插件按场景光照逐顶点打光；
// 其余照旧按格式 1（地图读不出昼夜模型时常规地表本来就不含光照，预览关着时不能因此改变画面）。完成帧核对用同一规则。
std::uint32_t WorldViewport::GridFormatFor(const Render::TerrainGroundMesh& ground) const {
    return !ground.lit && lightingOverride_ && HasTerrainGridUnlitSupport()
        ? WAR3_RENDER_TERRAIN_GRID_FETCH_UNLIT_V2 : WAR3_RENDER_TERRAIN_GRID_FETCH_V1;
}

void WorldViewport::SubmitProjection() {
    if (!renderer_) return;
    const auto desired = DesiredProjection();
    if (SameProjection(desired, appliedProjection_) || !HasViewportProjection()) return;
    const auto result = api_->setCameraProjection(renderer_, &desired);
    if (result != 0) { ReportPluginFailure("setCameraProjection", result); return; }
    appliedProjection_ = desired;
}

bool WorldViewport::HasSunShadowSupport() const {
    return renderer_ && api_
        && api_->structSize >= offsetof(War3RenderPluginApiV2, getSunShadowStatus) + sizeof(api_->getSunShadowStatus)
        && api_->setSunShadows && api_->getSunShadowStatus
        && (ViewportLightingCapabilities() & WAR3_RENDER_VIEWPORT_CAP_SUN_SHADOWS) != 0;
}

bool WorldViewport::HasTerrainLightSupport() const {
    return renderer_ && api_
        && api_->structSize >= offsetof(War3RenderPluginApiV2, setTerrainLight) + sizeof(api_->setTerrainLight)
        && api_->setTerrainLight && (ViewportLightingCapabilities() & WAR3_RENDER_VIEWPORT_CAP_TERRAIN_LIGHT) != 0;
}

bool WorldViewport::SetTerrainLight(std::optional<War3RenderTerrainLightV2> light) {
    terrainLight_ = std::move(light);
    if (!renderer_) return true; // 渲染器建好后提交
    return SubmitTerrainLight();
}

bool WorldViewport::SubmitTerrainLight() {
    if (!renderer_ || (!terrainLight_ && !appliedTerrainLight_)) return true;
    if (!HasTerrainLightSupport()) { appliedTerrainLight_.reset(); return !terrainLight_; }
    if (terrainLight_.has_value() == appliedTerrainLight_.has_value()
        && (!terrainLight_ || std::memcmp(&*terrainLight_, &*appliedTerrainLight_, sizeof(*terrainLight_)) == 0)) return true;
    const auto result = api_->setTerrainLight(renderer_, terrainLight_ ? &*terrainLight_ : nullptr);
    if (result != 0) { ReportPluginFailure("setTerrainLight", result); return false; } // 插件保留上次接受的
    appliedTerrainLight_ = terrainLight_;
    return true;
}

bool WorldViewport::HasSkyLightSupport() const {
    return renderer_ && api_
        && api_->structSize >= offsetof(War3RenderPluginApiV2, setSkyLight) + sizeof(api_->setSkyLight)
        && api_->setSkyLight && (ViewportLightingCapabilities() & WAR3_RENDER_VIEWPORT_CAP_SKY_LIGHT) != 0;
}

bool WorldViewport::SetSkyLight(std::optional<War3RenderSkyLightV2> light) {
    skyLight_ = std::move(light);
    if (!renderer_) return true; // 渲染器建好后提交
    return SubmitSkyLight();
}

bool WorldViewport::SubmitSkyLight() {
    const auto wanted = lightingOverride_ ? std::optional<War3RenderSkyLightV2>{} : skyLight_;
    if (!renderer_ || (!wanted && !appliedSkyLight_)) return true;
    if (!HasSkyLightSupport()) { appliedSkyLight_.reset(); return !wanted; }
    if (wanted.has_value() == appliedSkyLight_.has_value()
        && (!wanted || std::memcmp(&*wanted, &*appliedSkyLight_, sizeof(*wanted)) == 0)) return true;
    const auto result = api_->setSkyLight(renderer_, wanted ? &*wanted : nullptr);
    if (result != 0) { ReportPluginFailure("setSkyLight", result); return false; } // 插件保留上次接受的
    appliedSkyLight_ = wanted;
    return true;
}

bool WorldViewport::HasTerrainWaterSupport() const {
    return renderer_ && api_
        && api_->structSize >= offsetof(War3RenderPluginApiV2, setTerrainWaterFrame) + sizeof(api_->setTerrainWaterFrame)
        && api_->setTerrainWater && api_->setTerrainWaterFrame
        && (ViewportLightingCapabilities() & WAR3_RENDER_VIEWPORT_CAP_TERRAIN_WATER) != 0;
}

bool WorldViewport::SetTerrainWater(std::shared_ptr<const Render::TerrainWaterAnimation> water) {
    terrainWater_ = std::move(water);
    if (!renderer_) return true; // 渲染器建好后提交
    return SubmitTerrainWater();
}

bool WorldViewport::SubmitTerrainWater() {
    if (!renderer_ || (!terrainWater_ && !appliedTerrainWater_)) return true;
    if (!HasTerrainWaterSupport()) { appliedTerrainWater_.reset(); return !terrainWater_; }
    const bool lit = terrainWater_ && terrainWater_->lighting && ground_ && !ground_->lit;
    if (terrainWater_ == appliedTerrainWater_ && lit == terrainWaterLit_) return true;
    War3RenderTerrainWaterV2 input{};
    std::vector<War3RenderMipRgbaV2> levels;
    if (terrainWater_) {
        const auto& water = *terrainWater_;
        levels.reserve(water.levels.size());
        for (const auto& level : water.levels)
            levels.push_back({sizeof(War3RenderMipRgbaV2), level.width, level.height, level.rgba.size(), level.rgba.data()});
        input.structSize = sizeof(input);
        input.flags = lit ? WAR3_RENDER_TERRAIN_WATER_LIT : 0u;
        input.cells = water.cells; input.frameCount = water.frameCount; input.mipCount = water.mipCount;
        input.minDepth = water.depths.minimum; input.maxDepth = water.depths.maximum;
        for (std::size_t index = 0; index < water.ramp.size(); ++index) {
            for (std::size_t channel = 0; channel < 3; ++channel) {
                const float light = water.lighting && !lit ? water.light[channel] : 1.0f;
                input.ramp[index][channel] = static_cast<std::uint8_t>(std::clamp(water.ramp[index][channel] * light, 0.0f, 255.0f) + 0.5f);
            }
            input.ramp[index][3] = water.ramp[index][3];
        }
        input.frames = levels.data();
    }
    const auto result = api_->setTerrainWater(renderer_, terrainWater_ ? &input : nullptr);
    if (result != 0) { ReportPluginFailure("setTerrainWater", result); return false; } // 插件保留上次接受的
    appliedTerrainWater_ = terrainWater_; terrainWaterLit_ = lit; terrainWaterFrame_ = 0;
    if (!terrainWaterClock_.isValid()) terrainWaterClock_.start();
    return true;
}

bool WorldViewport::AdvanceTerrainWater() {
    if (!appliedTerrainWater_ || !ground_ || ground_->waterQuads.empty()) return false;
    const auto frame = Render::TerrainWaterFrameAt(*appliedTerrainWater_, static_cast<double>(terrainWaterClock_.elapsed()) / 1000.0);
    if (frame == terrainWaterFrame_) return false;
    if (const auto result = api_->setTerrainWaterFrame(renderer_, frame); result != 0) {
        appliedTerrainWater_.reset(); // 不再每次补画都重试；下次提交地表时重交
        ReportPluginFailure("setTerrainWaterFrame", result);
        return false;
    }
    terrainWaterFrame_ = frame;
    return true;
}

bool WorldViewport::SetSunShadows(std::optional<War3RenderSunShadowsV2> settings) {
    if (settings && !settings->enabled) settings.reset();
    sunShadows_ = std::move(settings);
    if (!renderer_) return true; // 渲染器建好后随镜头提交
    return SubmitSunShadows();
}

// 地面高度由光照提供者算好（光照钩子在提交镜头之前按将要提交的镜头重算），这里原样提交。
bool WorldViewport::SubmitSunShadows() {
    if (!renderer_ || (!sunShadows_ && !appliedSunShadows_)) return true;
    if (!HasSunShadowSupport()) { appliedSunShadows_.reset(); return !sunShadows_; }
    const auto wanted = sunShadows_;
    if (wanted.has_value() == appliedSunShadows_.has_value()
        && (!wanted || std::memcmp(&*wanted, &*appliedSunShadows_, sizeof(*wanted)) == 0)) return true;
    War3RenderSunShadowsV2 off{};
    off.structSize = sizeof(off);
    const auto result = api_->setSunShadows(renderer_, wanted ? &*wanted : &off);
    if (result != 0) { ReportPluginFailure("setSunShadows", result); return false; } // 插件保留上次接受的
    appliedSunShadows_ = wanted;
    ++sunShadowsRevision_;
    return true;
}

bool WorldViewport::HasPointLightSupport() const {
    return renderer_ && api_
        && api_->structSize >= offsetof(War3RenderPluginApiV2, setPointLights) + sizeof(api_->setPointLights) && api_->setPointLights
        && api_->structSize >= offsetof(War3RenderPluginApiV2, getPointLightStatus) + sizeof(api_->getPointLightStatus)
        && api_->getPointLightStatus && (ViewportLightingCapabilities() & WAR3_RENDER_VIEWPORT_CAP_POINT_LIGHTS) != 0;
}

bool WorldViewport::SetPointLights(std::optional<War3RenderPointLightsV2> lights) {
    pointLights_ = std::move(lights);
    if (!renderer_) return true; // 渲染器建好后提交
    return SubmitPointLights();
}

bool WorldViewport::SubmitPointLights() {
    if (!renderer_ || (!pointLights_ && !appliedPointLights_)) return true;
    if (!HasPointLightSupport()) { appliedPointLights_.reset(); return !pointLights_; }
    if (pointLights_.has_value() == appliedPointLights_.has_value()
        && (!pointLights_ || std::memcmp(&*pointLights_, &*appliedPointLights_, sizeof(*pointLights_)) == 0)) return true;
    const auto result = api_->setPointLights(renderer_, pointLights_ ? &*pointLights_ : nullptr);
    if (result != 0) { ReportPluginFailure("setPointLights", result); return false; } // 插件保留上次接受的
    appliedPointLights_ = pointLights_;
    ++pointLightsRevision_;
    return true;
}

std::optional<War3RenderPointLightStatusV2> WorldViewport::PointLightStatus() const {
    if (!HasPointLightSupport()) return std::nullopt;
    War3RenderPointLightStatusV2 status{};
    status.structSize = sizeof(status);
    if (api_->getPointLightStatus(renderer_, &status) != 0) return std::nullopt;
    return status;
}

std::optional<War3RenderSunShadowStatusV2> WorldViewport::SunShadowStatus() const {
    if (!HasSunShadowSupport()) return std::nullopt;
    War3RenderSunShadowStatusV2 status{};
    status.structSize = sizeof(status);
    if (api_->getSunShadowStatus(renderer_, &status) != 0) return std::nullopt;
    return status;
}

WorldViewport::LightingProjection WorldViewport::CurrentLightingProjection() const {
    const auto pixels = PhysicalSize();
    LightingProjection projection;
    projection.width = static_cast<std::uint32_t>(std::max(0, pixels.width()));
    projection.height = static_cast<std::uint32_t>(std::max(0, pixels.height()));
    if (gameProjection_) {
        projection.verticalFovRadians = static_cast<float>(Render::GameVerticalFovRadians(kGameFieldOfViewDegrees));
        projection.aspect = static_cast<float>(Render::kGameProjectionAspect);
    } else {
        projection.verticalFovRadians = static_cast<float>(std::numbers::pi / 4.0);
    }
    return projection;
}

void WorldViewport::SetMinNearClip(float nearClip) {
    if (!std::isfinite(nearClip) || nearClip < 0) nearClip = 0;
    nearClip = std::min(nearClip, static_cast<float>(kGameNearZ));
    if (nearClip == minNearClip_) return;
    minNearClip_ = nearClip;
    if (renderer_ && !gameProjection_) SubmitProjection();
}

void WorldViewport::RunLightingHook() {
    if (!lightingHook_ || runningLightingHook_) return;
    runningLightingHook_ = true;
    const auto restore = qScopeGuard([this] { runningLightingHook_ = false; });
    lightingHook_();
}

void WorldViewport::SetGameProjection(bool enabled) {
    if (gameProjection_ == enabled) return;
    gameProjection_ = enabled;
    if (renderer_) SubmitCamera();
}

void WorldViewport::SetGameClipPlanes(std::optional<std::array<double, 2>> nearFar) {
    if (nearFar && !(std::isfinite((*nearFar)[0]) && std::isfinite((*nearFar)[1])
        && (*nearFar)[0] > 0 && (*nearFar)[0] < (*nearFar)[1] && (*nearFar)[1] <= 1.0e7)) nearFar.reset();
    if (nearFar == gameClipPlanes_) return;
    gameClipPlanes_ = nearFar;
    if (renderer_ && gameProjection_) SubmitCamera();
}

void WorldViewport::SubmitCamera() {
    ++cameraSerial_;
    pressView_.reset(); ClearCoordinates(tr("视图更新中，等待完成帧"), false, true);
    pickingSuspended_ = false;
    RunLightingHook(); // 光照提供者按将要提交的镜头重算（近裁剪面、阴影地面高度）
    SubmitProjection(); // 远裁剪面随镜头距离变化，先于镜头提交
    const auto result = renderer_ ? api_->setCamera(renderer_, &camera_) : 0;
    if (result != 0) {
        ReportPluginFailure("setCamera", result);
        pickingSuspended_ = true; hoverTimer_.stop();
        SetStatus(tr("渲染器拒绝了视角参数"));
        ClearCoordinates(tr("视角更新失败，无法选取坐标"), true);
    } else SubmitSunShadows(); // 地面高度跟随新镜头
    ScheduleHover();
    MarkRenderActivity();
    emit MinimapCameraChanged();
    if (!pickingSuspended_ && animationScene_)
        emit AnimationCameraChanged();
}

Result<Render::ViewLens> WorldViewport::CompletedViewLens() const {
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded() || !frame.value) return {std::nullopt, frame.diagnostics};
    const double horizontal = camera_.distance * std::cos(camera_.pitchRadians);
    const std::array<double, 3> eye{camera_.targetX + horizontal * std::cos(camera_.yawRadians),
        camera_.targetY + horizontal * std::sin(camera_.yawRadians), camera_.targetZ + camera_.distance * std::sin(camera_.pitchRadians)};
    return Render::MeasureViewLens(*frame.value, eye);
}

void WorldViewport::ResetCamera() {
    camera_ = homeCamera_;
    if (gameProjection_) camera_.distance = kGameDistance; // 按游戏投影时与游戏开局镜头同距离
    SubmitCamera();
}

std::vector<std::array<double, 2>> WorldViewport::MinimapCameraOutline() const {
    const auto frame = ReadPickingFrame();
    if (!frame.Succeeded())
        return {};
    std::vector<std::array<double, 2>> result;
    const double w = frame.value->physicalWidth - 1, h = frame.value->physicalHeight - 1;
    for (const auto point : {Render::PhysicalViewPoint{0, 0}, {w, 0}, {w, h}, {0, h}}) {
        const auto ray = Render::MakeViewRay(*frame.value, point);
        if (!ray.Succeeded() || !(ray.value->maxDistance > 0))
            return {};
        // 视角压低后画面上沿看向地平线，射线碰不到地面或落在可见距离外；这时按可见距离截断，
        // 框成为远边被截平的梯形，而不是整个消失。
        double t = ray.value->maxDistance;
        if (std::abs(ray.value->ray.direction[2]) >= 1e-9) {
            const auto hit = (camera_.targetZ - ray.value->ray.origin[2]) / ray.value->ray.direction[2];
            if (hit >= 0 && hit < t) t = hit;
        }
        result.push_back({ray.value->ray.origin[0] + t * ray.value->ray.direction[0],
                          ray.value->ray.origin[1] + t * ray.value->ray.direction[1]});
    }
    return result;
}

Result<War3RenderCameraV2> WorldViewport::ReadCamera(std::uint64_t expectedRevision) const {
    if (QThread::currentThread() != thread()) return Result<War3RenderCameraV2>::Failure("World", "WORLD_CAMERA_THREAD",
        "视角读取必须由世界视口所属线程执行。");
    if (expectedRevision != revision_) return Result<War3RenderCameraV2>::Failure("World", "WORLD_CAMERA_REVISION",
        "地图修订已变化，当前视角未读取。");
    return Result<War3RenderCameraV2>::Success(camera_);
}

Status WorldViewport::CheckCameraChange(const War3RenderCameraV2& requested, std::uint64_t expectedRevision) const {
    if (QThread::currentThread() != thread()) return Status::Failure("World", "WORLD_CAMERA_THREAD",
        "视角命令必须由世界视口所属线程执行。");
    if (expectedRevision != revision_) return Status::Failure("World", "WORLD_CAMERA_REVISION",
        "地图修订已变化，视角命令未执行。");
    if (!ValidCamera(requested)) return Status::Failure("World", "WORLD_CAMERA_INVALID", "视角参数无效或超出范围。");
    if (strokeActive_ || moving_ || dragButton_ != Qt::NoButton)
        return Status::Failure("World", "WORLD_CAMERA_BUSY", "正在交互编辑，暂不能从服务层改动视角。");
    return Status::Ok();
}

Status WorldViewport::SetCamera(const War3RenderCameraV2& requested, std::uint64_t expectedRevision) {
    const auto check = CheckCameraChange(requested, expectedRevision);
    if (!check.Succeeded()) return check;
    auto candidate = requested;
    candidate.yawRadians = std::remainder(candidate.yawRadians, 2.0f * std::numbers::pi_v<float>);
    const auto previous = camera_;
    camera_ = candidate;
    SubmitCamera();
    if (pickingSuspended_) {
        camera_ = previous;
        return Status::Failure("World", "WORLD_CAMERA_REJECTED", "渲染器拒绝视角更新，原请求状态已恢复。");
    }
    return Status::Ok();
}

Result<Render::CapturedFrameRgba> WorldViewport::CaptureCompletedFrame(std::uint64_t expectedRevision,
    std::size_t maxBytes, bool deferPixels) const {
    const auto fail = [](std::string code, std::string message) {
        return Result<Render::CapturedFrameRgba>::Failure("World", std::move(code), std::move(message));
    };
    if (QThread::currentThread() != thread()) return fail("WORLD_CAPTURE_THREAD", "完成帧读取必须由世界视口所属线程执行。");
    if (expectedRevision != revision_) return fail("WORLD_CAPTURE_REVISION", "地图修订已变化，完成帧未读取。");
    if (maxBytes == 0 || maxBytes > Render::kMaximumFrameCaptureBytes)
        return fail("WORLD_CAPTURE_BUDGET", "完成帧字节上限无效或超过 64 MiB。");
    // 初始零发射是合法粒子帧；能力来自已接收场景，不能以空顶点冒充支持。
    const bool hasModelGeometry = models_ && HasModelSupport() && !models_->vertices.empty() &&
        models_->indices.size() >= 3 && !models_->layers.empty() && !models_->meshes.empty() &&
        !models_->models.empty() && !models_->instances.empty();
    const bool hasAnimatedGeometry = animationScene_ && animationFrame_ && HasAnimationSupport() &&
        ((!animationScene_->vertices.empty() && !animationFrame_->instances.empty()) ||
            (HasParticleSupport() && animationScene_->particlesEnabled && animationScene_->particleInstanceCount));
    const auto terrainGround = ground_;
    const bool hasGrid = terrainGround && terrainGround->representation == Render::TerrainGroundRepresentation::SharedGrid
        && !terrainGround->groundGrid.empty();
    if (!renderer_ || failed_ || destroying_ || !CanRender() ||
        (vertices_.empty() && !hasGrid && !hasModelGeometry && !hasAnimatedGeometry) || pickingSuspended_)
        return fail("WORLD_CAPTURE_UNAVAILABLE", "世界视口尚未就绪，无法读取真实完成帧。");
    if (!api_ || api_->structSize < offsetof(War3RenderPluginApiV2, captureFrameRgba) + sizeof(api_->captureFrameRgba) ||
        !api_->captureFrameRgba || !HasViewInfo())
        return fail("WORLD_CAPTURE_UNSUPPORTED", "当前渲染插件缺少同帧图像、视图和相机回执。");
    if (editorVisibilityDirty_ || (HasEditorVisibilitySupport() && !editorPresentationTarget_))
        return fail("WORLD_CAPTURE_PRESENTATION_PENDING", "显隐尚未绑定当前模型或姿势，完成帧未读取。");
    const auto size = PhysicalSize();
    if (size.width() <= 0 || size.height() <= 0 || size.width() > 4096 || size.height() > 4096)
        return fail("WORLD_CAPTURE_SIZE", "物理视口尺寸超出截图范围。");
    const auto width = static_cast<std::uint32_t>(size.width()), height = static_cast<std::uint32_t>(size.height());
    const auto byteCount = static_cast<std::uint64_t>(width) * height * 4;
    if (byteCount > maxBytes) return fail("WORLD_CAPTURE_BUDGET", "物理视口 RGBA 超出本次字节上限。");
    Render::CapturedFrameRgba output;
    try { output.rgba.resize(static_cast<std::size_t>(byteCount)); }
    catch (const std::bad_alloc&) { return fail("WORLD_CAPTURE_ALLOCATION", "无法为完成帧分配有界 RGBA 缓冲。"); }
    catch (const std::length_error&) { return fail("WORLD_CAPTURE_ALLOCATION", "完成帧 RGBA 缓冲超出容器容量。"); }
    War3RenderCapturedFrameV2 receipt{};
    receipt.structSize = sizeof(receipt);
    // 推迟取像素：只在本次调用内开启，任何返回路径都关回；开启失败照常同步读回。
    const bool deferred = deferPixels && setCaptureDeferred_ && collectDeferredCapture_
        && setCaptureDeferred_(renderer_, 1) == 0;
    const auto restoreDeferral = qScopeGuard([&] { if (deferred) (void)setCaptureDeferred_(renderer_, 0); });
    if (HasModelLayerSupport()) {
        War3RenderModelLayersTargetV2 target{sizeof(target)};
        const auto targetResult = api_->getModelLayersTarget(renderer_, &target);
        if (targetResult != 0) ReportPluginFailure("getModelLayersTarget", targetResult);
        if (targetResult != 0 || target.structSize < sizeof(target)
            || !target.layersRevision || target.layerCount > WAR3_RENDER_MAX_MODEL_SCENE_LAYERS)
            return fail("WORLD_CAPTURE_LAYER_TARGET", "无法读取附加模型层的当前修订。");
        War3RenderLayeredCapturedFrameV2 layered{sizeof(layered)};
        const auto result = api_->captureLayeredFrameRgba(renderer_, target.layersRevision,
            output.rgba.data(), byteCount, &layered);
        if (result == 2) return fail("WORLD_CAPTURE_LAYER_STALE", "附加层、模型或相机在读回期间已被替代。");
        if (result != 0) {
            ReportPluginFailure("captureLayeredFrameRgba", result);
            return fail("WORLD_CAPTURE_LAYER_FAILED", "附加模型层没有成功安装的同次完成帧。");
        }
        if (layered.structSize < sizeof(layered) || layered.world.structSize < sizeof(layered.world)
            || layered.layersRevision != target.layersRevision
            || layered.layerCount != target.layerCount || layered.layerCount > WAR3_RENDER_MAX_MODEL_SCENE_LAYERS)
            return fail("WORLD_CAPTURE_LAYER_STALE", "附加层回执数量或修订不符。");
        receipt = layered.world.frame;
        output.modelLayersRevision = layered.layersRevision;
        output.modelLayers.assign(layered.layers, layered.layers + layered.layerCount);
        std::vector<std::uint64_t> receivedIds;
        for (const auto& layer : output.modelLayers) {
            if (layer.structSize < sizeof(layer) || layer.result != 0 || layer.parentModelEpoch != target.parentModelEpoch
                || !layer.layerId || !layer.revision || layer.skin.structSize < sizeof(layer.skin)
                || layer.skin.active != 1 || layer.skin.result || layer.skin.frameCount != receipt.capture.frameCount
                || std::find(receivedIds.begin(), receivedIds.end(), layer.layerId) != receivedIds.end())
                return fail("WORLD_CAPTURE_LAYER_STALE", "附加层身份与读回帧不符。");
            receivedIds.push_back(layer.layerId);
            const auto bridge = modelLayerBridges_.find(layer.layerId);
            const auto* binding = bridge == modelLayerBridges_.end() ? nullptr : &bridge->second;
            const auto hostFrame = binding && binding->renderer ? binding->renderer->Target() : nullptr;
            if (!hostFrame || !binding->scene || binding->renderer->Revision() != layer.revision
                || hostFrame->sceneVersion != layer.skin.sceneVersion || hostFrame->contentVersion != layer.skin.contentVersion
                || binding->scene->sceneVersion != hostFrame->sceneVersion
                || binding->scene->generation != binding->source.generation
                || binding->scene->sourceIdentity != binding->source.sourceIdentity
                || binding->scene->documentRevision != binding->source.documentRevision
                || hostFrame->documentRevision != binding->source.documentRevision)
                return fail("WORLD_CAPTURE_LAYER_STALE", "附加层读回无法绑定到当前实例与姿势帧。");
            if ((layer.particles.sceneVersion || !hostFrame->particleVertices.empty() || !hostFrame->particleDraws.empty())
                && !SameParticleFrame(layer.particles, *hostFrame, receipt.camera))
                return fail("WORLD_CAPTURE_LAYER_STALE", "附加层粒子与完成帧的内容、数量或相机不符。");
            output.modelLayerFrames.push_back(hostFrame);
        }
        if (editorPresentationTarget_) output.presentation = layered.world.presentation;
        if (animationFrame_) {
            const auto& skin = layered.world.skin;
            if (skin.structSize < sizeof(skin) || skin.active != 1 || skin.result || skin.sceneVersion != animationFrame_->sceneVersion
                || skin.contentVersion != animationFrame_->contentVersion || skin.frameCount != receipt.capture.frameCount)
                return fail("WORLD_CAPTURE_FRAME_STALE", "主世界动画与附加层读回不属于同一次完成帧。");
            output.skin = skin; output.animation = animationFrame_;
            if (animationScene_->particlesEnabled && animationScene_->particleInstanceCount) {
                if (!SameParticleFrame(layered.world.particles, *animationFrame_, receipt.camera))
                    return fail("WORLD_CAPTURE_FRAME_STALE", "主世界粒子与完成帧的内容、数量或相机不符。");
                output.particles = layered.world.particles;
            }
        }
    } else if (animationFrame_) {
        if (!animationRenderer_) return fail("WORLD_CAPTURE_UNSUPPORTED", "动画场景没有完成帧桥接。 ");
        auto captured = animationRenderer_->Capture(output.rgba, expectedRevision);
        if (!captured.Succeeded()) return {std::nullopt, std::move(captured.diagnostics)};
        receipt = captured.value->frame;
        output.skin = captured.value->skin;
        output.particles = captured.value->particles;
        output.presentation = captured.value->presentation;
        output.animation = animationFrame_;
    } else if (editorPresentationTarget_) {
        if (!HasEditorVisibilitySupport()) return fail("WORLD_CAPTURE_UNSUPPORTED", "渲染插件缺少编辑器显隐同次回执。");
        War3RenderEditorCapturedFrameV2 presented{}; presented.structSize = sizeof(presented);
        const auto result = api_->captureEditorPresentationFrameRgba(renderer_, editorPresentationTarget_->modelEpoch,
            editorPresentationRevision_, output.rgba.data(), byteCount, &presented);
        if (result == 2) return fail("WORLD_CAPTURE_STALE_OR_TIMEOUT", "显隐、模型或视图已被新状态取代，未取得指定完成帧。");
        if (result != 0) {
            ReportPluginFailure("captureEditorPresentationFrameRgba", result);
            return fail("WORLD_CAPTURE_FAILED", "渲染器未能读取显隐组合完成帧。");
        }
        if (presented.structSize < sizeof(presented)) return fail("WORLD_CAPTURE_FRAME_STALE", "显隐组合回执结构过短。");
        receipt = presented.frame; output.presentation = presented.presentation;
    } else {
        const auto result = api_->captureFrameRgba(renderer_, output.rgba.data(), byteCount, &receipt);
        if (result == 2) return fail("WORLD_CAPTURE_STALE_OR_TIMEOUT", "等待完成帧超时或场景、视角已被新状态替代。");
        if (result != 0) {
            ReportPluginFailure("captureFrameRgba", result);
            return fail("WORLD_CAPTURE_FAILED", "渲染器未能读取真实完成帧。");
        }
    }
    if (editorPresentationTarget_) {
        if (!output.presentation) return fail("WORLD_CAPTURE_PRESENTATION_STALE", "完成帧缺少已绑定的显隐身份。");
        const auto& presentation = *output.presentation;
        const auto& target = *editorPresentationTarget_;
        if (editorVisibilityDirty_ || presentation.structSize < sizeof(presentation) || presentation.reserved
            || presentation.mode != target.mode || presentation.modelEpoch != target.modelEpoch
            || presentation.presentationRevision != editorPresentationRevision_ || presentation.sceneVersion != target.sceneVersion
            || presentation.contentVersion != target.contentVersion || presentation.instanceCount != target.instanceCount
            || presentation.particleDrawCount != target.particleDrawCount || presentation.visibleInstanceCount > presentation.instanceCount
            || presentation.visibleParticleDrawCount > presentation.particleDrawCount || presentation.drawCallCount > 262144)
            return fail("WORLD_CAPTURE_PRESENTATION_STALE", "显隐、模型或姿势修订与同次完成帧不一致。");
    }
    const auto& capture = receipt.capture;
    const auto& view = receipt.view;
    if (receipt.structSize != sizeof(receipt) || capture.structSize != sizeof(capture) ||
        view.structSize != sizeof(view) || !ValidCamera(receipt.camera) ||
        capture.width != width || capture.height != height || view.width != width || view.height != height ||
        capture.width != view.width || capture.height != view.height ||
        capture.documentRevision != expectedRevision || view.documentRevision != expectedRevision ||
        capture.frameCount == 0 || capture.frameCount != view.frameCount || capture.ticket == 0 ||
        view.surfaceEpoch == 0 || view.sceneEpoch == 0 || view.viewEpoch == 0 ||
        !SameCamera(receipt.camera, camera_) || revision_ != expectedRevision || PhysicalSize() != size ||
        !std::all_of(std::begin(view.viewProjection), std::end(view.viewProjection), [](float value) { return std::isfinite(value); }))
        return fail("WORLD_CAPTURE_FRAME_STALE", "图像回执与当前地图、物理视口或相机不一致，截图已丢弃。");
    War3RenderViewInfoV2 current{};
    current.structSize = sizeof(current);
    const auto viewResult = api_->getViewInfo(renderer_, &current);
    // 2 是插件约定的首帧/场景/视角待完成，不是无因失败；保持旧的 STALE 回执。
    if (viewResult != 0 && viewResult != 2) ReportPluginFailure("getViewInfo", viewResult);
    if (viewResult != 0 || current.structSize != sizeof(current) ||
        current.documentRevision != expectedRevision || current.width != width || current.height != height ||
        current.frameCount < view.frameCount || current.surfaceEpoch != view.surfaceEpoch ||
        current.sceneEpoch != view.sceneEpoch || current.viewEpoch != view.viewEpoch)
        return fail("WORLD_CAPTURE_FRAME_STALE", "读回后视图 epoch 已变化，截图已丢弃。");
    if (hasGrid) {
        if (ground_ != terrainGround || !HasTerrainGridSupport())
            return fail("WORLD_CAPTURE_TERRAIN_STALE", "地表来源或完成帧能力在读回期间改变。");
        War3RenderTerrainGridCaptureFactsV2 facts{}; facts.structSize = sizeof(facts);
        const auto result = api_->getTerrainGridCaptureFacts(renderer_, &receipt.view, &facts);
        if (result == 2) return fail("WORLD_CAPTURE_TERRAIN_STALE", "地表统计与图像不属于同一次有效完成帧。");
        if (result != 0) {
            ReportPluginFailure("getTerrainGridCaptureFacts", result);
            return fail("WORLD_CAPTURE_TERRAIN_FAILED", "渲染器没有返回本次实际安装地表的统计。");
        }
        const auto& budget = terrainGround->budget;
        const auto conserved = [](const auto& layer) {
            return layer.displayed <= layer.requested && layer.omitted <= layer.requested - layer.displayed
                && layer.noContribution == layer.requested - layer.displayed - layer.omitted;
        };
        const auto expectedBits = (terrainGround->blightIndices.empty() ? 0u : WAR3_RENDER_TERRAIN_GRID_HAS_BLIGHT)
            | (terrainGround->waterQuads.empty() ? 0u : WAR3_RENDER_TERRAIN_GRID_HAS_WATER);
        if (facts.structSize != sizeof(facts) || facts.gridFormat != GridFormatFor(*terrainGround)
            || facts.view.structSize != sizeof(facts.view) || facts.view.frameCount != view.frameCount
            || facts.view.documentRevision != view.documentRevision || facts.view.width != view.width || facts.view.height != view.height
            || facts.view.surfaceEpoch != view.surfaceEpoch || facts.view.sceneEpoch != view.sceneEpoch || facts.view.viewEpoch != view.viewEpoch
            || !std::equal(std::begin(facts.view.viewProjection), std::end(facts.view.viewProjection), std::begin(view.viewProjection))
            || facts.gridVertexCount != terrainGround->groundGrid.size() || facts.baseQuadCount != terrainGround->baseQuads.size()
            || facts.transitionVertexCount != terrainGround->vertices.size() || facts.blightIndexCount != terrainGround->blightIndices.size()
            || facts.blightBatchCount != terrainGround->blightBatches.size() || facts.waterQuadCount != terrainGround->waterQuads.size()
            || facts.groundTextureCount != terrainGround->textures.size() || facts.passBits != expectedBits
            || !conserved(budget.base) || !conserved(budget.transitions) || !conserved(budget.blight) || !conserved(budget.water)
            || budget.base.displayed != facts.baseQuadCount || budget.transitions.displayed * 4 != facts.transitionVertexCount
            || budget.blight.displayed * 6 != facts.blightIndexCount || budget.water.displayed != facts.waterQuadCount)
            return fail("WORLD_CAPTURE_TERRAIN_STALE", "实际完成地表的数量、来源候选或图像身份不一致，截图已丢弃。");
        output.terrainGrid = Render::TerrainGridCaptureReceipt{facts, budget,
            terrainGround->sourceWidth, terrainGround->sourceHeight, terrainGround->hiddenTileCount};
    }
    if (vertices_.empty() && !hasGrid && !output.animation) {
        War3RenderStatusV2 status{sizeof(status)};
        if (!api_->getStatus || api_->getStatus(renderer_, &status) != 0 || status.structSize != sizeof(status) ||
            status.result != 0 || status.deviceReady != 1 || status.width != width || status.height != height ||
            status.frameCount != capture.frameCount || status.documentRevision != expectedRevision ||
            // 模型上传失败时插件仍可能返回背景帧和 result=0；成功状态必须绑定到同一完成帧。
            !Render::IsRenderSuccessStatus(std::string_view(status.message, sizeof(status.message))))
            return fail("WORLD_CAPTURE_MODEL_UPLOAD", "模型未在本次完成帧成功上传，截图已丢弃。");
    }
    output.documentRevision = expectedRevision;
    output.view.identity = {view.surfaceEpoch, view.sceneEpoch, view.viewEpoch, view.frameCount};
    output.view.physicalWidth = width; output.view.physicalHeight = height;
    std::copy_n(view.viewProjection, output.view.rowMajorViewProjection.size(), output.view.rowMajorViewProjection.begin());
    output.camera = receipt.camera;
    if (deferred) { output.deferredPixelsTicket = capture.ticket; output.deferredRendererEpoch = measurementRendererEpoch_; }
    return Result<Render::CapturedFrameRgba>::Success(std::move(output));
}
Result<bool> WorldViewport::CollectDeferredCapturePixels(Render::CapturedFrameRgba& frame) const {
    const auto fail = [](std::string code, std::string message) {
        return Result<bool>::Failure("World", std::move(code), std::move(message));
    };
    if (!frame.deferredPixelsTicket) return Result<bool>::Success(true);
    if (QThread::currentThread() != thread()) return fail("WORLD_CAPTURE_THREAD", "完成帧读取必须由世界视口所属线程执行。");
    if (!renderer_ || !collectDeferredCapture_ || frame.deferredRendererEpoch != measurementRendererEpoch_)
        return fail("WORLD_CAPTURE_DEFERRED_LOST", "渲染器已重建或已关闭，推迟截图的像素无法取回。");
    std::uint32_t state = 0;
    const auto result = collectDeferredCapture_(renderer_, frame.deferredPixelsTicket, frame.rgba.data(),
        static_cast<std::uint64_t>(frame.rgba.size()), &state);
    if (result != 0) {
        ReportPluginFailure("collectDeferredCapturePixels", result);
        return fail("WORLD_CAPTURE_FAILED", "渲染器未能交出推迟截图的像素。");
    }
    if (state == 0) return Result<bool>::Success(false);
    if (state != 1) return fail("WORLD_CAPTURE_DEFERRED_LOST", "推迟截图的像素已失效（被新截图取代、读回失败或超时）。");
    frame.deferredPixelsTicket = 0;
    return Result<bool>::Success(true);
}

QJsonObject WorldViewport::SaveCamera() const {
    return {{"x", camera_.targetX}, {"y", camera_.targetY}, {"z", camera_.targetZ}, {"distance", camera_.distance},
        {"yaw", camera_.yawRadians}, {"pitch", camera_.pitchRadians}};
}

bool WorldViewport::RestoreCamera(const QJsonObject& state) {
    for (const auto* name : {"x", "y", "z", "distance", "yaw", "pitch"}) {
        const auto value = state.value(QLatin1String(name));
        if (!value.isDouble() || !std::isfinite(value.toDouble()) || std::abs(value.toDouble()) > kMaximumCoordinate) return false;
    }
    const float distance = static_cast<float>(state["distance"].toDouble());
    const float pitch = static_cast<float>(state["pitch"].toDouble());
    if (distance < kMinimumDistance || distance > kMaximumDistance || pitch < kMinimumPitch || pitch > kMaximumPitch) return false;
    const War3RenderCameraV2 camera{sizeof(War3RenderCameraV2), static_cast<float>(state["x"].toDouble()), static_cast<float>(state["y"].toDouble()),
        static_cast<float>(state["z"].toDouble()), distance,
        std::remainder(static_cast<float>(state["yaw"].toDouble()), 2.0f * std::numbers::pi_v<float>), pitch};
    return SetCamera(camera, revision_).Succeeded();
}

} // namespace War3Map::Modules
