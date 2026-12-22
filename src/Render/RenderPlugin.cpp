#include "War3MapCore/RenderPluginV2.h"
#include "War3MapCore/RenderPluginFrameMetrics.h"
#include "War3MapCore/RenderPluginInstanceRoster.h"
#include "War3MapCore/RenderPluginMaterialAlpha.h"
#include "War3MapCore/RenderPluginMaterialState.h"
#include "War3MapCore/RenderPluginSurfaceMaterial.h"
#include "War3MapCore/RenderPluginStaticSamplers.h"
#include "War3MapCore/RenderPluginTerrainBlight.h"
#include "War3MapCore/RenderPluginTerrainGrid.h"
#include "War3MapCore/Render/TerrainTextureAtlas.h"
#include "War3MapCore/Render/RenderAdapterPlugin.h"
#include "War3MapCore/Render/RenderPluginStatus.h"
#include "War3MapCore/Render/RenderPreparedUpdatePlugin.h"
// 同一份插件源码按编译定义选后端；未定义 WAR3_RENDER_BACKEND_VULKAN 时就是 D3D11。
#ifdef WAR3_RENDER_BACKEND_VULKAN
#include "Backend/Vulkan/VulkanScene.h"
#else
#include "Backend/D3D11/D3D11Scene.h"
#endif
#include "Scene/ModelSkinInput.h"
#include "SkinPoseChanges.h"
#include "Particles/ParticleInput.h"
#include "Scene/ModelSceneLayerData.h"
#include "War3MapCore/RenderPluginViewportLighting.h"
#include "War3MapCore/RenderPluginSunShadows.h"
#include "War3MapCore/RenderPluginSkyLight.h"
#include "War3MapCore/RenderPluginTerrainLight.h"
#include "War3MapCore/RenderPluginPointLights.h"
#include "War3MapCore/RenderPluginTerrainWater.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <concepts>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <future>
#include <memory>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <dxgi1_4.h>
#include <wrl/client.h>

namespace {
// 编辑器“选择显卡”设置：之后新建的渲染器在这块卡上建设备；0 表示跟随系统默认。
std::atomic<std::uint64_t> renderAdapterLuid{0};
#ifdef WAR3_RENDER_BACKEND_VULKAN
using RenderScene = War3Map::Render::VulkanScene;
constexpr char kBackendName[] = "Vulkan";
constexpr const char* kHardwareStatus = War3Map::Render::kRenderStatusVulkanHardware;
// 地表 grid 格式 2（不含烘焙光照）只在 Vulkan 实现；D3D11 地表路径保持原样。
constexpr bool kTerrainGridUnlit = true;
#else
using RenderScene = War3Map::Render::D3D11Scene;
constexpr char kBackendName[] = "D3D11";
constexpr const char* kHardwareStatus = War3Map::Render::kRenderStatusD3D11Hardware;
constexpr bool kTerrainGridUnlit = false;
#endif
// 太阳阴影（RenderPluginSunShadows.h）只有实现了 SetSunShadows 的后端（Vulkan）报能力并画。
template<class Scene> concept SunShadowScene = requires(Scene& scene, const War3RenderSunShadowsV2& settings) {
    scene.SetSunShadows(settings, std::uint64_t{});
};
constexpr bool kSunShadows = SunShadowScene<RenderScene>;
// 地表光（RenderPluginTerrainLight.h）只有实现了 SetTerrainLight 的后端（Vulkan，画格式 2 地表）报能力。
template<class Scene> concept TerrainLightScene = requires(Scene& scene, const War3RenderTerrainLightV2* light) {
    scene.SetTerrainLight(light);
};
constexpr bool kTerrainLight = TerrainLightScene<RenderScene>;
// 天空光（RenderPluginSkyLight.h）：实现了 SetSkyLight 的后端报能力。
template<class Scene> concept SkyLightScene = requires(Scene& scene, const War3RenderSkyLightV2* light) {
    scene.SetSkyLight(light);
};
constexpr bool kSkyLight = SkyLightScene<RenderScene>;
// 动态水面（RenderPluginTerrainWater.h）：实现了 SetTerrainWater 的后端报能力。
template<class Scene> concept TerrainWaterScene = requires(Scene& scene, const War3Map::Render::TerrainWaterData* water) {
    { scene.SetTerrainWater(water) } -> std::same_as<HRESULT>;
    scene.SetTerrainWaterFrame(std::uint32_t{});
};
constexpr bool kTerrainWater = TerrainWaterScene<RenderScene>;
// 点光（RenderPluginPointLights.h）只有实现了 SetPointLights 的后端（Vulkan）报能力并画。
template<class Scene> concept PointLightScene = requires(Scene& scene, const War3RenderPointLightsV2* lights) {
    scene.SetPointLights(lights, std::uint64_t{});
};
constexpr bool kPointLights = PointLightScene<RenderScene>;
// 后端支持推迟读回（见 RenderDeferredCapturePlugin.h）时才开放推迟截图；否则开关返回无效、截图照常同步。
template<class Scene> concept DeferredCaptureScene = requires(Scene& scene, std::vector<std::uint8_t>& pixels) {
    scene.TryCollectCapture(pixels); scene.CapturePending();
};
constexpr bool kDeferredCapture = DeferredCaptureScene<RenderScene>;
template<class Scene> bool DeferredCapturePending(Scene& scene) {
    if constexpr (DeferredCaptureScene<Scene>) return scene.CapturePending();
    else return false;
}
// S_FALSE：尚未拷完。不支持推迟读回的后端不会有待取拷贝。
template<class Scene> HRESULT TryCollectDeferredCapture(Scene& scene, std::vector<std::uint8_t>& pixels) {
    if constexpr (DeferredCaptureScene<Scene>) return scene.TryCollectCapture(pixels);
    else return E_NOTIMPL;
}
// 后端能说明失败原因时（Vulkan 设备或窗口不满足要求等）附在失败消息后；宿主退回 D3D11 时照原样显示。
template<class Scene> concept FailureReasonScene = requires(const Scene& scene) {
    { scene.FailureReason() } -> std::convertible_to<const char*>;
};
template<class Scene> const char* SceneFailureReason(const Scene& scene) noexcept {
    if constexpr (FailureReasonScene<Scene>) return scene.FailureReason();
    else return nullptr;
}
// 后端没写原因时按结果码给白话说明（两后端对同类失败给同一结果码，见 VulkanResult.h FromVk），代码附在后面。
const char* PlainFailure(HRESULT error) noexcept {
    if (error == E_OUTOFMEMORY) return "显存或内存不足";
    if (error == DXGI_ERROR_DEVICE_REMOVED || error == DXGI_ERROR_DEVICE_RESET || error == DXGI_ERROR_DEVICE_HUNG)
        return "显卡设备丢失（驱动重置或显卡被移除）";
    if (error == HRESULT_FROM_WIN32(WAIT_TIMEOUT)) return "显卡长时间没有响应";
    if (error == DXGI_ERROR_UNSUPPORTED) return "显卡或驱动不支持";
    return "出错";
}
template<class Scene, class Timings> HRESULT DrawScene(Scene& scene, const War3RenderCameraV2& camera,
    std::vector<std::uint8_t>* capture, const std::atomic<bool>& closing, float (&viewProjection)[16], Timings* timings,
    bool deferCapture) {
    if constexpr (DeferredCaptureScene<Scene>) return scene.Draw(camera, capture, closing, viewProjection, timings, deferCapture);
    else return scene.Draw(camera, capture, closing, viewProjection, timings);
}
using War3Map::Render::Mesh;
using War3Map::Render::TerrainOwnedCapacityBytes;
using War3Map::Render::TerrainGridUploadMetadataBytes;
using War3Map::Render::ModelScene;
using War3Map::Render::SkinPose;
using War3Map::Render::ParticleSceneData;
using War3Map::Render::ParticleFrameData;
using War3Map::Render::Environment;
using War3Map::Render::EditorVisibility;
using War3Map::Render::ModelSceneLayerData;
using War3Map::Render::ModelSceneLayers;
using War3Map::Render::SkinPoseChangeHistory;
using War3Map::Render::SkinPoseChangeRecord;
using War3Map::Render::CollectSkinPoseChanges;
using War3Map::Render::AppendSkinPoseChanges;
using War3Map::Render::War3EditorPoseChangesV1;
constexpr std::uint32_t kMaxSize = 4096, kMaxVertices = 262144, kMaxIndices = 1572864;
// 地表入口含过渡层，单独放宽；普通网格入口不变。
constexpr std::uint32_t kMaxTerrainVertices = 1048576, kMaxTerrainIndices = 6291456;
constexpr std::uint32_t kMaxTerrainTextures = 16, kMaxTerrainBatches = 4096, kMaxTextureSize = 2048;
constexpr std::uint64_t kMaxTextureBytes = 16ull * 1024 * 1024, kMaxTextureTotal = 64ull * 1024 * 1024;
constexpr std::uint64_t kMaxTerrainBytes = 128ull * 1024 * 1024;
constexpr std::uint32_t kMaxMipLevels = 12;
constexpr std::uint64_t kMaxMipChainBytes = 24ull * 1024 * 1024;
// 模型场景的顶点/索引等几何上限由核心校验（WAR3_RENDER_MODEL_MAX_* 等，见 RenderPluginV2.h），这里不另存一份。
// 贴图总量随宿主的 WorldModelLimits::maxTotalTextureBytes（2 GiB）放宽，并留出与原先相同比例的余量；
// 场景总字节 = 贴图 + 几何等其余载荷。
constexpr std::uint64_t kMaxModelTextureTotal = 2304ull * 1024 * 1024, kMaxModelBytes = 2560ull * 1024 * 1024;
constexpr std::int32_t kInvalid = 1, kTimeout = 2;
std::uint64_t CpuNanoseconds(std::chrono::steady_clock::duration duration) noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
}
using InstanceRawcodes = std::shared_ptr<const std::vector<std::uint32_t>>;
struct RosterCandidate {
    std::uint64_t ticket = 0, assetIdentity = 0, expectedPresentationRevision = 0, expectedLayersRevision = 0;
    InstanceRawcodes rawcodes; // 随新 roster 一起安装；空 = 属性未知
    std::uint64_t candidateAssetIdentity = 0;
    War3RenderEditorPresentationTargetV2 expected{};
    std::shared_ptr<const ModelScene> baseModels, baseLayout, layout;
    std::shared_ptr<const ModelScene> models; // 非空=静态suffix追加；空保持旧驻留库。
    std::shared_ptr<const SkinPose> basePose, pose;
    std::shared_ptr<const ParticleSceneData> baseParticles;
    std::shared_ptr<const ParticleSceneData> particleAssets;
    std::shared_ptr<const ParticleFrameData> baseParticleFrame, particleFrame;
    std::shared_ptr<const EditorVisibility> baseVisibility, visibility;
    std::shared_ptr<const ModelSceneLayers> layers;
};
struct FrameState {
    HWND window = nullptr;
    std::uint32_t width = 640, height = 480;
    War3RenderCameraV2 camera{sizeof(War3RenderCameraV2), 0, 0, 0, 6000, -1.1f, 0.8f};
    War3RenderCameraProjectionV2 projection{sizeof(War3RenderCameraProjectionV2), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
    // 太阳阴影设置与其序号（每次接受加一，0 = 从未设置）。
    War3RenderSunShadowsV2 sunShadows{sizeof(War3RenderSunShadowsV2)};
    std::uint64_t sunShadowsRevision = 0;
    std::optional<War3RenderTerrainLightV2> terrainLight; // 空 = 格式 2 地表用 setEnvironment 的光
    std::optional<War3RenderSkyLightV2> skyLight;         // 空 = 天空层用 setEnvironment 的光
    std::shared_ptr<const War3Map::Render::TerrainWaterData> terrainWater; // 空 = 水面用地表帧里的静态图集
    std::uint32_t terrainWaterFrame = 0;
    // 点光灯表（空 = 没有点光）与其序号（每次接受加一，含清空；0 = 从未设置）。
    std::optional<War3RenderPointLightsV2> pointLights;
    std::uint64_t pointLightsRevision = 0;
    std::shared_ptr<const Mesh> mesh = std::make_shared<Mesh>();
    std::shared_ptr<const ModelScene> models = std::make_shared<ModelScene>();
    std::shared_ptr<const ModelScene> skinLayout; // roster baseline元数据，静态models拥有者保持驻留。
    std::shared_ptr<const SkinPose> skinPose;
    // 提交 skinPose 时可用的变化记录：上传按记录只比较、只写变化实例，找不到对应记录时整份比较。
    std::shared_ptr<const SkinPoseChangeHistory> poseChanges;
    std::shared_ptr<const ParticleSceneData> particles;
    std::shared_ptr<const ParticleFrameData> particleFrame;
    std::shared_ptr<const EditorVisibility> visibility;
    // 主模型槽实例的 rawcode（与实例同序）；只随带属性的场景/roster 同次发布，其它模型槽替换都清空为未知。
    InstanceRawcodes instanceRawcodes;
    std::uint64_t modelEpoch = 1, lastPresentationRevision = 0;
    std::uint64_t lastSkinSceneVersion = 0;
    std::uint64_t assetIdentity = 0;
    std::shared_ptr<const RosterCandidate> roster;
    std::shared_ptr<const ModelSceneLayers> modelLayers = std::make_shared<ModelSceneLayers>();
    std::uint64_t layersRevision = 1;
    std::shared_ptr<const Environment> environment = std::make_shared<Environment>(War3Map::Render::DefaultEnvironment());
    // 实例变换覆盖（空 = 使用 models 自带实例）；随 models 重新提交而清空。
    std::shared_ptr<const std::vector<War3RenderModelInstanceV2>> instances;
    std::shared_ptr<const std::vector<War3RenderVertexV2>> overlay = std::make_shared<std::vector<War3RenderVertexV2>>();
    std::uint64_t request = 1, capture = 0;
    bool captureDeferred = false; // 本次截图（capture 票据）推迟取像素
    std::uint64_t surfaceEpoch = 1, sceneEpoch = 1, viewEpoch = 1;
};
template<class Scene> void ApplySunShadows(Scene& scene, const FrameState& state) {
    if constexpr (SunShadowScene<Scene>) scene.SetSunShadows(state.sunShadows, state.sunShadowsRevision);
}
template<class Scene> void ApplyTerrainLight(Scene& scene, const FrameState& state) {
    if constexpr (TerrainLightScene<Scene>) scene.SetTerrainLight(state.terrainLight ? &*state.terrainLight : nullptr);
}
template<class Scene> void ApplySkyLight(Scene& scene, const FrameState& state) {
    if constexpr (SkyLightScene<Scene>) scene.SetSkyLight(state.skyLight ? &*state.skyLight : nullptr);
}
template<class Scene> void ApplyTerrainWaterFrame(Scene& scene, const FrameState& state) {
    if constexpr (TerrainWaterScene<Scene>) scene.SetTerrainWaterFrame(state.terrainWaterFrame);
}
template<class Scene> HRESULT UploadTerrainWater(Scene& scene, const FrameState& state) {
    if constexpr (TerrainWaterScene<Scene>) return scene.SetTerrainWater(state.terrainWater.get());
    else return S_OK;
}
template<class Scene> void ApplyPointLights(Scene& scene, const FrameState& state) {
    if constexpr (PointLightScene<Scene>)
        scene.SetPointLights(state.pointLights ? &*state.pointLights : nullptr, state.pointLightsRevision);
}
// 后端交回的本帧阴影事实；没有阴影的后端只有结构大小（设置序号也是 0，因为它不接受设置）。
template<class Timings> War3RenderSunShadowStatusV2 SunShadowFacts(const Timings& timings) noexcept {
    if constexpr (requires { timings.sunShadows; }) return timings.sunShadows;
    else return War3RenderSunShadowStatusV2{sizeof(War3RenderSunShadowStatusV2)};
}
// 时间戳读出后补上投射物与接收端两遍的 GPU 时间。
template<class Timing> void ApplySunShadowTimes(const Timing& timing, War3RenderSunShadowStatusV2& status) noexcept {
    if constexpr (requires { timing.shadowTimes; }) {
        if (!timing.shadowTimes) return;
        status.casterGpuNs = timing.casterNs; status.receiverGpuNs = timing.receiverNs;
        status.flags |= WAR3_RENDER_SUN_SHADOWS_GPU_TIME;
    }
}
// 本帧点光的事实，与太阳阴影相同的取法；时间戳读出后补上立方阴影投射物的 GPU 时间。
template<class Timings> War3RenderPointLightStatusV2 PointLightFacts(const Timings& timings) noexcept {
    if constexpr (requires { timings.pointLights; }) return timings.pointLights;
    else return War3RenderPointLightStatusV2{sizeof(War3RenderPointLightStatusV2)};
}
template<class Timing> void ApplyPointLightTimes(const Timing& timing, War3RenderPointLightStatusV2& status) noexcept {
    if constexpr (requires { timing.pointTimes; }) {
        if (!timing.pointTimes) return;
        status.casterGpuNs = timing.pointCasterNs;
        status.flags |= WAR3_RENDER_POINT_LIGHTS_GPU_TIME;
    }
}
War3RenderEditorPresentationTargetV2 PresentationTarget(const FrameState& state) noexcept {
    return {sizeof(War3RenderEditorPresentationTargetV2),
        state.particles ? WAR3_EDITOR_PRESENTATION_PARTICLES : state.skinPose ? WAR3_EDITOR_PRESENTATION_SKINNED : WAR3_EDITOR_PRESENTATION_STATIC,
        static_cast<std::uint32_t>(state.skinPose ? state.skinPose->instances.size() : state.models->instances.size()),
        state.particleFrame ? static_cast<std::uint32_t>(state.particleFrame->draws.size()) : 0,
        state.modelEpoch, state.skinPose ? state.skinPose->sceneVersion : 0, state.skinPose ? state.skinPose->contentVersion : 0};
}
const ModelScene& SkinLayout(const FrameState& state) noexcept {
    return state.skinLayout ? *state.skinLayout : *state.models;
}
std::uint64_t PresentationRevision(const FrameState& state) noexcept {
    return state.visibility ? state.visibility->status.presentationRevision : 0;
}
bool SamePresentationTarget(const War3RenderEditorPresentationTargetV2& a,
    const War3RenderEditorPresentationTargetV2& b) noexcept {
    return a.mode == b.mode && a.instanceCount == b.instanceCount && a.particleDrawCount == b.particleDrawCount
        && a.modelEpoch == b.modelEpoch && a.sceneVersion == b.sceneVersion && a.contentVersion == b.contentVersion;
}
bool RosterBaseMatches(const FrameState& state, const RosterCandidate& roster) noexcept {
    return SamePresentationTarget(PresentationTarget(state), roster.expected)
        && state.assetIdentity == roster.assetIdentity
        && PresentationRevision(state) == roster.expectedPresentationRevision
        && state.layersRevision == roster.expectedLayersRevision
        && state.models == roster.baseModels && state.skinLayout == roster.baseLayout
        && state.skinPose == roster.basePose && state.particles == roster.baseParticles
        && state.particleFrame == roster.baseParticleFrame && state.visibility == roster.baseVisibility;
}
// 复用前清空全部数组但保留容量：核心 Copy 只在数量非零时覆盖，旧内容不能残留。
// 结构增加字段时大小断言失败，提醒同步这里，避免漏清。
static_assert(sizeof(SkinPose) == 24 + 8 * sizeof(std::vector<int>) + 16, "SkinPose 字段变化：同步 ResetKeepingCapacity");
static_assert(sizeof(ParticleFrameData) == 16 + 3 * sizeof(std::vector<int>), "ParticleFrameData 字段变化：同步 ResetKeepingCapacity");
void ResetKeepingCapacity(SkinPose& pose) noexcept {
    pose.sceneVersion = pose.contentVersion = 0; pose.matrixFormat = WAR3_RENDER_GROUP_LOCAL_COLUMN_3X4;
    pose.instances.clear(); pose.groups.clear(); pose.alphas.clear(); pose.colors.clear();
    pose.layerAlphas.clear(); pose.layerSlices.clear(); pose.dynamicMaterialAlphas = false;
    pose.materialStates.clear(); pose.materialStateSlices.clear(); pose.dynamicMaterialStates = false;
}
void ResetKeepingCapacity(ParticleFrameData& frame) noexcept {
    frame.sceneVersion = frame.contentVersion = 0;
    frame.vertices.clear(); frame.draws.clear(); frame.drawMaterialFlags.clear();
}
// 预备更新的输入身份：顶层数组地址、数量与场景/内容版本。调用方保证同一版本的数组内容不再改变。
// 不含描述结构自身的地址（粒子描述里的 modelPose 指向调用方临时建的描述，预备与提交时必然不同）。
struct PreparedSource {
    std::uint32_t poseStructSize = 0, instanceCount = 0, groupCount = 0, alphaCount = 0;
    std::uint64_t poseScene = 0, poseContent = 0;
    const void* instances = nullptr; const void* groups = nullptr; const void* alphas = nullptr;
    std::uint32_t particleStructSize = 0, vertexCount = 0, drawCount = 0;
    std::uint64_t particleScene = 0, particleContent = 0;
    const void* vertices = nullptr; const void* draws = nullptr;
    bool operator==(const PreparedSource&) const noexcept = default;
};
PreparedSource SourceOf(const War3RenderEditorVisibilityUpdateV2& input) noexcept {
    PreparedSource source;
    const auto* pose = input.particleFrame ? input.particleFrame->modelPose : input.modelPose;
    if (pose) {
        source.poseStructSize = pose->structSize; source.instanceCount = pose->instanceCount;
        source.groupCount = pose->groupCount; source.alphaCount = pose->alphaCount;
        source.poseScene = pose->sceneVersion; source.poseContent = pose->contentVersion;
        source.instances = pose->instances; source.groups = pose->groups; source.alphas = pose->alphas;
    }
    if (const auto* particles = input.particleFrame) {
        source.particleStructSize = particles->structSize; source.vertexCount = particles->vertexCount;
        source.drawCount = particles->drawCount; source.particleScene = particles->sceneVersion;
        source.particleContent = particles->contentVersion; source.vertices = particles->vertices;
        source.draws = particles->draws;
    }
    return source;
}
// 已在别的线程复制并校验好的一份更新，绑定校验时的驻留布局；提交时身份全部吻合才采用。
struct PreparedEditorUpdate {
    std::uint64_t ticket = 0;
    std::shared_ptr<const ModelScene> models, skinLayout;
    std::shared_ptr<const ParticleSceneData> particles;
    PreparedSource source;
    std::shared_ptr<SkinPose> pose;
    std::shared_ptr<ParticleFrameData> particleFrame; // 粒子模式才有
};
struct Renderer {
    std::mutex mutex;
    std::condition_variable changed;
    // 编辑器显隐提交替换下来的姿势/粒子副本：已没有任何其他持有者时，下次提交复用其容量，
    // 免得每次更新都向系统要几十 MB 新内存。最多各留两份。
    std::deque<std::shared_ptr<const SkinPose>> retiredPoses;
    std::deque<std::shared_ptr<const ParticleFrameData>> retiredParticles;
    // 预备好的更新（见 RenderPreparedUpdatePlugin.h），最多留两份；提交时取走。
    std::deque<PreparedEditorUpdate> prepared;
    std::uint64_t nextPreparedTicket = 0;
    // 带变化清单预备过的最近几帧（见 SkinPoseChanges.h），整体替换、不原地修改。
    std::shared_ptr<const SkinPoseChangeHistory> poseChanges;
    std::atomic<bool> closing{false}, workerExited{false};
    bool warp = false, captureActive = false;
    std::uint64_t adapterLuid = 0; // 创建时取下的显卡选择，之后改设置不影响已建渲染器。
    FrameState state;
    War3RenderStatusV2 status{sizeof(War3RenderStatusV2)};
    std::vector<std::uint8_t> pixels;
    // 推迟截图：宿主开关；最近一次推迟截图的票据、状态（0 未就绪、1 已就绪、2 失效）与像素（mutex 保护）。
    bool deferCapturePixels = false;
    std::uint64_t deferredTicket = 0;
    std::uint32_t deferredState = 2;
    std::vector<std::uint8_t> deferredPixels;
    War3RenderCaptureInfoV2 captureInfo{sizeof(War3RenderCaptureInfoV2)};
    War3RenderViewInfoV2 viewInfo{sizeof(War3RenderViewInfoV2)};
    War3RenderCapturedFrameV2 capturedFrame{sizeof(War3RenderCapturedFrameV2)};
    War3RenderTerrainGridCaptureFactsV2 capturedGridFacts{sizeof(War3RenderTerrainGridCaptureFactsV2)};
    War3RenderSkinStatusV2 skinStatus{sizeof(War3RenderSkinStatusV2)};
    War3RenderSkinnedCapturedFrameV2 capturedSkinFrame{sizeof(War3RenderSkinnedCapturedFrameV2)};
    War3RenderParticleCapturedFrameV2 capturedParticleFrame{sizeof(War3RenderParticleCapturedFrameV2)};
    War3RenderEditorCapturedFrameV2 capturedPresentationFrame{sizeof(War3RenderEditorCapturedFrameV2)};
    War3RenderEditorCompletedFrameV2 completedEditorFrame{sizeof(War3RenderEditorCompletedFrameV2)};
    War3RenderLayeredCapturedFrameV2 capturedLayeredFrame{sizeof(War3RenderLayeredCapturedFrameV2)};
    std::shared_ptr<const ModelSceneLayers> completedLayers;
    std::vector<War3RenderModelLayerStatusV2> layerStatuses;
    std::shared_ptr<const ModelScene> completedModelRequest;
    std::shared_ptr<const SkinPose> completedPoseRequest;
    std::shared_ptr<const ParticleSceneData> completedParticleScene;
    std::shared_ptr<const ParticleFrameData> completedParticleFrame;
    std::shared_ptr<const EditorVisibility> completedVisibilityRequest;
    std::shared_ptr<const std::vector<War3RenderModelInstanceV2>> completedInstanceRequest;
    std::uint64_t completedModelEpoch = 0;
    std::uint64_t nextRosterTicket = 0;
    std::array<War3RenderInstanceRosterResultV2, 64> rosterResults{};
    std::array<War3RenderFrameMetricsV2, WAR3_RENDER_FRAME_METRICS_RING_CAPACITY> frameMetrics{};
    // 与 frameMetrics 同下标：该帧 GPU 时间戳序号，0＝未计时或已回填。
    std::array<std::uint64_t, WAR3_RENDER_FRAME_METRICS_RING_CAPACITY> frameMetricGpuSerials{};
    std::size_t metricsFirst = 0, metricsCount = 0;
    std::array<char, 256> metricsAdapterName{};
    std::uint32_t metricsFeatureLevel = 0, metricsSoftware = 0;
    // 太阳阴影：最近发布的一帧事实。画了阴影且在计时的帧按 GPU 计时序号暂存，时间戳读出后才发布，
    // 计时不会贴到别的帧上；较旧的帧不覆盖较新的。
    War3RenderSunShadowStatusV2 sunShadowStatus{sizeof(War3RenderSunShadowStatusV2)};
    std::array<std::pair<std::uint64_t, War3RenderSunShadowStatusV2>, 16> pendingSunShadows{};
    void PublishSunShadows(const War3RenderSunShadowStatusV2& facts) noexcept {
        if (facts.frameCount >= sunShadowStatus.frameCount) sunShadowStatus = facts;
    }
    // 点光：同样按 GPU 计时序号暂存画了立方阴影的帧。
    War3RenderPointLightStatusV2 pointLightStatus{sizeof(War3RenderPointLightStatusV2)};
    std::array<std::pair<std::uint64_t, War3RenderPointLightStatusV2>, 16> pendingPointLights{};
    void PublishPointLights(const War3RenderPointLightStatusV2& facts) noexcept {
        if (facts.frameCount >= pointLightStatus.frameCount) pointLightStatus = facts;
    }
#ifdef WAR3_RENDER_TEST_FAULTS
    std::atomic<std::uint32_t> testFault{0};
    std::atomic<bool> testRosterGateReached{false};
    std::array<std::uint64_t, 7> completedAssetResources{};
    std::array<std::uint64_t, 16> completedTerrainGridResources{};
    War3RenderTerrainGridCaptureFactsV2 completedTerrainGridTestFacts{};
#endif
    std::int32_t skinUploadResult = 0;
    std::int32_t visibilityUploadResult = 0;
    std::uint64_t captureDone = 0;
    std::thread thread;
    explicit Renderer(const War3RenderCreateInfoV2& info) {
        state.width = info.width; state.height = info.height; warp = info.forceWarp != 0;
        adapterLuid = renderAdapterLuid.load();
        status.width = info.width; status.height = info.height;
        status.software = warp ? 1u : 0u;
        thread = std::thread([this] { Run(); });
    }
    ~Renderer() {
        { std::lock_guard lock(mutex); closing = true; }
        changed.notify_all();
        if (thread.joinable()) {
            {
                // DXGI 可同步 SendMessage 到 HWND 所属线程。只处理 sent messages，
                // 不取走/派发 Qt posted events、用户输入或 DeferredDelete，避免普通 join 互等。
                // 即使最新请求已 detach，worker 仍可能处理上一 HWND，不能只检查 state.window。
                // https://learn.microsoft.com/en-us/windows/win32/direct3darticles/dxgi-best-practices
                const HANDLE worker = static_cast<HANDLE>(thread.native_handle());
                while (!workerExited.load(std::memory_order_acquire)) {
                    const DWORD waited = MsgWaitForMultipleObjectsEx(1, &worker, INFINITE, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
                    if (waited == WAIT_OBJECT_0) break;
                    MSG message{};
                    (void)PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
                    if (waited == WAIT_FAILED) Sleep(1); // 使用退出标记兜底，不能无限空转或卸载仍在执行的 DLL。
                }
            }
            thread.join();
        }
    }
    void ReportFailure(HRESULT error, std::uint64_t captured, const char* reason = nullptr) {
        std::lock_guard lock(mutex);
        status.result = static_cast<std::int32_t>(error);
        status.deviceReady = 0;
        // 后端写明了原因（如 Vulkan 设备不满足要求）时只给原因，代码仍在 status.result。
        if (reason && *reason) std::snprintf(status.message, sizeof(status.message), "%s", reason);
        else std::snprintf(status.message, sizeof(status.message), "%s（%s 代码 0x%08lX）", PlainFailure(error), kBackendName,
            static_cast<unsigned long>(error));
        pixels.clear(); captureDone = captured;
        for (auto& ticket : rosterResults) if (ticket.state == WAR3_RENDER_ROSTER_QUEUED) {
            ticket.state = WAR3_RENDER_ROSTER_REJECTED; ticket.result = static_cast<std::int32_t>(error);
        }
        state.roster.reset();
        changed.notify_all();
    }
    void Run() noexcept {
        struct Exited { std::atomic<bool>& value; ~Exited() { value.store(true, std::memory_order_release); } } exited{workerExited};
        try {
            RenderScene scene;
#ifdef WAR3_RENDER_TEST_FAULTS
            scene.SetTestFaultSource(&testFault);
#endif
            HRESULT failure = scene.Initialize(warp, adapterLuid);
            const bool adapterFallback = scene.AdapterFallback();
            {
                std::lock_guard lock(mutex);
                metricsAdapterName = scene.AdapterName();
                metricsFeatureLevel = scene.FeatureLevel();
                metricsSoftware = scene.SoftwareDevice() ? 1u : 0u;
            }
            std::uint64_t lastRequest = 0;
            std::shared_ptr<const Mesh> mesh = std::make_shared<Mesh>();
            std::shared_ptr<const ModelScene> models = std::make_shared<ModelScene>();
            HRESULT modelError = S_OK;
            std::shared_ptr<const ModelScene> attemptedModels;
            std::shared_ptr<const SkinPose> attemptedPose;
            std::shared_ptr<const ParticleSceneData> particles, attemptedParticles;
            std::shared_ptr<const ParticleFrameData> attemptedParticleFrame;
            std::shared_ptr<const Environment> environment; // 设备初始化已写入默认环境
            HRESULT environmentError = S_OK;
            std::shared_ptr<const War3Map::Render::TerrainWaterData> terrainWater;
            HRESULT terrainWaterError = S_OK;
            HRESULT overlayError = S_OK;
            std::shared_ptr<const std::vector<War3RenderModelInstanceV2>> instances;
            std::shared_ptr<const std::vector<War3RenderVertexV2>> overlay = std::make_shared<std::vector<War3RenderVertexV2>>();
            std::uint64_t appliedSceneEpoch = 0;
            HRESULT meshError = S_OK;
            std::vector<RenderScene::GpuTiming> gpuTimings;
            // GPU 时间戳晚一两帧才可读：读出后回填到同一次绘制的完成记录，不改其他字段。
            const auto publishGpuTimings = [&] {
                gpuTimings.clear();
                scene.PollGpuTimings(gpuTimings);
                if (gpuTimings.empty()) return;
                std::lock_guard lock(mutex);
                for (const auto& timing : gpuTimings) {
                    if (auto& pending = pendingSunShadows[timing.serial % pendingSunShadows.size()]; pending.first == timing.serial) {
                        ApplySunShadowTimes(timing, pending.second);
                        PublishSunShadows(pending.second);
                        pending.first = 0;
                    }
                    if (auto& pending = pendingPointLights[timing.serial % pendingPointLights.size()]; pending.first == timing.serial) {
                        ApplyPointLightTimes(timing, pending.second);
                        PublishPointLights(pending.second);
                        pending.first = 0;
                    }
                    for (std::size_t i = 0; i < metricsCount; ++i) {
                        const auto index = (metricsFirst + metricsCount - 1 - i) % frameMetrics.size();
                        if (frameMetricGpuSerials[index] != timing.serial) continue;
                        frameMetricGpuSerials[index] = 0;
                        if (timing.available) {
                            frameMetrics[index].gpuDrawNs = timing.nanoseconds;
                            frameMetrics[index].flags |= WAR3_RENDER_FRAME_METRICS_GPU_TIME_AVAILABLE;
                        }
                        break;
                    }
                }
            };
            // 推迟截图的暂存拷贝：不等待地试取，拷完（或失败、超时）即在同一临界区发布给取回调用。
            const auto collectDeferredCapture = [&] {
                if (!DeferredCapturePending(scene)) return;
                std::vector<std::uint8_t> collected;
                const auto hr = TryCollectDeferredCapture(scene, collected);
                if (hr == S_FALSE) return;
                std::lock_guard lock(mutex);
                if (SUCCEEDED(hr)) { deferredPixels = std::move(collected); deferredState = 1; }
                else { deferredPixels.clear(); deferredState = 2; }
            };
            for (;;) {
                FrameState next;
                bool requested = true;
                {
                    std::unique_lock lock(mutex);
                    const auto ready = [&] { return closing || state.request != lastRequest; };
                    if (SUCCEEDED(failure) && (scene.GpuTimingsPending() || DeferredCapturePending(scene)))
                        requested = changed.wait_for(lock, std::chrono::milliseconds(1), ready);
                    else changed.wait(lock, ready);
                    if (closing) break;
                    if (requested) { next = state; lastRequest = next.request; }
                }
                if (SUCCEEDED(failure)) { publishGpuTimings(); collectDeferredCapture(); }
                if (!requested) continue;
                if (FAILED(failure)) { ReportFailure(failure, next.capture, SceneFailureReason(scene)); continue; }
                const auto uploadStarted = std::chrono::steady_clock::now();
                auto hr = scene.SetTarget(next.window, next.width, next.height);
                if (SUCCEEDED(hr) && mesh != next.mesh) {
                    const auto upload = scene.SetMesh(*next.mesh);
                    if (SUCCEEDED(upload)) {
                        mesh = next.mesh; appliedSceneEpoch = next.sceneEpoch; meshError = S_OK;
                    } else {
                        // SetMesh 的临时资源全部丢弃，仍绘制上一完整场景。保留错误，
                        // 不把旧图的帧回执当新提交成功；后续有效提交可再次尝试。
                        meshError = upload;
                        {
                            std::lock_guard lock(mutex);
                            if (state.mesh == next.mesh) {
                                state.mesh = mesh; ++state.sceneEpoch; ++state.request;
                            }
                        }
                        next.mesh = mesh; next.sceneEpoch = appliedSceneEpoch;
                    }
                }
                if (SUCCEEDED(hr) && next.particles) {
                    if (attemptedParticles != next.particles || attemptedParticleFrame != next.particleFrame) {
                        // 两类候选资源全部就绪才共同发布，姿势成功不能掩盖粒子失败。
                        modelError = models == next.models && particles == next.particles
                            ? scene.SetParticleFrame(*next.skinPose, *next.particleFrame, next.poseChanges.get())
                            : scene.SetParticleModels(*next.models, *next.skinPose, *next.particles, *next.particleFrame);
                        attemptedModels = next.models; attemptedPose = next.skinPose;
                        attemptedParticles = next.particles; attemptedParticleFrame = next.particleFrame;
                        if (SUCCEEDED(modelError)) { models = next.models; particles = next.particles; }
                    }
                } else if (SUCCEEDED(hr) && (attemptedModels != next.models || attemptedParticles)) {
                    // 目标与实际安装分开记录；上传失败不把新CPU指针当作已画出的模型。
                    modelError = scene.SetModels(*next.models, next.skinPose.get());
                    attemptedModels = next.models; attemptedPose = next.skinPose;
                    attemptedParticles.reset(); attemptedParticleFrame.reset();
                    if (SUCCEEDED(modelError)) { models = next.models; particles.reset(); scene.ClearParticles(); }
                }
                if (SUCCEEDED(hr) && !next.particles && models == next.models && next.skinPose && attemptedPose != next.skinPose) {
                    modelError = scene.SetSkinPose(*next.skinPose, next.poseChanges.get());
                    attemptedPose = next.skinPose;
                    if (SUCCEEDED(modelError)) { particles.reset(); scene.ClearParticles(); }
                }
                if (SUCCEEDED(hr) && models == next.models && instances != next.instances) {
                    if (next.instances && SUCCEEDED(modelError)) modelError = scene.SetModelInstances(*next.instances);
                    instances = next.instances;
                }
                // 纯呈现状态不写实例/矩阵/粒子缓冲；只有整对模型与粒子成功安装后才采用本掩码。
                HRESULT visibilityError = modelError;
                if (SUCCEEDED(hr) && SUCCEEDED(modelError) && models == next.models)
                    visibilityError = scene.SetEditorVisibility(next.visibility);
                if (SUCCEEDED(hr) && overlay != next.overlay) {
                    overlayError = scene.SetOverlay(*next.overlay); // 失败时不画叠加，不影响场景
                    overlay = next.overlay;
                }
                if (SUCCEEDED(hr) && environment != next.environment) {
                    // 阴影图上传失败时保留上一组环境继续绘制，状态行给出原因。
                    environmentError = scene.SetEnvironment(*next.environment);
                    environment = next.environment;
                }
                if (SUCCEEDED(hr) && terrainWater != next.terrainWater) {
                    terrainWaterError = UploadTerrainWater(scene, next); // 失败时保留上一份水面，状态行给出原因
                    terrainWater = next.terrainWater;
                }
                std::shared_ptr<const RosterCandidate> installedRoster;
                if (SUCCEEDED(hr) && next.roster) {
                    const auto roster = next.roster;
                    std::unique_ptr<RenderScene::PreparedInstanceRoster> prepared;
                    const auto oldSkin = scene.SkinStatus();
                    auto rosterError = models == roster->baseModels && SUCCEEDED(modelError)
                        && SUCCEEDED(visibilityError) && oldSkin.sceneVersion == roster->expected.sceneVersion
                        && oldSkin.contentVersion == roster->expected.contentVersion
                        ? roster->models
                            ? scene.PrepareAssetRoster(roster->models, roster->pose, roster->particleAssets,
                                roster->particleFrame, roster->visibility, prepared)
                            : scene.PrepareInstanceRoster(roster->pose, *roster->baseModels,
                                roster->particleFrame, roster->visibility, prepared) : E_INVALIDARG;
#ifdef WAR3_RENDER_TEST_FAULTS
                    if (testFault.load() == 6) {
                        testRosterGateReached.store(true);
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                        while (testFault.load() == 6 && !closing && std::chrono::steady_clock::now() < deadline)
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        testRosterGateReached.store(false);
                    }
#endif
                    std::lock_guard lock(mutex);
                    auto& ticket = rosterResults[(roster->ticket - 1) % rosterResults.size()];
                    if (state.roster != roster || !RosterBaseMatches(state, *roster)) {
                        if (ticket.ticket == roster->ticket && ticket.state == WAR3_RENDER_ROSTER_QUEUED) {
                            ticket.state = WAR3_RENDER_ROSTER_SUPERSEDED; ticket.result = kTimeout;
                        }
                        if (state.roster == roster) { state.roster.reset(); ++state.request; }
                    } else if (FAILED(rosterError)) {
                        ticket.state = WAR3_RENDER_ROSTER_REJECTED; ticket.result = static_cast<std::int32_t>(rosterError);
                        state.roster.reset(); ++state.request;
                    } else {
                        // 唯一发布点：CAS之后只有noexcept GPU拥有者swap及CPU shared_ptr/标量替换。
                        scene.PublishInstanceRoster(*prepared);
                        if (roster->models) {
                            state.models = roster->models; state.particles = roster->particleAssets;
                            state.assetIdentity = roster->candidateAssetIdentity;
                        }
                        state.skinLayout = roster->layout; state.skinPose = roster->pose; state.poseChanges.reset();
                        state.particleFrame = roster->particleFrame; state.visibility = roster->visibility;
                        state.instances.reset(); state.instanceRawcodes = roster->rawcodes; ++state.modelEpoch;
                        state.lastSkinSceneVersion = roster->pose->sceneVersion;
                        state.lastPresentationRevision = roster->visibility->status.presentationRevision;
                        state.modelLayers = roster->layers; ++state.layersRevision;
                        state.roster.reset(); ++state.request;
                        // 相机/表面可能已更新；本次Draw仍明确使用next中实际安装的视图身份。
                        next.skinLayout = state.skinLayout; next.skinPose = state.skinPose;
                        next.models = state.models; next.particles = state.particles; next.assetIdentity = state.assetIdentity;
                        next.particleFrame = state.particleFrame; next.visibility = state.visibility;
                        next.instances.reset(); next.instanceRawcodes = state.instanceRawcodes; next.modelEpoch = state.modelEpoch;
                        next.modelLayers = state.modelLayers; next.layersRevision = state.layersRevision;
                        models = attemptedModels = next.models; particles = attemptedParticles = next.particles;
                        attemptedPose = next.skinPose; attemptedParticleFrame = next.particleFrame;
                        modelError = visibilityError = S_OK; instances.reset();
                        installedRoster = roster;
                    }
                    next.roster.reset();
                }
                std::vector<std::uint8_t> captured;
                if (SUCCEEDED(hr)) scene.SetModelLayers(*next.modelLayers);
                const auto uploadCpuNs = CpuNanoseconds(std::chrono::steady_clock::now() - uploadStarted);
                std::uint64_t completed;
                { std::lock_guard lock(mutex); completed = captureDone; }
                const bool capture = next.capture > completed;
                const bool deferCapture = kDeferredCapture && capture && next.captureDeferred;
                float viewProjection[16]{};
                RenderScene::DrawTimings drawTimings;
                if (SUCCEEDED(hr)) {
                    scene.SetProjection(next.projection);
                    ApplySunShadows(scene, next);
                    ApplyTerrainLight(scene, next);
                    ApplySkyLight(scene, next);
                    ApplyTerrainWaterFrame(scene, next);
                    ApplyPointLights(scene, next);
                    hr = DrawScene(scene, next.camera, capture ? &captured : nullptr, closing, viewProjection, &drawTimings, deferCapture);
                }
                if (FAILED(hr)) { failure = hr; ReportFailure(hr, next.capture, SceneFailureReason(scene)); continue; }
                {
                    std::lock_guard lock(mutex);
                    status.deviceReady = 1;
                    // 较新场景已在排队时，不让被取代提交的上传错误提前终止新 capture。
                    status.result = state.mesh == next.mesh ? static_cast<std::int32_t>(meshError) : 0;
                    status.width = next.width; status.height = next.height;
                    status.documentRevision = next.mesh->revision;
                    ++status.frameCount;
                    completedLayers = next.modelLayers;
                    layerStatuses = scene.ModelLayerStatuses();
                    for (auto& layer : layerStatuses) layer.skin.frameCount = status.frameCount;
                    skinStatus = scene.SkinStatus(); skinStatus.frameCount = status.frameCount;
                    completedModelRequest = next.models; completedPoseRequest = next.skinPose;
                    completedParticleScene = next.particles; completedParticleFrame = next.particleFrame;
                    completedVisibilityRequest = next.visibility; completedInstanceRequest = next.instances;
                    completedModelEpoch = next.modelEpoch; visibilityUploadResult = static_cast<std::int32_t>(visibilityError);
#ifdef WAR3_RENDER_TEST_FAULTS
                    completedAssetResources = scene.TestAssetResources();
                    completedTerrainGridResources = scene.TestTerrainGridResources();
                    completedTerrainGridTestFacts = scene.TerrainGridFacts();
#endif
                    skinUploadResult = static_cast<std::int32_t>(modelError);
                    skinStatus.result = skinUploadResult;
                    viewInfo = {sizeof(War3RenderViewInfoV2), next.width, next.height, status.frameCount,
                        next.mesh->revision, next.surfaceEpoch, next.sceneEpoch, next.viewEpoch, {}};
                    std::copy_n(viewProjection, 16, viewInfo.viewProjection);
                    completedEditorFrame = {sizeof(War3RenderEditorCompletedFrameV2), viewInfo, next.camera,
                        skinStatus, scene.ParticleStatus(), next.visibility && SUCCEEDED(visibilityError)
                            ? next.visibility->status : War3RenderEditorPresentationStatusV2{sizeof(War3RenderEditorPresentationStatusV2)}};
                    if (installedRoster) {
                        auto& ticket = rosterResults[(installedRoster->ticket - 1) % rosterResults.size()];
                        if (ticket.ticket == installedRoster->ticket && ticket.state == WAR3_RENDER_ROSTER_QUEUED) {
                            if (state.models != next.models || state.skinPose != next.skinPose
                                || state.particleFrame != next.particleFrame || state.visibility != next.visibility
                                || state.modelEpoch != next.modelEpoch || state.modelLayers != next.modelLayers
                                || state.layersRevision != next.layersRevision) {
                                ticket.state = WAR3_RENDER_ROSTER_SUPERSEDED; ticket.result = kTimeout;
                            } else {
                                ticket.state = WAR3_RENDER_ROSTER_COMPLETED; ticket.result = 0;
                                ticket.completed = completedEditorFrame;
                            }
                        }
                    }
                    War3RenderFrameMetricsV2 metrics{};
                    metrics.structSize = sizeof(metrics);
                    metrics.flags = WAR3_RENDER_FRAME_METRICS_DRAW_COMPLETED;
                    metrics.result = FAILED(meshError) ? static_cast<std::int32_t>(meshError)
                        : FAILED(modelError) ? static_cast<std::int32_t>(modelError)
                        : FAILED(visibilityError) ? static_cast<std::int32_t>(visibilityError)
                        : FAILED(environmentError) ? static_cast<std::int32_t>(environmentError)
                        : FAILED(terrainWaterError) ? static_cast<std::int32_t>(terrainWaterError)
                        : static_cast<std::int32_t>(overlayError);
                    for (const auto& layer : layerStatuses)
                        if (!metrics.result && layer.result < 0) metrics.result = layer.result;
                    if (!metrics.result) metrics.flags |= WAR3_RENDER_FRAME_METRICS_UPLOAD_VALID;
                    if (next.window) metrics.flags |= WAR3_RENDER_FRAME_METRICS_WINDOW_ATTACHED;
                    if (drawTimings.presentResult == DXGI_STATUS_OCCLUDED)
                        metrics.flags |= WAR3_RENDER_FRAME_METRICS_PRESENT_OCCLUDED;
                    if (capture) metrics.flags |= WAR3_RENDER_FRAME_METRICS_READBACK;
                    metrics.presentResult = static_cast<std::int32_t>(drawTimings.presentResult);
                    metrics.completedSteadyNs = drawTimings.completedSteadyNs;
                    metrics.uploadCpuNs = uploadCpuNs; metrics.drawCpuNs = drawTimings.drawCpuNs;
                    metrics.presentCpuNs = drawTimings.presentCpuNs; metrics.readbackCpuNs = drawTimings.readbackCpuNs;
                    metrics.completed = completedEditorFrame;
                    // 指针/目标可已被更新；统计只从当前实际安装的 GPU 场景与显隐掩码取得。
                    metrics.completed.presentation = scene.EditorVisibilityStatus();
                    metrics.modelInstanceCount = scene.ModelInstanceCount();
                    metrics.particleDrawCount = metrics.completed.particles.drawCount;
                    metrics.visibleModelInstanceCount = metrics.completed.presentation.presentationRevision
                        ? metrics.completed.presentation.visibleInstanceCount : metrics.modelInstanceCount;
                    metrics.visibleParticleDrawCount = metrics.completed.presentation.presentationRevision
                        ? metrics.completed.presentation.visibleParticleDrawCount : metrics.particleDrawCount;
                    const auto metricIndex = (metricsFirst + metricsCount) % frameMetrics.size();
                    frameMetrics[metricIndex] = metrics;
                    frameMetricGpuSerials[metricIndex] = drawTimings.gpuSerial;
                    {
                        auto shadowFacts = SunShadowFacts(drawTimings);
                        shadowFacts.frameCount = status.frameCount;
                        if ((shadowFacts.flags & WAR3_RENDER_SUN_SHADOWS_DRAWN) && drawTimings.gpuSerial)
                            pendingSunShadows[drawTimings.gpuSerial % pendingSunShadows.size()] = {drawTimings.gpuSerial, shadowFacts};
                        else PublishSunShadows(shadowFacts);
                        auto pointFacts = PointLightFacts(drawTimings);
                        pointFacts.frameCount = status.frameCount;
                        if ((pointFacts.flags & WAR3_RENDER_POINT_LIGHTS_SHADOW_DRAWN) && drawTimings.gpuSerial)
                            pendingPointLights[drawTimings.gpuSerial % pendingPointLights.size()] = {drawTimings.gpuSerial, pointFacts};
                        else PublishPointLights(pointFacts);
                    }
                    if (metricsCount < frameMetrics.size()) ++metricsCount;
                    else metricsFirst = (metricsFirst + 1) % frameMetrics.size();
                    if (FAILED(meshError)) std::snprintf(status.message, sizeof(status.message),
                        "Scene upload failed: 0x%08lX; previous scene retained", static_cast<unsigned long>(meshError));
                    else if (FAILED(modelError)) std::snprintf(status.message, sizeof(status.message),
                        "Model upload failed: 0x%08lX; previous models retained", static_cast<unsigned long>(modelError));
                    else if (FAILED(environmentError)) std::snprintf(status.message, sizeof(status.message),
                        "Environment upload failed: 0x%08lX; previous environment retained",
                        static_cast<unsigned long>(environmentError));
                    else if (FAILED(terrainWaterError)) std::snprintf(status.message, sizeof(status.message),
                        "Terrain water upload failed: 0x%08lX; previous water retained",
                        static_cast<unsigned long>(terrainWaterError));
                    else std::snprintf(status.message, sizeof(status.message), "%s / %s%s",
                        warp ? War3Map::Render::kRenderStatusD3D11Warp : kHardwareStatus,
                        next.mesh->terrain ? "terrain base layer" : "height colors",
                        adapterFallback ? War3Map::Render::kRenderAdapterFallbackMessage : "");
                    if (capture) {
                        // 推迟截图：像素留在暂存拷贝，票据记下待取（替换未取走的旧票据）；回执照常同次发布。
                        if (deferCapture) {
                            pixels.clear(); deferredPixels.clear(); deferredTicket = next.capture; deferredState = 0;
                        } else pixels = std::move(captured);
                        captureDone = next.capture;
                        captureInfo = {sizeof(War3RenderCaptureInfoV2), next.width, next.height,
                            status.frameCount, next.mesh->revision, next.capture};
                        // 和 pixels 在同一临界区保存。普通后续帧只能更新 viewInfo，
                        // 不能把新相机/矩阵贴到上一次读回像素的身份上。
                        capturedFrame = {sizeof(War3RenderCapturedFrameV2), captureInfo, viewInfo, next.camera};
                        // 事实来自已原子安装的GPU owner，不从可能上传失败的next.mesh拼统计。
                        capturedGridFacts = SUCCEEDED(meshError) ? scene.TerrainGridFacts()
                            : War3RenderTerrainGridCaptureFactsV2{};
                        capturedGridFacts.structSize = sizeof(capturedGridFacts);
                        capturedGridFacts.view = viewInfo;
                        capturedSkinFrame = {sizeof(War3RenderSkinnedCapturedFrameV2), capturedFrame, skinStatus};
                        capturedParticleFrame = {sizeof(War3RenderParticleCapturedFrameV2), capturedSkinFrame, scene.ParticleStatus()};
                        capturedPresentationFrame = {sizeof(War3RenderEditorCapturedFrameV2), capturedFrame, skinStatus,
                            scene.ParticleStatus(), next.visibility && SUCCEEDED(visibilityError)
                                ? next.visibility->status : War3RenderEditorPresentationStatusV2{sizeof(War3RenderEditorPresentationStatusV2)}};
                        capturedLayeredFrame = {};
                        capturedLayeredFrame.structSize = sizeof(capturedLayeredFrame);
                        capturedLayeredFrame.layerCount = static_cast<std::uint32_t>(layerStatuses.size());
                        capturedLayeredFrame.layersRevision = next.layersRevision;
                        capturedLayeredFrame.world = capturedPresentationFrame;
                        std::copy(layerStatuses.begin(), layerStatuses.end(), capturedLayeredFrame.layers);
                    }
                }
                changed.notify_all();
            }
        } catch (...) {
            std::uint64_t captured;
            { std::lock_guard lock(mutex); captured = state.capture; }
            ReportFailure(E_FAIL, captured);
        }
    }
};
bool SizeValid(std::uint32_t width, std::uint32_t height) { return width > 0 && height > 0 && width <= kMaxSize && height <= kMaxSize; }
template<class Operation>
std::int32_t Update(War3RendererHandle handle, Operation operation) noexcept {
    if (!handle) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        { std::lock_guard lock(renderer.mutex); operation(renderer.state); ++renderer.state.request; }
        renderer.changed.notify_all();
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
War3RendererHandle WAR3_RENDER_CALL Create(const War3RenderCreateInfoV2* info) noexcept {
    if (!info || info->structSize != sizeof(*info) || !SizeValid(info->width, info->height) || info->forceWarp > 1) return nullptr;
    try { return new Renderer(*info); } catch (...) { return nullptr; }
}
void WAR3_RENDER_CALL Destroy(War3RendererHandle renderer) noexcept { try { delete static_cast<Renderer*>(renderer); } catch (...) {} }
std::int32_t WAR3_RENDER_CALL Attach(War3RendererHandle renderer, void* window) noexcept {
    if (window && !IsWindow(static_cast<HWND>(window))) return kInvalid;
    return Update(renderer, [window](auto& state) { state.window = static_cast<HWND>(window); ++state.surfaceEpoch; });
}
std::int32_t WAR3_RENDER_CALL Resize(War3RendererHandle renderer, std::uint32_t width, std::uint32_t height) noexcept {
    if (!SizeValid(width, height)) return kInvalid;
    return Update(renderer, [=](auto& state) { state.width = width; state.height = height; ++state.surfaceEpoch; });
}
bool Coordinate(float value) { return std::isfinite(value) && std::abs(value) <= 1.0e7f; }
std::int32_t WAR3_RENDER_CALL SetCamera(War3RendererHandle renderer, const War3RenderCameraV2* camera) noexcept {
    if (!camera || camera->structSize != sizeof(*camera) || !Coordinate(camera->targetX) || !Coordinate(camera->targetY) ||
        !Coordinate(camera->targetZ) || !Coordinate(camera->yawRadians) || !std::isfinite(camera->pitchRadians) ||
        !std::isfinite(camera->distance) || camera->distance < 16 || camera->distance > 400000 ||
        camera->pitchRadians < 0.05f || camera->pitchRadians > 1.5f) return kInvalid;
    return Update(renderer, [camera](auto& state) { state.camera = *camera; ++state.viewEpoch; });
}
// mode=DEFAULT 回到旧投影；PERSPECTIVE 的参数范围见 RenderPluginViewportLighting.h。无效输入保留旧投影。
std::int32_t WAR3_RENDER_CALL SetCameraProjection(War3RendererHandle renderer,
    const War3RenderCameraProjectionV2* projection) noexcept {
    if (!projection || projection->structSize != sizeof(*projection)) return kInvalid;
    auto value = *projection;
    if (value.mode == WAR3_RENDER_PROJECTION_DEFAULT) {
        value = {sizeof(value), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
    } else if (value.mode != WAR3_RENDER_PROJECTION_PERSPECTIVE
        || !std::isfinite(value.verticalFovRadians) || !std::isfinite(value.aspect)
        || !std::isfinite(value.nearZ) || !std::isfinite(value.farZ)
        || !(value.verticalFovRadians > 0 && value.verticalFovRadians < 3.14159265f)
        || !(value.aspect == 0 || (value.aspect >= 0.1f && value.aspect <= 10.0f))
        || !(value.nearZ > 0 && value.nearZ < value.farZ && value.farZ <= 1.0e7f)) return kInvalid;
    return Update(renderer, [value](auto& state) { state.projection = value; ++state.viewEpoch; });
}
std::int32_t WAR3_RENDER_CALL GetViewportLightingCapabilities(War3RendererHandle renderer, std::uint32_t* flags) noexcept {
    if (!renderer || !flags) return kInvalid;
    *flags = WAR3_RENDER_VIEWPORT_CAP_PROJECTION | WAR3_RENDER_VIEWPORT_CAP_INSTANCE_ATTRIBUTES
        | (kTerrainGridUnlit ? WAR3_RENDER_VIEWPORT_CAP_TERRAIN_GRID_UNLIT : 0u)
        | (kSunShadows ? WAR3_RENDER_VIEWPORT_CAP_SUN_SHADOWS : 0u)
        | (kTerrainLight ? WAR3_RENDER_VIEWPORT_CAP_TERRAIN_LIGHT : 0u)
        | (kPointLights ? WAR3_RENDER_VIEWPORT_CAP_POINT_LIGHTS : 0u)
        | (kSkyLight ? WAR3_RENDER_VIEWPORT_CAP_SKY_LIGHT : 0u)
        | (kTerrainWater ? WAR3_RENDER_VIEWPORT_CAP_TERRAIN_WATER : 0u);
    return 0;
}
// 太阳阴影设置的范围见 RenderPluginSunShadows.h；enabled=0 时其余字段不读。
bool ValidSunShadows(const War3RenderSunShadowsV2& value) noexcept {
    const auto direction = [](const float (&v)[3]) {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2])
            && static_cast<double>(v[0]) * v[0] + static_cast<double>(v[1]) * v[1] + static_cast<double>(v[2]) * v[2] > 1e-12;
    };
    const auto unit = [](float v) { return std::isfinite(v) && v >= 0.0f && v <= 1.0f; };
    const auto resolution = value.shadowResolution;
    return direction(value.castDirection) && direction(value.fallbackDirection) && unit(value.shadowStrength)
        && unit(value.shadowTint[0]) && unit(value.shadowTint[1]) && unit(value.shadowTint[2])
        && value.cascadeCount >= 1 && value.cascadeCount <= 4
        && std::isfinite(value.maxDistance) && value.maxDistance > 0.0f && value.maxDistance <= 1.0e6f
        && unit(value.receiverBias)
        && std::isfinite(value.cascadeBlendRange) && value.cascadeBlendRange >= 0.0f && value.cascadeBlendRange <= 1.0e5f
        && value.debugMode <= 3
        && (resolution == 0 || resolution == 512 || resolution == 1024 || resolution == 2048 || resolution == 4096)
        && value.groundHintValid <= 1 && (!value.groundHintValid || Coordinate(value.groundHintZ))
        && value.reserved[0] == 0 && value.reserved[1] == 0;
}
std::int32_t WAR3_RENDER_CALL SetSunShadows(War3RendererHandle renderer, const War3RenderSunShadowsV2* settings) noexcept {
    if (!kSunShadows || !renderer || !settings || settings->structSize != sizeof(*settings) || settings->enabled > 1) return kInvalid;
    auto value = *settings;
    if (!value.enabled) value = War3RenderSunShadowsV2{sizeof(value)};
    else if (!ValidSunShadows(value)) return kInvalid;
    return Update(renderer, [value](auto& state) { state.sunShadows = value; ++state.sunShadowsRevision; });
}
std::int32_t WAR3_RENDER_CALL GetSunShadowStatus(War3RendererHandle renderer, War3RenderSunShadowStatusV2* output) noexcept {
    if (!renderer || !output || output->structSize < sizeof(*output)) return kInvalid;
    auto& owner = *static_cast<Renderer*>(renderer);
    War3RenderSunShadowStatusV2 status;
    { std::lock_guard lock(owner.mutex); status = owner.sunShadowStatus; }
    status.structSize = sizeof(status);
    std::memcpy(output, &status, sizeof(status)); // 更大的结构只写已知前缀
    return 0;
}
// 点光灯表的范围见 RenderPluginPointLights.h（数值上限是插件的安全边界，宿主先逐盏筛掉超界的灯）。
bool ValidPointLights(const War3RenderPointLightsV2& value) noexcept {
    const auto bounded = [](float v, float low, float high) { return std::isfinite(v) && v >= low && v <= high; };
    const auto resolution = value.shadowResolution;
    if (value.structSize != sizeof(value) || value.count > WAR3_RENDER_POINT_LIGHT_MAX
        || (value.flags & ~(WAR3_RENDER_POINT_LIGHTS_ENABLED | WAR3_RENDER_POINT_LIGHTS_SHADOWS)) != 0
        || !(resolution == 128 || resolution == 256 || resolution == 512 || resolution == 1024 || resolution == 2048)
        || !bounded(value.shadowBias, 0.0f, 10.0f) || value.shadowMaxLights < 1 || value.shadowMaxLights > 4
        || value.reserved[0] || value.reserved[1]) return false;
    for (std::uint32_t i = 0; i < value.count; ++i) {
        const auto& light = value.lights[i];
        if (!Coordinate(light.position[0]) || !Coordinate(light.position[1]) || !Coordinate(light.position[2])
            || !bounded(light.range, 1.0f, 1.0e6f) || !bounded(light.intensity, 0.0f, 1.0e4f) || !bounded(light.shadowIntensity, 0.0f, 1.0f)
            || light.reserved[0] || light.reserved[1] || light.reserved[2]) return false;
        for (const auto component : light.color) if (!bounded(component, 0.0f, 1.0e4f)) return false;
    }
    return true;
}
// 空指针 = 没有点光；接受（含清空）递增设置序号。
std::int32_t WAR3_RENDER_CALL SetPointLights(War3RendererHandle renderer, const War3RenderPointLightsV2* lights) noexcept {
    if (!kPointLights || !renderer) return kInvalid;
    std::optional<War3RenderPointLightsV2> value;
    if (lights) {
        if (!ValidPointLights(*lights)) return kInvalid;
        value = *lights;
        for (auto i = value->count; i < WAR3_RENDER_POINT_LIGHT_MAX; ++i) value->lights[i] = {}; // 其余项不读，也不留着
    }
    return Update(renderer, [value](auto& state) { state.pointLights = value; ++state.pointLightsRevision; });
}
std::int32_t WAR3_RENDER_CALL GetPointLightStatus(War3RendererHandle renderer, War3RenderPointLightStatusV2* output) noexcept {
    if (!renderer || !output || output->structSize < sizeof(*output)) return kInvalid;
    auto& owner = *static_cast<Renderer*>(renderer);
    War3RenderPointLightStatusV2 status;
    { std::lock_guard lock(owner.mutex); status = owner.pointLightStatus; }
    status.structSize = sizeof(status);
    std::memcpy(output, &status, sizeof(status)); // 更大的结构只写已知前缀
    return 0;
}
// 实例属性深拷贝：count 条、reserved 为 0；count 为 0 时允许空指针。失败返回 false。
bool CopyInstanceAttributes(const War3RenderInstanceAttributeV2* attributes, std::uint32_t count, InstanceRawcodes& output) {
    if (count && !attributes) return false;
    auto rawcodes = std::make_shared<std::vector<std::uint32_t>>();
    rawcodes->reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        if (attributes[index].reserved) return false;
        rawcodes->push_back(attributes[index].rawcode);
    }
    output = std::move(rawcodes);
    return true;
}
std::int32_t UpdateScene(War3RendererHandle handle, std::shared_ptr<const Mesh> mesh) noexcept {
    return Update(handle, [handle, mesh = std::move(mesh)](auto& state) {
        state.mesh = mesh; ++state.sceneEpoch;
        // 旧的可恢复上传错误不能阻止新提交后的显式 capture 等待。设备故障仍锁存；
        // sceneEpoch 已推进，所以此刻 getViewInfo 只能报告待完成，不能返回旧帧成功。
        auto& status = static_cast<Renderer*>(handle)->status;
        if (status.deviceReady) status.result = 0;
    });
}
std::int32_t WAR3_RENDER_CALL Submit(War3RendererHandle renderer, const War3RenderMeshV2* input) noexcept {
    if (!input || input->structSize != sizeof(*input) || input->vertexCount > kMaxVertices || input->indexCount > kMaxIndices ||
        input->indexCount % 3 != 0 || (input->vertexCount && !input->vertices) || (input->indexCount && !input->indices) ||
        (input->vertexCount == 0) != (input->indexCount == 0)) return kInvalid;
    try {
        auto mesh = std::make_shared<Mesh>();
        mesh->revision = input->documentRevision;
        if (input->vertexCount) {
            mesh->vertices.assign(input->vertices, input->vertices + input->vertexCount);
            mesh->indices.assign(input->indices, input->indices + input->indexCount);
        }
        for (const auto& vertex : mesh->vertices) if (!Coordinate(vertex.x) || !Coordinate(vertex.y) || !Coordinate(vertex.z) ||
            !std::isfinite(vertex.red) || !std::isfinite(vertex.green) || !std::isfinite(vertex.blue) ||
            vertex.red < 0 || vertex.red > 1 || vertex.green < 0 || vertex.green > 1 || vertex.blue < 0 || vertex.blue > 1) return kInvalid;
        for (const auto index : mesh->indices) if (index >= mesh->vertices.size()) return kInvalid;
        return UpdateScene(renderer, std::move(mesh));
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
struct TextureBudget { std::uint64_t perTexture, perChain, total; };
constexpr TextureBudget kTerrainTextureBudget{kMaxTextureBytes, kMaxMipChainBytes, kMaxTextureTotal};
struct TextureChains {
    std::vector<War3RenderTextureMipChainV2> descriptions;
    std::vector<std::vector<War3RenderMipRgbaV2>> levels;
    std::uint64_t descriptorBytes = 0, pixelBytes = 0;
};
// 地表与模型共用的 mip 链校验：描述符先复制再逐级核尺寸/字节/预算，不读取像素。
bool ValidateTextureChains(const War3RenderTextureMipChainV2* input, std::uint32_t count, const TextureBudget& budget,
    TextureChains& output) {
    if (count && !input) return false;
    if (count) output.descriptions.assign(input, input + count);
    output.levels.assign(output.descriptions.size(), {});
    for (std::size_t i = 0; i < output.descriptions.size(); ++i) {
        const auto& texture = output.descriptions[i];
        if (texture.structSize != sizeof(texture) || texture.mipCount == 0 || texture.mipCount > kMaxMipLevels
            || texture.maxSampleMip >= texture.mipCount || !texture.mips
            || texture.atlasColumns == 0 || texture.atlasRows == 0) return false;
        auto& levels = output.levels[i];
        levels.assign(texture.mips, texture.mips + texture.mipCount);
        output.descriptorBytes += static_cast<std::uint64_t>(texture.mipCount) * sizeof(War3RenderMipRgbaV2);
        std::uint64_t chainBytes = 0;
        for (std::size_t level = 0; level < levels.size(); ++level) {
            const auto& mip = levels[level];
            if (mip.structSize != sizeof(mip) || mip.width == 0 || mip.height == 0
                || mip.width > kMaxTextureSize || mip.height > kMaxTextureSize || !mip.rgba
                || mip.rgbaByteCount != static_cast<std::uint64_t>(mip.width) * mip.height * 4
                || mip.rgbaByteCount > budget.perTexture || mip.rgbaByteCount > budget.perChain - chainBytes
                || mip.rgbaByteCount > budget.total - output.pixelBytes) return false;
            if (level != 0) {
                const auto& previous = levels[level - 1];
                if ((previous.width == 1 && previous.height == 1)
                    || mip.width != std::max(1u, previous.width / 2)
                    || mip.height != std::max(1u, previous.height / 2)) return false;
            }
            if (level <= texture.maxSampleMip &&
                (mip.width % texture.atlasColumns != 0 || mip.height % texture.atlasRows != 0)) return false;
            chainBytes += mip.rgbaByteCount; output.pixelBytes += mip.rgbaByteCount;
        }
    }
    return true;
}
std::vector<War3Map::Render::TextureRgba> CopyTextureChains(const TextureChains& chains, std::size_t extraCapacity = 0) {
    std::vector<War3Map::Render::TextureRgba> textures;
    textures.reserve(chains.descriptions.size() + extraCapacity);
    for (std::size_t i = 0; i < chains.descriptions.size(); ++i) {
        const auto& description = chains.descriptions[i];
        War3Map::Render::TextureRgba texture;
        texture.maxSampleMip = description.maxSampleMip;
        texture.atlasColumns = description.atlasColumns; texture.atlasRows = description.atlasRows;
        texture.mips.reserve(chains.levels[i].size());
        for (const auto& level : chains.levels[i]) {
            War3Map::Render::TextureMipRgba mip;
            mip.width = level.width; mip.height = level.height;
            const auto* bytes = static_cast<const std::uint8_t*>(level.rgba);
            mip.rgba.assign(bytes, bytes + static_cast<std::size_t>(level.rgbaByteCount));
            texture.mips.push_back(std::move(mip));
        }
        textures.push_back(std::move(texture));
    }
    return textures;
}
std::uint64_t TextureChainsCapacityBytes(const TextureChains& chains) noexcept {
    std::uint64_t bytes = std::uint64_t(chains.descriptions.capacity()) * sizeof(War3RenderTextureMipChainV2)
        + std::uint64_t(chains.levels.capacity()) * sizeof(std::vector<War3RenderMipRgbaV2>);
    for (const auto& levels : chains.levels) bytes += std::uint64_t(levels.capacity()) * sizeof(War3RenderMipRgbaV2);
    return bytes;
}
template<class Scene> std::uint64_t ResidentTextureBytes(const Scene& scene) noexcept {
    std::uint64_t total = 0;
    for (const auto* page = &scene; page; page = page->staticBase.get())
        for (const auto& texture : page->StaticTextures()) for (const auto& mip : texture.mips) total += mip.rgba.size();
    return total;
}
std::uint64_t ResidentTextureBytes(const ModelScene& scene) noexcept { return scene.TextureBytes(); }
bool CopySkinnedScene(const War3RenderSkinnedModelSceneV2& input, ModelScene& scene) {
    std::uint64_t payload = 0;
    if (!War3Map::Render::CopySkinnedModelInput(input, scene, payload)) return false;
    TextureChains chains;
    if (!ValidateTextureChains(input.textures, input.textureCount,
        TextureBudget{kMaxTextureBytes, kMaxMipChainBytes, kMaxModelTextureTotal}, chains)) return false;
    for (const auto& texture : chains.descriptions) if (texture.atlasColumns != 1 || texture.atlasRows != 1) return false;
    if (payload + chains.descriptorBytes + chains.pixelBytes > kMaxModelBytes) return false;
    scene.textures = CopyTextureChains(chains);
    return true;
}
bool CopyParticleScene(const War3RenderParticleSceneV2& input, ModelSceneLayerData& output) {
    if (input.structSize != sizeof(input) || input.textureCount > 256 || !input.models || !input.initialFrame) return false;
    auto models = std::make_shared<ModelScene>();
    if (!CopySkinnedScene(*input.models, *models)) return false;
    TextureChains chains;
    if (!ValidateTextureChains(input.textures, input.textureCount, kTerrainTextureBudget, chains)) return false;
    for (const auto& texture : chains.descriptions) if (texture.atlasColumns != 1 || texture.atlasRows != 1) return false;
    auto frame = std::make_shared<ParticleFrameData>();
    auto pose = std::make_shared<SkinPose>();
    if (!War3Map::Render::CopyParticleInput(*input.initialFrame, input.textureCount, *frame)
        || !War3Map::Render::CopySkinUpdate(*input.initialFrame->modelPose, *models, *pose)
        || pose->contentVersion != models->initialSkin->contentVersion) return false;
    // 两条发布路径共用完整布局、动态 GEOA 与纹理校验，不能截断可选尾部。
    models->initialSkin = pose;
    auto particles = std::make_shared<ParticleSceneData>();
    particles->textures = CopyTextureChains(chains); particles->initial = frame;
    output.models = std::move(models); output.pose = std::move(pose);
    output.particles = std::move(particles); output.particleFrame = std::move(frame);
    return true;
}
// 复用原提交器验证、复制和原子更新；荒芜入口只追加引用，不能先发布去近似染色的地表。
std::int32_t SubmitTerrainMipsImpl(War3RendererHandle renderer, const War3RenderTerrainMipSceneV2* input,
    const War3RenderTerrainBlightFrameV2* blight) noexcept {
    if (!renderer || !input || input->structSize != sizeof(*input) || input->vertexCount > kMaxTerrainVertices
        || input->indexCount > kMaxTerrainIndices || input->textureCount > kMaxTerrainTextures
        || input->batchCount > kMaxTerrainBatches || input->indexCount % 3 != 0
        || (input->vertexCount == 0) != (input->indexCount == 0)
        || (input->indexCount == 0) != (input->batchCount == 0)
        || (input->vertexCount && !input->vertices) || (input->indexCount && !input->indices)
        || (input->textureCount && !input->textures) || (input->batchCount && !input->batches)
        || (!input->indexCount && input->textureCount)) return kInvalid;
    try {
        // 描述符先复制/验证预算；任何失败都不进入 Update，不发布半份场景。
        TextureChains chains;
        if (!ValidateTextureChains(input->textures, input->textureCount, kTerrainTextureBudget, chains)) return kInvalid;
        const auto& descriptions = chains.descriptions;
        const auto mipDescriptorBytes = chains.descriptorBytes, textureBytes = chains.pixelBytes;
        std::uint64_t payloadBytes = static_cast<std::uint64_t>(input->vertexCount) * sizeof(War3RenderTerrainVertexV2)
            + static_cast<std::uint64_t>(input->indexCount) * sizeof(std::uint32_t)
            + static_cast<std::uint64_t>(input->batchCount) * sizeof(War3RenderTerrainBatchV2)
            + static_cast<std::uint64_t>(input->textureCount) * sizeof(War3RenderTextureMipChainV2)
            + mipDescriptorBytes + textureBytes;
        TextureChains blightChains;
        if (blight) {
            if (blight->baseQuadCount > input->vertexCount / 4
                || blight->blightIndexCount > kMaxTerrainIndices - input->indexCount
                || blight->blightBatchCount > kMaxTerrainBatches - input->batchCount
                || blight->blightBatchCount > WAR3_RENDER_TERRAIN_BLIGHT_MAX_BATCHES
                || blight->blightIndexCount % 6 != 0
                || (blight->blightIndexCount == 0) != (blight->blightBatchCount == 0)) return kInvalid;
            if (blight->blightIndexCount == 0) {
                if (blight->blightIndices || blight->blightBatches || blight->blightTexture) return kInvalid;
            } else {
                if (!blight->baseQuadCount || !blight->blightIndices || !blight->blightBatches || !blight->blightTexture
                    || !ValidateTextureChains(blight->blightTexture, 1, kTerrainTextureBudget, blightChains)) return kInvalid;
                const auto& texture = blightChains.descriptions.front();
                if (texture.atlasColumns != 8 || texture.atlasRows != 4
                    || blightChains.levels.front().front().width / 8 != blightChains.levels.front().front().height / 4
                    || blightChains.pixelBytes > kMaxTextureTotal - textureBytes) return kInvalid;
                // 新索引/两种批次描述符、单链和资格位图全计原预算；不是每个pass各领一份。
                payloadBytes += std::uint64_t(blight->blightIndexCount) * sizeof(std::uint32_t)
                    + std::uint64_t(blight->blightBatchCount)
                        * (sizeof(War3RenderTerrainBlightBatchV2) + sizeof(War3RenderTerrainBatchV2))
                    + sizeof(War3RenderTextureMipChainV2) + blightChains.descriptorBytes + blightChains.pixelBytes
                    + blight->baseQuadCount;
            }
        }
        if (payloadBytes > kMaxTerrainBytes) return kInvalid;
        auto mesh = std::make_shared<Mesh>();
        mesh->terrain = true; mesh->revision = input->documentRevision;
        if (input->vertexCount) {
            // 一次预留最终数组，追加pass不能制造整份旧索引/批次的reallocation暂存。
            mesh->indices.reserve(std::size_t(input->indexCount) + (blight ? blight->blightIndexCount : 0));
            mesh->batches.reserve(std::size_t(input->batchCount) + (blight ? blight->blightBatchCount : 0));
            mesh->terrainVertices.assign(input->vertices, input->vertices + input->vertexCount);
            mesh->indices.assign(input->indices, input->indices + input->indexCount);
            mesh->batches.assign(input->batches, input->batches + input->batchCount);
        }
        for (const auto& vertex : mesh->terrainVertices) {
            if (!Coordinate(vertex.x) || !Coordinate(vertex.y) || !Coordinate(vertex.z)
                || !std::isfinite(vertex.red) || !std::isfinite(vertex.green) || !std::isfinite(vertex.blue)
                || vertex.red < 0 || vertex.red > 1 || vertex.green < 0 || vertex.green > 1 || vertex.blue < 0 || vertex.blue > 1
                || !std::isfinite(vertex.u) || !std::isfinite(vertex.v) || vertex.u < 0 || vertex.u > 1 || vertex.v < 0 || vertex.v > 1)
                return kInvalid;
        }
        for (const auto index : mesh->indices) if (index >= mesh->terrainVertices.size()) return kInvalid;
        std::uint32_t nextIndex = 0;
        for (const auto& batch : mesh->batches) {
            if (batch.firstIndex != nextIndex || batch.indexCount == 0 || batch.indexCount % 3 != 0
                || batch.indexCount > input->indexCount - nextIndex
                || (batch.textureIndex != WAR3_RENDER_HEIGHT_COLOR_TEXTURE
                    && (batch.textureIndex & ~(WAR3_RENDER_TERRAIN_ALPHA_BLEND | WAR3_RENDER_TERRAIN_TRANSLUCENT)) >= descriptions.size()))
                return kInvalid;
            nextIndex += batch.indexCount;
        }
        if (nextIndex != input->indexCount) return kInvalid;
        std::uint64_t validationCapacityBytes = 0;
        if (blight && blight->blightIndexCount) {
            // 先从原不透明贴图quad验证资格，height-color、transition与water不能冒充base。
            std::vector<std::uint8_t> quadFlags(blight->baseQuadCount, 0);
            if (quadFlags.capacity() - quadFlags.size() > kMaxTerrainBytes - payloadBytes) return kInvalid;
            validationCapacityBytes = quadFlags.capacity();
            for (const auto& batch : mesh->batches) {
                if (batch.textureIndex == WAR3_RENDER_HEIGHT_COLOR_TEXTURE
                    || (batch.textureIndex & (WAR3_RENDER_TERRAIN_ALPHA_BLEND | WAR3_RENDER_TERRAIN_TRANSLUCENT))
                    || batch.indexCount % 6 != 0) continue;
                for (std::uint32_t offset = 0; offset < batch.indexCount; offset += 6) {
                    const auto at = batch.firstIndex + offset, first = mesh->indices[at];
                    if (first % 4 != 0 || first / 4 >= blight->baseQuadCount) continue;
                    const std::array<std::uint32_t, 6> face{first, first + 1, first + 2, first + 1, first + 3, first + 2};
                    if (std::equal(face.begin(), face.end(), mesh->indices.begin() + at)) quadFlags[first / 4] |= 1;
                }
            }
            mesh->blightBatches.assign(blight->blightBatches, blight->blightBatches + blight->blightBatchCount);
            const auto& top = blightChains.levels.front().front();
            std::uint32_t expectedIndex = 0, usedCells = 0, previousCell = 0;
            for (const auto& batch : mesh->blightBatches) {
                if (batch.firstIndex != expectedIndex || !batch.indexCount || batch.indexCount % 6 != 0
                    || batch.indexCount > blight->blightIndexCount - expectedIndex) return kInvalid;
                // 只接受原8×4图集的真实cell。1像素cell允许left==right或top==bottom。
                std::uint32_t cellIndex = 32;
                for (std::uint32_t cell = 0; cell < 32; ++cell) {
                    const auto x = (cell % 8) * (top.width / 8), y = (cell / 8) * (top.height / 4);
                    const float width = static_cast<float>(top.width), height = static_cast<float>(top.height);
                    if (batch.uvLeft == (static_cast<float>(x) + 0.5f) / width
                        && batch.uvRight == (static_cast<float>(x + top.width / 8) - 0.5f) / width
                        && batch.uvTop == (static_cast<float>(y) + 0.5f) / height
                        && batch.uvBottom == (static_cast<float>(y + top.height / 4) - 0.5f) / height) { cellIndex = cell; break; }
                }
                if (cellIndex == 32 || (usedCells & (1u << cellIndex)) || (usedCells && cellIndex <= previousCell)) return kInvalid;
                usedCells |= 1u << cellIndex;
                previousCell = cellIndex;
                std::uint32_t previousQuad = 0;
                for (std::uint32_t offset = 0; offset < batch.indexCount; offset += 6) {
                    const auto at = batch.firstIndex + offset, first = blight->blightIndices[at];
                    if (first % 4 != 0 || first / 4 >= quadFlags.size() || quadFlags[first / 4] != 1) return kInvalid;
                    if (offset && first / 4 <= previousQuad) return kInvalid;
                    previousQuad = first / 4;
                    const std::array<std::uint32_t, 6> face{first, first + 1, first + 2, first + 1, first + 3, first + 2};
                    if (!std::equal(face.begin(), face.end(), blight->blightIndices + at)) return kInvalid;
                    quadFlags[first / 4] |= 2;
                }
                expectedIndex += batch.indexCount;
            }
            if (expectedIndex != blight->blightIndexCount) return kInvalid;
            mesh->indices.insert(mesh->indices.end(), blight->blightIndices, blight->blightIndices + blight->blightIndexCount);
            mesh->blightFirstBatch = static_cast<std::uint32_t>(mesh->batches.size());
            for (const auto& batch : mesh->blightBatches)
                mesh->batches.push_back({input->indexCount + batch.firstIndex, batch.indexCount,
                    input->textureCount | WAR3_RENDER_TERRAIN_ALPHA_BLEND});
        }
        mesh->textures = CopyTextureChains(chains, blight && blight->blightIndexCount ? 1 : 0);
        if (blight && blight->blightIndexCount) {
            auto textures = CopyTextureChains(blightChains);
            mesh->textures.push_back(std::move(textures.front()));
            validationCapacityBytes += std::uint64_t(textures.capacity()) * sizeof(War3Map::Render::TextureRgba);
        }
        if (blight) {
            // 原wire载荷先预检；再累计核实际owned capacity与新增验证/描述符暂存。
            // flags和临时outer虽已可释放仍保守合计，不把这些分项各领同一份remaining。
            const auto ownedAndScratch = TerrainOwnedCapacityBytes(*mesh) + validationCapacityBytes
                + TextureChainsCapacityBytes(chains) + TextureChainsCapacityBytes(blightChains);
            if (ownedAndScratch > kMaxTerrainBytes) return kInvalid;
        }
        return UpdateScene(renderer, std::move(mesh));
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SubmitTerrainMips(War3RendererHandle renderer, const War3RenderTerrainMipSceneV2* input) noexcept {
    return SubmitTerrainMipsImpl(renderer, input, nullptr);
}
std::int32_t WAR3_RENDER_CALL SubmitTerrainBlightFrame(War3RendererHandle renderer,
    const War3RenderTerrainBlightFrameV2* input) noexcept {
    if (!input || input->structSize != sizeof(*input)) return kInvalid;
    return SubmitTerrainMipsImpl(renderer, &input->baseScene, input);
}
std::int32_t WAR3_RENDER_CALL GetTerrainBlightCapabilities(War3RendererHandle,
    War3RenderTerrainBlightCapabilitiesV2* output) noexcept {
    if (!output || output->structSize < sizeof(*output)) return kInvalid;
    const War3RenderTerrainBlightCapabilitiesV2 value{sizeof(value), WAR3_RENDER_TERRAIN_BLIGHT_SHARED_BASE_V1,
        WAR3_RENDER_TERRAIN_BLIGHT_MAX_BATCHES, 0};
    std::memcpy(output, &value, sizeof(value));
    return 0;
}
bool Unit(float value) { return std::isfinite(value) && value >= 0 && value <= 1; }
bool GridFace(const std::uint32_t* indices, std::uint32_t quad) noexcept {
    const auto first = quad * 4;
    const std::array<std::uint32_t, 6> expected{first, first + 1, first + 2, first + 1, first + 3, first + 2};
    return std::equal(expected.begin(), expected.end(), indices);
}
std::optional<std::uint32_t> GridUvCell(const TextureChains& chains, std::size_t texture,
    float left, float right, float top, float bottom) noexcept {
    if (texture >= chains.descriptions.size() || !Unit(left) || !Unit(right) || !Unit(top) || !Unit(bottom)
        || left > right || top > bottom) return {};
    const auto& description = chains.descriptions[texture];
    const auto& mip = chains.levels[texture].front();
    const auto column = static_cast<std::uint32_t>(left * description.atlasColumns);
    const auto row = static_cast<std::uint32_t>(top * description.atlasRows);
    const auto uv = War3Map::Render::ResolveTerrainAtlasCellUv(mip.width, mip.height,
        description.atlasColumns, description.atlasRows, column, row);
    if (!uv || uv->left != left || uv->right != right || uv->top != top || uv->bottom != bottom) return {};
    return row * description.atlasColumns + column;
}
std::int32_t WAR3_RENDER_CALL GetTerrainGridCapabilities(War3RendererHandle,
    War3RenderTerrainGridCapabilitiesV2* output) noexcept {
    if (!output || output->structSize < sizeof(*output)) return kInvalid;
    const War3RenderTerrainGridCapabilitiesV2 value{sizeof(value), WAR3_RENDER_TERRAIN_GRID_FETCH_V1,
        kMaxTerrainTextures, WAR3_RENDER_TERRAIN_GRID_MAX_BLIGHT_BATCHES, 1, 0};
    std::memcpy(output, &value, sizeof(value));
    return 0;
}
std::int32_t WAR3_RENDER_CALL SubmitTerrainGridFrame(War3RendererHandle renderer,
    const War3RenderTerrainGridFrameV2* borrowed) noexcept {
    if (!borrowed || borrowed->structSize != sizeof(*borrowed)) return kInvalid;
    const auto input = *borrowed; // 先冻结计数及指针；借入正文仍只在本次调用内消费。
    const auto& ground = input.groundScene;
    const bool unlit = input.gridFormat == WAR3_RENDER_TERRAIN_GRID_FETCH_UNLIT_V2;
    if ((input.gridFormat != WAR3_RENDER_TERRAIN_GRID_FETCH_V1 && !(unlit && kTerrainGridUnlit)) || ground.structSize != sizeof(ground)
        || ground.textureCount > kMaxTerrainTextures || ground.vertexCount > kMaxTerrainVertices
        || ground.indexCount > kMaxTerrainIndices || ground.batchCount > kMaxTerrainBatches
        || input.baseQuadCount > WAR3_RENDER_TERRAIN_GRID_MAX_SOURCE_TILES
        || input.waterQuadCount > WAR3_RENDER_TERRAIN_GRID_MAX_SOURCE_TILES
        || input.baseIndexCount != std::uint64_t(input.baseQuadCount) * 6
        || input.waterIndexCount != std::uint64_t(input.waterQuadCount) * 6
        || input.blightIndexCount > std::uint64_t(input.baseQuadCount) * 6
        || input.blightIndexCount % 6 || input.blightBatchCount > WAR3_RENDER_TERRAIN_GRID_MAX_BLIGHT_BATCHES
        || input.baseBatchCount > kMaxTerrainBatches) return kInvalid;
    const auto pair = [](std::uint32_t count, const auto* pointer) { return (count == 0) == (pointer == nullptr); };
    if (!pair(ground.vertexCount, ground.vertices) || !pair(ground.indexCount, ground.indices)
        || !pair(ground.batchCount, ground.batches) || !pair(ground.textureCount, ground.textures)
        || !pair(input.gridVertexCount, input.groundGrid) || !pair(input.baseQuadCount, input.baseQuads)
        || !pair(input.baseIndexCount, input.baseIndices) || !pair(input.baseBatchCount, input.baseBatches)
        || !pair(input.blightIndexCount, input.blightIndices) || !pair(input.blightBatchCount, input.blightBatches)
        || !pair(input.blightIndexCount, input.blightTexture) || !pair(input.waterQuadCount, input.waterGrid)
        || !pair(input.waterQuadCount, input.waterQuads) || !pair(input.waterIndexCount, input.waterIndices)
        || !pair(input.waterQuadCount, input.waterTexture)) return kInvalid;
    const auto vertices = std::uint64_t(input.width) * input.height;
    const bool empty = input.gridVertexCount == 0;
    if (empty) {
        if (input.width || input.height || input.baseQuadCount || input.blightIndexCount || input.waterQuadCount
            || ground.vertexCount || ground.indexCount || ground.batchCount || ground.textureCount || input.baseBatchCount
            || input.blightBatchCount) return kInvalid;
        try {
            auto mesh = std::make_shared<Mesh>(); mesh->terrain = true; mesh->terrainGrid = true; mesh->unlitGrid = unlit;
            mesh->revision = ground.documentRevision;
            return UpdateScene(renderer, std::move(mesh));
        } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
    }
    if (input.width < 2 || input.height < 2 || input.width > WAR3_RENDER_TERRAIN_GRID_MAX_DIMENSION
        || input.height > WAR3_RENDER_TERRAIN_GRID_MAX_DIMENSION || vertices != input.gridVertexCount) return kInvalid;
    const auto tiles = std::uint64_t(input.width - 1) * (input.height - 1);
    const auto records = vertices * (input.waterQuadCount ? 2 : 1) + ground.vertexCount;
    const auto indices = std::uint64_t(ground.indexCount) + input.baseIndexCount + input.blightIndexCount + input.waterIndexCount;
    const auto batches = std::uint64_t(ground.batchCount) + input.baseBatchCount + input.blightBatchCount + (input.waterQuadCount ? 1 : 0);
    if (tiles > WAR3_RENDER_TERRAIN_GRID_MAX_SOURCE_TILES || input.baseQuadCount > tiles || input.waterQuadCount > tiles
        || records > kMaxTerrainVertices || indices > kMaxTerrainIndices || batches > kMaxTerrainBatches
        || std::uint64_t(ground.vertexCount) * 6 != std::uint64_t(ground.indexCount) * 4
        || ground.vertexCount % 4 || (ground.indexCount == 0) != (ground.batchCount == 0)
        || (input.baseQuadCount == 0) != (input.baseBatchCount == 0)
        || (input.blightIndexCount == 0) != (input.blightBatchCount == 0)) return kInvalid;
    try {
        const auto extraTextures = (input.blightIndexCount ? 1u : 0u) + (input.waterQuadCount ? 1u : 0u);
        const auto textureCount = std::uint64_t(ground.textureCount) + extraTextures;
        const auto geometryBytes = vertices * sizeof(War3RenderTerrainGridGroundVertexV2)
            + (input.waterQuadCount ? vertices * sizeof(War3RenderTerrainGridWaterVertexV2) : 0)
            + std::uint64_t(ground.vertexCount) * sizeof(War3RenderTerrainVertexV2)
            + std::uint64_t(input.baseQuadCount) * sizeof(War3RenderTerrainGridBaseQuadV2)
            + std::uint64_t(input.waterQuadCount) * sizeof(War3RenderTerrainGridWaterQuadV2)
            + indices * sizeof(std::uint32_t) + (std::uint64_t(ground.batchCount) + input.baseBatchCount) * sizeof(War3RenderTerrainBatchV2)
            + std::uint64_t(input.blightBatchCount) * sizeof(War3RenderTerrainBlightBatchV2);
        const auto fixedAndScratch = sizeof(Mesh) + std::uint64_t(input.baseQuadCount) + ground.vertexCount / 4;
        const auto uploadMetadata = TerrainGridUploadMetadataBytes(ground.batchCount, input.baseBatchCount,
            input.blightBatchCount, textureCount, textureCount);
        // mip数量尚未可信，先按硬上限收验证描述符，再读取描述符；此处不分配像素或几何。
        const auto descriptorUpper = textureCount * (sizeof(War3RenderTextureMipChainV2)
            + sizeof(std::vector<War3RenderMipRgbaV2>) + kMaxMipLevels * sizeof(War3RenderMipRgbaV2));
        if (geometryBytes + fixedAndScratch + uploadMetadata + descriptorUpper > kMaxTerrainBytes) return kInvalid;
        TextureChains groundTextures, blightTexture, waterTexture;
        const TextureBudget textureBudget{kMaxTextureBytes, kMaxMipChainBytes, kMaxTextureTotal};
        if (!ValidateTextureChains(ground.textures, ground.textureCount, textureBudget, groundTextures)
            || !ValidateTextureChains(input.blightTexture, input.blightIndexCount ? 1 : 0, textureBudget, blightTexture)
            || !ValidateTextureChains(input.waterTexture, input.waterQuadCount ? 1 : 0, textureBudget, waterTexture)) return kInvalid;
        for (const auto& texture : groundTextures.descriptions)
            if (texture.atlasRows != 4 || (texture.atlasColumns != 4 && texture.atlasColumns != 8)) return kInvalid;
        if (input.blightIndexCount && (blightTexture.descriptions.front().atlasColumns != 8
            || blightTexture.descriptions.front().atlasRows != 4)) return kInvalid;
        if (input.waterQuadCount) {
            const auto& texture = waterTexture.descriptions.front(); const auto& mip = waterTexture.levels.front().front();
            if (texture.atlasColumns != 4 || texture.atlasRows != 4 || texture.mipCount != 1
                || texture.maxSampleMip || mip.width != 128 || mip.height != 128) return kInvalid;
        }
        const auto rgba = groundTextures.pixelBytes + blightTexture.pixelBytes + waterTexture.pixelBytes;
        if (rgba > kMaxTextureTotal) return kInvalid;
        const auto descriptors = TextureChainsCapacityBytes(groundTextures) + TextureChainsCapacityBytes(blightTexture)
            + TextureChainsCapacityBytes(waterTexture);
        std::uint64_t ownedTextureMetadata = (textureCount + extraTextures) * sizeof(War3Map::Render::TextureRgba);
        for (const auto* chains : {&groundTextures, &blightTexture, &waterTexture})
            for (const auto& levels : chains->levels)
                ownedTextureMetadata += std::uint64_t(levels.size()) * sizeof(War3Map::Render::TextureMipRgba);
        // 几何、全部像素和owned mip描述符的分配前门；最终actual门沿同一账目。
        if (geometryBytes + fixedAndScratch + uploadMetadata + rgba + descriptors + ownedTextureMetadata > kMaxTerrainBytes)
            return kInvalid;
        auto mesh = std::make_shared<Mesh>(); mesh->terrain = true; mesh->terrainGrid = true; mesh->unlitGrid = unlit;
        mesh->revision = ground.documentRevision; mesh->gridWidth = input.width; mesh->gridHeight = input.height;
        mesh->gridGroundTextureCount = ground.textureCount;
        const auto copy = [](auto& output, const auto* source, std::uint32_t count) {
            if (count) output.assign(source, source + count);
        };
        copy(mesh->groundGrid, input.groundGrid, input.gridVertexCount);
        copy(mesh->waterGrid, input.waterGrid, input.waterQuadCount ? input.gridVertexCount : 0);
        copy(mesh->baseQuads, input.baseQuads, input.baseQuadCount);
        copy(mesh->baseIndices, input.baseIndices, input.baseIndexCount);
        copy(mesh->baseBatches, input.baseBatches, input.baseBatchCount);
        copy(mesh->blightIndices, input.blightIndices, input.blightIndexCount);
        copy(mesh->blightBatches, input.blightBatches, input.blightBatchCount);
        copy(mesh->gridWaterQuads, input.waterQuads, input.waterQuadCount);
        copy(mesh->gridWaterIndices, input.waterIndices, input.waterIndexCount);
        copy(mesh->terrainVertices, ground.vertices, ground.vertexCount);
        copy(mesh->indices, ground.indices, ground.indexCount); copy(mesh->batches, ground.batches, ground.batchCount);
        const auto x0 = mesh->groundGrid.front().x, y0 = mesh->groundGrid.front().y;
        for (std::uint32_t index = 0; index < input.gridVertexCount; ++index) {
            const auto& vertex = mesh->groundGrid[index];
            if (!Coordinate(vertex.x) || !Coordinate(vertex.y) || !Coordinate(vertex.groundZ)
                || vertex.x != x0 + static_cast<float>(index % input.width) * 128.0f
                || vertex.y != y0 + static_cast<float>(index / input.width) * 128.0f
                || !Unit(vertex.textureR) || !Unit(vertex.textureG) || !Unit(vertex.textureB)
                || !Unit(vertex.fallbackR) || !Unit(vertex.fallbackG) || !Unit(vertex.fallbackB)) return kInvalid;
        }
        for (const auto& vertex : mesh->waterGrid)
            if (!Coordinate(vertex.waterZ) || !Unit(vertex.red) || !Unit(vertex.green) || !Unit(vertex.blue)) return kInvalid;
        for (const auto& vertex : mesh->terrainVertices)
            if (!Coordinate(vertex.x) || !Coordinate(vertex.y) || !Coordinate(vertex.z)
                || !Unit(vertex.red) || !Unit(vertex.green) || !Unit(vertex.blue) || !Unit(vertex.u) || !Unit(vertex.v)) return kInvalid;
        std::vector<std::uint8_t> transitionFlags(ground.vertexCount / 4, 0);
        for (std::uint32_t at = 0; at < ground.indexCount; at += 6) {
            const auto first = mesh->indices[at], q = first / 4;
            if (first % 4 || q >= transitionFlags.size() || transitionFlags[q]
                || !GridFace(mesh->indices.data() + at, q)) return kInvalid;
            transitionFlags[q] = 1;
        }
        std::uint32_t next = 0;
        for (const auto& batch : mesh->batches) {
            const auto texture = batch.textureIndex & ~WAR3_RENDER_TERRAIN_ALPHA_BLEND;
            if (batch.firstIndex != next || !batch.indexCount || batch.indexCount % 6
                || batch.indexCount > ground.indexCount - next || !(batch.textureIndex & WAR3_RENDER_TERRAIN_ALPHA_BLEND)
                || texture >= ground.textureCount) return kInvalid;
            next += batch.indexCount;
        }
        if (next != ground.indexCount) return kInvalid;
        for (std::uint32_t q = 0; q < input.baseQuadCount; ++q)
            if (mesh->baseQuads[q].sourceTile >= tiles || (q && mesh->baseQuads[q].sourceTile <= mesh->baseQuads[q - 1].sourceTile)) return kInvalid;
        std::vector<std::uint8_t> baseFlags(input.baseQuadCount, 0);
        next = 0;
        for (const auto& batch : mesh->baseBatches) {
            if (batch.firstIndex != next || !batch.indexCount || batch.indexCount % 6
                || batch.indexCount > input.baseIndexCount - next
                || (batch.textureIndex != WAR3_RENDER_HEIGHT_COLOR_TEXTURE && batch.textureIndex >= ground.textureCount)) return kInvalid;
            std::uint32_t previousQuad = 0;
            for (std::uint32_t at = batch.firstIndex; at < batch.firstIndex + batch.indexCount; at += 6) {
                const auto first = mesh->baseIndices[at], q = first / 4;
                if (first % 4 || q >= input.baseQuadCount || baseFlags[q] || !GridFace(mesh->baseIndices.data() + at, q)
                    || (at != batch.firstIndex && q <= previousQuad)) return kInvalid;
                previousQuad = q; const auto& quad = mesh->baseQuads[q];
                if (batch.textureIndex == WAR3_RENDER_HEIGHT_COLOR_TEXTURE) {
                    if (quad.uvLeft || quad.uvRight || quad.uvTop || quad.uvBottom) return kInvalid;
                    baseFlags[q] = 1;
                } else {
                    if (!GridUvCell(groundTextures, batch.textureIndex, quad.uvLeft, quad.uvRight, quad.uvTop, quad.uvBottom)) return kInvalid;
                    baseFlags[q] = 3;
                }
            }
            next += batch.indexCount;
        }
        if (next != input.baseIndexCount || std::any_of(baseFlags.begin(), baseFlags.end(), [](auto value) { return value == 0; })) return kInvalid;
        next = 0; std::uint32_t usedCells = 0, previousCell = 0;
        for (const auto& batch : mesh->blightBatches) {
            if (batch.firstIndex != next || !batch.indexCount || batch.indexCount % 6 || batch.indexCount > input.blightIndexCount - next) return kInvalid;
            const auto cell = GridUvCell(blightTexture, 0, batch.uvLeft, batch.uvRight, batch.uvTop, batch.uvBottom);
            if (!cell || *cell >= 32 || (usedCells & (1u << *cell)) || (usedCells && *cell <= previousCell)) return kInvalid;
            usedCells |= 1u << *cell; previousCell = *cell; std::uint32_t previousQuad = 0;
            for (std::uint32_t at = batch.firstIndex; at < batch.firstIndex + batch.indexCount; at += 6) {
                const auto first = mesh->blightIndices[at], q = first / 4;
                if (first % 4 || q >= input.baseQuadCount || baseFlags[q] != 3 || !GridFace(mesh->blightIndices.data() + at, q)
                    || (at != batch.firstIndex && q <= previousQuad)) return kInvalid;
                baseFlags[q] |= 4; previousQuad = q;
            }
            next += batch.indexCount;
        }
        if (next != input.blightIndexCount) return kInvalid;
        for (std::uint32_t q = 0; q < input.waterQuadCount; ++q) {
            const auto& quad = mesh->gridWaterQuads[q];
            if (quad.sourceTile >= tiles || quad.alphaLevel > 15 || (q && quad.sourceTile <= mesh->gridWaterQuads[q - 1].sourceTile)
                || !GridFace(mesh->gridWaterIndices.data() + q * 6, q)) return kInvalid;
        }
        if (TerrainOwnedCapacityBytes(*mesh) + sizeof(Mesh) + descriptors + baseFlags.capacity() + transitionFlags.capacity()
            + rgba + ownedTextureMetadata + uploadMetadata > kMaxTerrainBytes) return kInvalid;
        mesh->textures = CopyTextureChains(groundTextures, extraTextures);
        std::uint64_t temporaryTextureBytes = 0;
        for (const auto* chains : {&blightTexture, &waterTexture}) if (!chains->descriptions.empty()) {
            auto copied = CopyTextureChains(*chains); temporaryTextureBytes += std::uint64_t(copied.capacity()) * sizeof(War3Map::Render::TextureRgba);
            mesh->textures.push_back(std::move(copied.front()));
        }
        if (TerrainOwnedCapacityBytes(*mesh) + sizeof(Mesh) + descriptors + baseFlags.capacity() + transitionFlags.capacity()
            + temporaryTextureBytes + TerrainGridUploadMetadataBytes(*mesh) > kMaxTerrainBytes) return kInvalid;
        return UpdateScene(renderer, std::move(mesh));
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::uint64_t PosePayloadBytes(const SkinPose& pose) noexcept {
    return std::uint64_t(pose.instances.size()) * sizeof(War3RenderSkinnedModelInstanceV2)
        + std::uint64_t(pose.groups.size()) * sizeof(War3RenderGroupMatrixV2)
        + std::uint64_t(pose.alphas.size()) * sizeof(float) + std::uint64_t(pose.colors.size()) * sizeof(War3RenderMeshColorV2)
        + std::uint64_t(pose.layerAlphas.size()) * sizeof(float) + std::uint64_t(pose.layerSlices.size()) * sizeof(War3RenderMaterialLayerSliceV2)
        + std::uint64_t(pose.materialStates.size()) * sizeof(War3RenderMaterialStateV2)
        + std::uint64_t(pose.materialStateSlices.size()) * sizeof(War3RenderMaterialLayerSliceV2);
}
bool ValidateUnmaskedMaterialWork(const ModelScene& models, const SkinPose* pose, const ParticleFrameData* particles) {
    if (!models.dynamicMaterialStates) return true;
    if (!pose) return false;
    const auto maskBytes = std::uint64_t(models.instances.size()) + (particles ? particles->draws.size() : 0);
    const auto bytes = PosePayloadBytes(*pose)
        + (particles ? particles->PayloadBytes() : 0) + maskBytes;
    const auto limit = particles ? War3Map::Render::kMaxPoseAndParticlePayloadBytes : 64ull * 1024 * 1024;
    if (bytes > limit) {
        char message[192]{};
        std::snprintf(message, sizeof(message), "[Render.MaterialState] MATERIAL_STATE_UNMASKED_BUDGET required=%llu limit=%llu\n",
            static_cast<unsigned long long>(bytes), static_cast<unsigned long long>(limit));
        (void)std::fputs(message, stderr); OutputDebugStringA(message); return false;
    }
    const std::vector<std::uint8_t> instances(models.instances.size(), 1);
    const std::vector<std::uint8_t> draws(particles ? particles->draws.size() : 0, 1);
    const War3RenderEditorPresentationTargetV2 target{sizeof(target),
        particles ? WAR3_EDITOR_PRESENTATION_PARTICLES : WAR3_EDITOR_PRESENTATION_SKINNED,
        static_cast<std::uint32_t>(instances.size()), static_cast<std::uint32_t>(draws.size()),
        1, pose->sceneVersion, pose->contentVersion};
    const War3RenderEditorVisibilityUpdateV2 mask{sizeof(mask), target.instanceCount, target.particleDrawCount,
        0, target, 1, instances.data(), draws.data(), nullptr, nullptr, nullptr};
    EditorVisibility checked; // 仅预算预检；不安装掩码或改变原呈现身份。
    return War3Map::Render::CopyEditorVisibility(models, particles, target, mask, checked, pose);
}
std::int32_t PublishModels(Renderer& renderer, std::shared_ptr<const ModelScene> models,
    std::shared_ptr<const SkinPose> pose, std::shared_ptr<const ParticleSceneData> particles,
    std::shared_ptr<const ParticleFrameData> frame, const War3RenderEditorVisibilityUpdateV2* input,
    InstanceRawcodes rawcodes = {}) {
    const auto emptyLayers = std::make_shared<ModelSceneLayers>();
    FrameState frozen;
    {
        std::lock_guard lock(renderer.mutex);
        frozen = renderer.state;
    }
    if (frozen.modelEpoch == std::numeric_limits<std::uint64_t>::max()) return kInvalid;
    std::shared_ptr<const EditorVisibility> visibility;
    if (input) {
        if (input->structSize != sizeof(*input) || input->reserved || input->expected.structSize < sizeof(input->expected)
            || input->modelPose || input->particleFrame || input->staticInstances || !input->presentationRevision
            || input->presentationRevision <= frozen.lastPresentationRevision
            || !SamePresentationTarget(input->expected, PresentationTarget(frozen))) return kInvalid;
        const War3RenderEditorPresentationTargetV2 target{sizeof(target),
            particles ? WAR3_EDITOR_PRESENTATION_PARTICLES : pose ? WAR3_EDITOR_PRESENTATION_SKINNED : WAR3_EDITOR_PRESENTATION_STATIC,
            static_cast<std::uint32_t>(models->instances.size()), frame ? static_cast<std::uint32_t>(frame->draws.size()) : 0,
            frozen.modelEpoch + 1, pose ? pose->sceneVersion : 0, pose ? pose->contentVersion : 0};
        auto candidate = std::make_shared<EditorVisibility>();
        if (!War3Map::Render::CopyEditorVisibility(*models, frame.get(), target, *input, *candidate, pose.get())) return kInvalid;
        visibility = std::move(candidate);
    } else if (!ValidateUnmaskedMaterialWork(*models, pose.get(), frame.get())) {
        return kInvalid;
    }
    {
        std::lock_guard lock(renderer.mutex);
        if (renderer.state.modelEpoch == std::numeric_limits<std::uint64_t>::max()
            || (pose && pose->sceneVersion <= renderer.state.lastSkinSceneVersion)) return kInvalid;
        if (input && (!SamePresentationTarget(input->expected, PresentationTarget(renderer.state))
            || input->presentationRevision <= renderer.state.lastPresentationRevision)) return kInvalid;
        renderer.state.models = std::move(models); renderer.state.skinPose = std::move(pose);
        renderer.state.poseChanges.reset(); renderer.poseChanges.reset(); // 变化记录只描述编辑器带清单的姿势链
        renderer.state.skinLayout.reset();
        renderer.state.assetIdentity = renderer.state.skinPose ? renderer.state.skinPose->sceneVersion : 0;
        renderer.state.particles = std::move(particles); renderer.state.particleFrame = std::move(frame);
        renderer.state.instances.reset(); renderer.state.visibility = std::move(visibility);
        renderer.state.instanceRawcodes = std::move(rawcodes);
        if (renderer.state.skinPose) renderer.state.lastSkinSceneVersion = renderer.state.skinPose->sceneVersion;
        ++renderer.state.modelEpoch;
        // 附加层只对建立时的主槽有效。正式替换主模型后不能复活旧来源的预览。
        renderer.state.modelLayers = emptyLayers;
        ++renderer.state.layersRevision;
        if (input) renderer.state.lastPresentationRevision = input->presentationRevision;
        ++renderer.state.request;
    }
    renderer.changed.notify_all();
    return 0;
}
std::int32_t SubmitModelsImpl(War3RendererHandle renderer, const War3RenderModelSceneV2* input,
    const War3RenderEditorVisibilityUpdateV2* visibility, InstanceRawcodes rawcodes = {}) noexcept {
    if (!renderer || !input) return kInvalid;
    try {
        War3Map::Render::StaticSamplerSceneView samplerView;
        if (!War3Map::Render::ValidateStaticSamplerScene(*input, 0, 0, samplerView)) return kInvalid;
        TextureChains chains;
        if (!ValidateTextureChains(input->textures, input->textureCount,
            TextureBudget{kMaxTextureBytes, kMaxMipChainBytes, kMaxModelTextureTotal}, chains)) return kInvalid;
        for (const auto& description : chains.descriptions)
            if (description.atlasColumns != 1 || description.atlasRows != 1) return kInvalid;
        auto scene = std::make_shared<ModelScene>();
        std::uint64_t payloadBytes = 0;
        if (!War3Map::Render::CopyStaticModelInput(*input, chains.descriptorBytes, chains.pixelBytes, *scene, payloadBytes)) return kInvalid;
        scene->textures = CopyTextureChains(chains);
        return PublishModels(*static_cast<Renderer*>(renderer), std::move(scene), {}, {}, {}, visibility, std::move(rawcodes));
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SubmitModels(War3RendererHandle renderer, const War3RenderModelSceneV2* input) noexcept {
    return SubmitModelsImpl(renderer, input, nullptr);
}
std::int32_t SubmitSkinnedModelsImpl(War3RendererHandle handle, const War3RenderSkinnedModelSceneV2* input,
    const War3RenderEditorVisibilityUpdateV2* visibility, InstanceRawcodes rawcodes = {}) noexcept {
    if (!handle || !input) return kInvalid;
    try {
        auto scene = std::make_shared<ModelScene>();
        if (!CopySkinnedScene(*input, *scene)) return kInvalid;
        const auto pose = scene->initialSkin;
        return PublishModels(*static_cast<Renderer*>(handle), std::move(scene), pose, {}, {}, visibility, std::move(rawcodes));
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SubmitSkinnedModels(War3RendererHandle handle, const War3RenderSkinnedModelSceneV2* input) noexcept {
    return SubmitSkinnedModelsImpl(handle, input, nullptr);
}
std::int32_t WAR3_RENDER_CALL UpdateSkinMatrices(War3RendererHandle handle, const War3RenderSkinUpdateV2* input) noexcept {
    if (!handle || !input) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        FrameState frozen;
        { std::lock_guard lock(renderer.mutex); frozen = renderer.state; }
        if (!frozen.skinPose) return kInvalid;
        auto pose = std::make_shared<SkinPose>();
        if (!War3Map::Render::CopySkinUpdate(*input, SkinLayout(frozen), *pose)) return kInvalid;
        if (!ValidateUnmaskedMaterialWork(SkinLayout(frozen), pose.get(), nullptr)) return kInvalid;
        {
            std::lock_guard lock(renderer.mutex);
            if (renderer.state.models != frozen.models || renderer.state.skinLayout != frozen.skinLayout
                || renderer.state.skinPose != frozen.skinPose || !renderer.state.skinPose
                || pose->contentVersion <= renderer.state.skinPose->contentVersion) return kInvalid;
            renderer.state.skinPose = std::move(pose);
            renderer.state.poseChanges.reset(); renderer.poseChanges.reset();
            renderer.state.visibility.reset();
            renderer.state.particles.reset(); renderer.state.particleFrame.reset(); ++renderer.state.request;
        }
        renderer.changed.notify_all();
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL GetSkinStatus(War3RendererHandle handle, War3RenderSkinStatusV2* output) noexcept {
    if (!handle || !output || output->structSize < sizeof(*output)) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle); std::lock_guard lock(renderer.mutex);
        auto result = renderer.skinStatus;
        if (renderer.status.result < 0) result.result = renderer.status.result;
        else if (renderer.completedModelRequest != renderer.state.models || renderer.completedPoseRequest != renderer.state.skinPose
            || renderer.completedParticleScene != renderer.state.particles || renderer.completedParticleFrame != renderer.state.particleFrame)
            result.result = kTimeout;
        else result.result = renderer.skinUploadResult;
        const auto capacity = output->structSize;
        *output = result;
        if (capacity >= sizeof(War3RenderSkinColorCapabilitiesV2)) {
            auto& extended = *reinterpret_cast<War3RenderSkinColorCapabilitiesV2*>(output);
            extended.colorFormat = WAR3_RENDER_STATIC_MESH_RGB_V1;
            extended.reserved = 0;
        }
        if (capacity >= sizeof(War3RenderSkinDynamicColorCapabilitiesV2)) {
            auto& extended = *reinterpret_cast<War3RenderSkinDynamicColorCapabilitiesV2*>(output);
            extended.dynamicColorFormat = WAR3_RENDER_DYNAMIC_MESH_RGB_V1;
            extended.reserved = 0;
        }
        if (capacity >= sizeof(War3RenderSkinSharedRangeCapabilitiesV2)) {
            auto& extended = *reinterpret_cast<War3RenderSkinSharedRangeCapabilitiesV2*>(output);
            extended.sharedRangeMatrixFormat = WAR3_RENDER_GROUP_LOCAL_COLUMN_3X4_SHARED_RANGES;
            extended.reserved = 0;
        }
        if (capacity >= sizeof(War3RenderSkinMaterialCapabilitiesV2)) {
            auto& extended = *reinterpret_cast<War3RenderSkinMaterialCapabilitiesV2*>(output);
            extended.layerAlphaFormat = WAR3_RENDER_DYNAMIC_LAYER_ALPHA_V1;
            extended.reserved = 0;
        }
        if (capacity >= sizeof(War3RenderSkinMaterialStateCapabilitiesV2)) {
            auto& extended = *reinterpret_cast<War3RenderSkinMaterialStateCapabilitiesV2*>(output);
            extended.materialStateFormat = WAR3_RENDER_DYNAMIC_MATERIAL_STATE_V1; extended.reserved = 0;
        }
        if (capacity >= sizeof(War3RenderParticleMaterialCapabilitiesV2)) {
            auto& extended = *reinterpret_cast<War3RenderParticleMaterialCapabilitiesV2*>(output);
            extended.particleMaterialFlagsFormat = WAR3_RENDER_PARTICLE_MATERIAL_FLAGS_V1;
            extended.particleMaterialFlagsMask = WAR3_PARTICLE_UNFOGGED;
        }
        if (capacity >= sizeof(War3RenderSkinSurfaceCapabilitiesV2)) {
            auto& extended = *reinterpret_cast<War3RenderSkinSurfaceCapabilitiesV2*>(output);
            extended.surfaceFormat = WAR3_RENDER_MODEL_SURFACE_V1; extended.reserved = 0;
        }
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t SubmitParticleModelsImpl(War3RendererHandle handle, const War3RenderParticleSceneV2* input,
    const War3RenderEditorVisibilityUpdateV2* visibility) noexcept {
    if (!handle || !input) return kInvalid;
    try {
        ModelSceneLayerData copied;
        if (!CopyParticleScene(*input, copied)) return kInvalid;
        return PublishModels(*static_cast<Renderer*>(handle), std::move(copied.models), std::move(copied.pose),
            std::move(copied.particles), std::move(copied.particleFrame), visibility);
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SubmitParticleModels(War3RendererHandle handle, const War3RenderParticleSceneV2* input) noexcept {
    return SubmitParticleModelsImpl(handle, input, nullptr);
}
// 附加层和主槽共用所有模型/矩阵/粒子校验；只改变发布目标，不改变资产语义。
std::int32_t WAR3_RENDER_CALL SubmitModelSceneLayer(War3RendererHandle handle,
    const War3RenderModelSceneLayerV2* input) noexcept {
    if (!handle || !input || (input->structSize != WAR3_RENDER_MODEL_SCENE_LAYER_PREFIX_SIZE && input->structSize != sizeof(*input))
        || input->reserved || !input->layerId
        || !input->parentModelEpoch || !input->revision || input->revision <= input->expectedRevision
        || (static_cast<unsigned>(input->models != nullptr) + static_cast<unsigned>(input->particles != nullptr)) != 1) return kInvalid;
    const auto role = input->structSize == WAR3_RENDER_MODEL_SCENE_LAYER_PREFIX_SIZE
        ? WAR3_RENDER_MODEL_LAYER_MODEL : input->role;
    if (input->structSize != WAR3_RENDER_MODEL_SCENE_LAYER_PREFIX_SIZE && input->roleReserved) return kInvalid;
    if (role != WAR3_RENDER_MODEL_LAYER_MODEL && role != WAR3_RENDER_MODEL_LAYER_GROUND_DECAL_PREVIEW
        && role != WAR3_RENDER_MODEL_LAYER_SKY) return kInvalid;
    if (role != WAR3_RENDER_MODEL_LAYER_MODEL && input->particles) return kInvalid;
    try {
        auto layer = std::make_shared<ModelSceneLayerData>();
        layer->id = input->layerId; layer->revision = input->revision; layer->parentModelEpoch = input->parentModelEpoch;
        layer->role = role;
        if (input->particles) { if (!CopyParticleScene(*input->particles, *layer)) return kInvalid; }
        else {
            auto models = std::make_shared<ModelScene>();
            if (!CopySkinnedScene(*input->models, *models)) return kInvalid;
            layer->pose = models->initialSkin; layer->models = std::move(models);
        }
        // 角色由调用方明确声明，但不能用它将不透明/写深度材质偷偷变成贴画。
        if (role == WAR3_RENDER_MODEL_LAYER_GROUND_DECAL_PREVIEW
            && std::any_of(layer->models->layers.begin(), layer->models->layers.end(),
                [](const auto& value) { return value.filterMode < 2 || !(value.flags & 4u); })) return kInvalid;
        if (!ValidateUnmaskedMaterialWork(*layer->models, layer->pose.get(), layer->particleFrame.get())) return kInvalid;
        auto& renderer = *static_cast<Renderer*>(handle);
        {
            std::lock_guard lock(renderer.mutex);
            if (renderer.state.modelEpoch != input->parentModelEpoch) return kInvalid;
            auto layers = std::make_shared<ModelSceneLayers>(*renderer.state.modelLayers);
            const auto found = std::find_if(layers->begin(), layers->end(), [&](const auto& value) { return value->id == layer->id; });
            if (found == layers->end()) {
                if (input->expectedRevision || layers->size() >= WAR3_RENDER_MAX_MODEL_SCENE_LAYERS) return kInvalid;
                layers->push_back(std::move(layer));
            } else {
                if ((*found)->revision != input->expectedRevision || (*found)->role != role) return kInvalid;
                *found = std::move(layer);
            }
            renderer.state.modelLayers = std::move(layers);
            ++renderer.state.layersRevision; ++renderer.state.sceneEpoch; ++renderer.state.request;
        }
        renderer.changed.notify_all(); return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL UpdateModelSceneLayer(War3RendererHandle handle,
    const War3RenderModelLayerUpdateV2* input) noexcept {
    if (!handle || !input || input->structSize != sizeof(*input) || input->reserved || !input->layerId
        || !input->expectedRevision || input->revision <= input->expectedRevision
        || (static_cast<unsigned>(input->pose != nullptr) + static_cast<unsigned>(input->particles != nullptr)) != 1) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        std::shared_ptr<const ModelSceneLayerData> previous;
        {
            std::lock_guard lock(renderer.mutex);
            if (renderer.state.modelEpoch != input->parentModelEpoch) return kInvalid;
            for (const auto& value : *renderer.state.modelLayers) if (value->id == input->layerId) previous = value;
        }
        if (!previous || previous->revision != input->expectedRevision || (!!previous->particles != !!input->particles)) return kInvalid;
        auto layer = std::make_shared<ModelSceneLayerData>(*previous);
        auto pose = std::make_shared<SkinPose>();
        if (input->particles) {
            auto frame = std::make_shared<ParticleFrameData>();
            if (!War3Map::Render::CopyParticleInput(*input->particles, previous->particles->TextureCount(), *frame)) return kInvalid;
            layer->particleFrame = frame;
        }
        if (!War3Map::Render::CopySkinUpdate(input->particles ? *input->particles->modelPose : *input->pose, *previous->models, *pose)
            || pose->contentVersion <= previous->pose->contentVersion) return kInvalid;
        if (!ValidateUnmaskedMaterialWork(*previous->models, pose.get(), layer->particleFrame.get())) return kInvalid;
        layer->pose = std::move(pose); layer->revision = input->revision;
        {
            std::lock_guard lock(renderer.mutex);
            if (renderer.state.modelEpoch != input->parentModelEpoch) return kInvalid;
            auto layers = std::make_shared<ModelSceneLayers>(*renderer.state.modelLayers);
            const auto found = std::find(layers->begin(), layers->end(), previous);
            if (found == layers->end()) return kInvalid;
            *found = std::move(layer); renderer.state.modelLayers = std::move(layers);
            ++renderer.state.layersRevision; ++renderer.state.sceneEpoch; ++renderer.state.request;
        }
        renderer.changed.notify_all(); return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL RemoveModelSceneLayer(War3RendererHandle handle, std::uint64_t id,
    std::uint64_t parentEpoch, std::uint64_t expectedRevision) noexcept {
    if (!handle || !id || !parentEpoch || !expectedRevision) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        {
            std::lock_guard lock(renderer.mutex);
            if (renderer.state.modelEpoch != parentEpoch) return kInvalid;
            auto layers = std::make_shared<ModelSceneLayers>(*renderer.state.modelLayers);
            const auto found = std::find_if(layers->begin(), layers->end(), [=](const auto& value) { return value->id == id; });
            if (found == layers->end() || (*found)->revision != expectedRevision) return kInvalid;
            layers->erase(found); renderer.state.modelLayers = std::move(layers);
            ++renderer.state.layersRevision; ++renderer.state.sceneEpoch; ++renderer.state.request;
        }
        renderer.changed.notify_all(); return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL GetModelLayersTarget(War3RendererHandle handle, War3RenderModelLayersTargetV2* output) noexcept {
    if (!handle || !output || output->structSize < sizeof(*output)) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle); std::lock_guard lock(renderer.mutex);
        *output = {sizeof(*output), static_cast<std::uint32_t>(renderer.state.modelLayers->size()),
            renderer.state.modelEpoch, renderer.state.layersRevision}; return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t WAR3_RENDER_CALL GetModelLayerCapabilities(War3RendererHandle handle, std::uint32_t* output) noexcept {
    if (!handle || !output) return kInvalid;
    // D3D11 没有模型投影，也报“不投影”能力并接受这一位，两个后端收到的场景完全相同。
    *output = WAR3_RENDER_MODEL_LAYER_CAP_GROUND_DECAL_PREVIEW | WAR3_RENDER_MODEL_LAYER_CAP_SKY
        | WAR3_RENDER_MODEL_LAYER_CAP_NO_SHADOW_CAST;
    return 0;
}
std::int32_t WAR3_RENDER_CALL GetStaticModelSamplerCapabilities(War3RendererHandle handle,
    War3RenderStaticSamplerCapabilitiesV2* output) noexcept {
    if (!handle || !output || output->structSize < sizeof(*output)) return kInvalid;
    *output = {sizeof(*output), WAR3_RENDER_STATIC_LAYER_SAMPLERS_V1, WAR3_RENDER_STATIC_SAMPLER_FLAGS_MASK, 0};
    return 0;
}
std::int32_t WAR3_RENDER_CALL SubmitEditorModelScene(War3RendererHandle handle,
    const War3RenderEditorModelSceneV2* input) noexcept {
    // 带实例属性的扩展结构按大小识别（见 RenderPluginViewportLighting.h）。
    const bool attributed = input && input->structSize == sizeof(War3RenderEditorModelSceneAttributesV2);
    if (!input || (input->structSize != sizeof(*input) && !attributed) || input->reserved || !input->visibility
        || (static_cast<unsigned>(input->staticModels != nullptr) + static_cast<unsigned>(input->models != nullptr)
            + static_cast<unsigned>(input->particles != nullptr)) != 1) return kInvalid;
    InstanceRawcodes rawcodes;
    if (attributed) {
        const auto* attributes = reinterpret_cast<const War3RenderEditorModelSceneAttributesV2*>(input)->attributes;
        if (input->particles) { if (attributes) return kInvalid; }
        else {
            if (input->models && !input->models->initialPose) return kInvalid;
            const auto count = input->staticModels ? input->staticModels->instanceCount : input->models->initialPose->instanceCount;
            try { if (!CopyInstanceAttributes(attributes, count, rawcodes)) return kInvalid; }
            catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
        }
    }
    if (input->staticModels) return SubmitModelsImpl(handle, input->staticModels, input->visibility, std::move(rawcodes));
    if (input->models) return SubmitSkinnedModelsImpl(handle, input->models, input->visibility, std::move(rawcodes));
    return SubmitParticleModelsImpl(handle, input->particles, input->visibility);
}
std::int32_t WAR3_RENDER_CALL UpdateParticleFrame(War3RendererHandle handle, const War3RenderParticleUpdateV2* input) noexcept {
    if (!handle || !input) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        FrameState frozen;
        { std::lock_guard lock(renderer.mutex); frozen = renderer.state; }
        if (!frozen.particles) return kInvalid;
        auto frame = std::make_shared<ParticleFrameData>();
        if (!War3Map::Render::CopyParticleInput(*input, frozen.particles->TextureCount(), *frame)) return kInvalid;
        auto pose = std::make_shared<SkinPose>();
        if (!War3Map::Render::CopySkinUpdate(*input->modelPose, SkinLayout(frozen), *pose)) return kInvalid;
        if (!ValidateUnmaskedMaterialWork(SkinLayout(frozen), pose.get(), frame.get())) return kInvalid;
        {
            std::lock_guard lock(renderer.mutex);
            if (renderer.state.models != frozen.models || renderer.state.particles != frozen.particles
                || renderer.state.skinLayout != frozen.skinLayout || renderer.state.skinPose != frozen.skinPose
                || renderer.state.particleFrame != frozen.particleFrame || !renderer.state.skinPose
                || pose->contentVersion <= renderer.state.skinPose->contentVersion) return kInvalid;
            renderer.state.skinPose = std::move(pose); renderer.state.particleFrame = std::move(frame);
            renderer.state.poseChanges.reset(); renderer.poseChanges.reset();
            renderer.state.visibility.reset();
            ++renderer.state.request;
        }
        renderer.changed.notify_all(); return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL GetEditorPresentationTarget(War3RendererHandle handle,
    War3RenderEditorPresentationTargetV2* output) noexcept {
    if (!handle || !output || output->structSize < sizeof(*output)) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        std::lock_guard lock(renderer.mutex);
        *output = PresentationTarget(renderer.state);
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
// 只在回收站是唯一持有者时取出：此时渲染线程与其他调用都已放手，取出后由本次提交独占。
template <class T> std::shared_ptr<T> TakeRetired(std::mutex& mutex, std::deque<std::shared_ptr<const T>>& retired) {
    std::shared_ptr<T> taken;
    {
        std::lock_guard lock(mutex);
        for (auto it = retired.begin(); it != retired.end(); ++it) {
            if (it->use_count() != 1) continue;
            taken = std::const_pointer_cast<T>(std::move(*it)); retired.erase(it); break;
        }
    }
    if (taken) ResetKeepingCapacity(*taken);
    else taken = std::make_shared<T>();
    return taken;
}
// 有变化记录时优先取能沿记录补到 input 版本的最新回收姿势：保留其内容，changed 给出要补的实例。
// 取不到时与 TakeRetired 相同（清空后整份复制），changed 为空、delta 为 false。
std::shared_ptr<SkinPose> TakeRetiredPose(Renderer& renderer, const SkinPoseChangeHistory* history,
    const War3RenderSkinUpdateV2& input, std::vector<std::uint32_t>& changed, bool& delta) {
    delta = false; changed.clear();
    if (history && input.matrixFormat == WAR3_RENDER_GROUP_LOCAL_COLUMN_3X4) {
        std::shared_ptr<SkinPose> taken;
        {
            std::lock_guard lock(renderer.mutex);
            auto& retired = renderer.retiredPoses;
            for (auto it = retired.rbegin(); it != retired.rend(); ++it) {
                const auto& candidate = *it;
                if (candidate.use_count() != 1 || candidate->sceneVersion != input.sceneVersion
                    || candidate->matrixFormat != input.matrixFormat
                    || !CollectSkinPoseChanges(history, input.sceneVersion, candidate->contentVersion, input.contentVersion, nullptr)) continue;
                taken = std::const_pointer_cast<SkinPose>(std::move(*it)); retired.erase(std::next(it).base()); break;
            }
        }
        if (taken) {
            if (CollectSkinPoseChanges(history, input.sceneVersion, taken->contentVersion, input.contentVersion, &changed)) {
                delta = true; return taken;
            }
            ResetKeepingCapacity(*taken); return taken;
        }
    }
    return TakeRetired(renderer.mutex, renderer.retiredPoses);
}
// 复制一份姿势：拿到可补的旧副本时只校验、复制变化实例，结果与整份复制逐字节相同；补不上时整份复制。
bool CopyPoseInto(Renderer& renderer, const SkinPoseChangeHistory* history, const War3RenderSkinUpdateV2& input,
    const ModelScene& layout, std::shared_ptr<SkinPose>& pose) {
    std::vector<std::uint32_t> changed;
    bool delta = false;
    pose = TakeRetiredPose(renderer, history, input, changed, delta);
    if (delta && War3Map::Render::CopySkinUpdateInstances(input, layout, changed, *pose)) return true;
    if (delta) ResetKeepingCapacity(*pose);
    return War3Map::Render::CopySkinUpdate(input, layout, *pose);
}
// 取走票据对应的预备更新；驻留布局与输入身份全部吻合才返回，否则丢弃，由调用方照常复制。
std::optional<PreparedEditorUpdate> TakePrepared(Renderer& renderer, std::uint64_t ticket,
    const FrameState& frozen, const War3RenderEditorVisibilityUpdateV2& input) {
    if (!ticket) return std::nullopt;
    std::optional<PreparedEditorUpdate> taken;
    {
        std::lock_guard lock(renderer.mutex);
        const auto found = std::find_if(renderer.prepared.begin(), renderer.prepared.end(),
            [&](const auto& prepared) { return prepared.ticket == ticket; });
        if (found == renderer.prepared.end()) return std::nullopt;
        taken = std::move(*found); renderer.prepared.erase(found);
    }
    if (taken->models == frozen.models && taken->skinLayout == frozen.skinLayout && taken->particles == frozen.particles
        && bool(taken->particleFrame) == (input.particleFrame != nullptr) && taken->source == SourceOf(input)) return taken;
    // 对不上：副本的容量交还回收站供下次复制复用（各至多两份），不在提交线程释放大块内存。
    std::lock_guard lock(renderer.mutex);
    if (taken->pose && renderer.retiredPoses.size() < 2) renderer.retiredPoses.push_back(std::move(taken->pose));
    if (taken->particleFrame && renderer.retiredParticles.size() < 2)
        renderer.retiredParticles.push_back(std::move(taken->particleFrame));
    return std::nullopt;
}
std::int32_t SubmitEditorVisibilityImpl(War3RendererHandle handle,
    const War3RenderEditorVisibilityUpdateV2* input, std::uint64_t ticket, std::uint32_t* used) noexcept {
    if (used) *used = 0;
    if (!handle || !input || input->structSize != sizeof(*input) || input->reserved
        || input->expected.structSize < sizeof(input->expected) || !input->presentationRevision
        || (static_cast<unsigned>(input->modelPose != nullptr) + static_cast<unsigned>(input->particleFrame != nullptr)
            + static_cast<unsigned>(input->staticInstances != nullptr)) > 1) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        FrameState frozen;
        {
            std::lock_guard lock(renderer.mutex);
            if (!SamePresentationTarget(input->expected, PresentationTarget(renderer.state))
                || input->presentationRevision <= renderer.state.lastPresentationRevision) return kInvalid;
            frozen = renderer.state;
        }
        std::shared_ptr<const SkinPose> pose = frozen.skinPose;
        std::shared_ptr<const ParticleFrameData> particles = frozen.particleFrame;
        std::shared_ptr<const std::vector<War3RenderModelInstanceV2>> instances = frozen.instances;
        if (input->staticInstances) {
            if (frozen.skinPose || input->instanceCount != frozen.models->instances.size()
                || frozen.modelEpoch == std::numeric_limits<std::uint64_t>::max()) return kInvalid;
            auto nextInstances = std::make_shared<std::vector<War3RenderModelInstanceV2>>();
            if (input->instanceCount) nextInstances->assign(input->staticInstances, input->staticInstances + input->instanceCount);
            for (std::size_t i = 0; i < nextInstances->size(); ++i) {
                if ((*nextInstances)[i].model != frozen.models->instances[i].model) return kInvalid;
                for (const auto value : (*nextInstances)[i].transform) if (!Coordinate(value)) return kInvalid;
                for (const auto value : (*nextInstances)[i].color) if (!Unit(value)) return kInvalid;
            }
            instances = std::move(nextInstances);
        }
        auto prepared = (input->particleFrame || input->modelPose) ? TakePrepared(renderer, ticket, frozen, *input) : std::nullopt;
        const bool usedPrepared = prepared.has_value();
        if (input->particleFrame) {
            if (!frozen.particles || !frozen.skinPose) return kInvalid;
            if (prepared) { pose = std::move(prepared->pose); particles = std::move(prepared->particleFrame); }
            else {
                auto nextParticles = TakeRetired(renderer.mutex, renderer.retiredParticles);
                if (!War3Map::Render::CopyParticleInput(*input->particleFrame,
                    frozen.particles->TextureCount(), *nextParticles)) return kInvalid;
                auto nextPose = TakeRetired(renderer.mutex, renderer.retiredPoses);
                if (!War3Map::Render::CopySkinUpdate(*input->particleFrame->modelPose, SkinLayout(frozen), *nextPose)) return kInvalid;
                pose = std::move(nextPose); particles = std::move(nextParticles);
            }
        } else if (input->modelPose) {
            if (!frozen.skinPose || frozen.particles) return kInvalid;
            if (prepared) pose = std::move(prepared->pose);
            else {
                auto nextPose = TakeRetired(renderer.mutex, renderer.retiredPoses);
                if (!War3Map::Render::CopySkinUpdate(*input->modelPose, SkinLayout(frozen), *nextPose)) return kInvalid;
                pose = std::move(nextPose);
            }
        }
        if ((input->modelPose || input->particleFrame) && pose->contentVersion <= frozen.skinPose->contentVersion) return kInvalid;
        auto target = PresentationTarget(frozen);
        if (input->staticInstances) ++target.modelEpoch;
        if (pose) { target.sceneVersion = pose->sceneVersion; target.contentVersion = pose->contentVersion; }
        target.particleDrawCount = particles ? static_cast<std::uint32_t>(particles->draws.size()) : 0;
        if (particles && (!pose || PosePayloadBytes(*pose) + particles->PayloadBytes()
            + input->instanceCount + input->particleDrawCount > War3Map::Render::kMaxPoseAndParticlePayloadBytes)) return kInvalid;
        auto visibility = std::make_shared<EditorVisibility>();
        if (!War3Map::Render::CopyEditorVisibility(SkinLayout(frozen), particles.get(), target, *input, *visibility, pose.get())) return kInvalid;
        // 挤出回收站的旧副本在解锁后才析构，不在锁内释放大块内存。
        std::shared_ptr<const SkinPose> droppedPose;
        std::shared_ptr<const ParticleFrameData> droppedParticles;
        {
            std::lock_guard lock(renderer.mutex);
            // CPU预检期间任何模型、姿势、静态实例覆盖或粒子槽变化均拒绝迟到请求。
            if (!SamePresentationTarget(input->expected, PresentationTarget(renderer.state))
                || renderer.state.models != frozen.models || renderer.state.skinPose != frozen.skinPose
                || renderer.state.particles != frozen.particles || renderer.state.particleFrame != frozen.particleFrame
                || renderer.state.instances != frozen.instances
                || input->presentationRevision <= renderer.state.lastPresentationRevision) return kInvalid;
            if (input->modelPose || input->particleFrame) {
                renderer.retiredPoses.push_back(renderer.state.skinPose);
                if (renderer.retiredPoses.size() > 2) { droppedPose = std::move(renderer.retiredPoses.front()); renderer.retiredPoses.pop_front(); }
            }
            if (input->particleFrame && renderer.state.particleFrame) {
                renderer.retiredParticles.push_back(renderer.state.particleFrame);
                if (renderer.retiredParticles.size() > 2) {
                    droppedParticles = std::move(renderer.retiredParticles.front()); renderer.retiredParticles.pop_front();
                }
            }
            renderer.state.skinPose = std::move(pose); renderer.state.particleFrame = std::move(particles);
            if (input->modelPose || input->particleFrame) renderer.state.poseChanges = renderer.poseChanges;
            renderer.state.instances = std::move(instances); renderer.state.modelEpoch = target.modelEpoch;
            renderer.state.visibility = std::move(visibility);
            renderer.state.lastPresentationRevision = input->presentationRevision;
            ++renderer.state.request;
        }
        renderer.changed.notify_all();
        if (used) *used = usedPrepared ? 1u : 0u;
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SubmitEditorVisibility(War3RendererHandle handle,
    const War3RenderEditorVisibilityUpdateV2* input) noexcept {
    return SubmitEditorVisibilityImpl(handle, input, 0, nullptr);
}
// 在调用线程完成与提交相同的复制与校验，结果按票据暂存（见 RenderPreparedUpdatePlugin.h）。
std::int32_t PrepareEditorUpdate(War3RendererHandle handle, const War3RenderEditorVisibilityUpdateV2* input,
    const War3EditorPoseChangesV1* changes, std::uint64_t* ticket) noexcept {
    if (ticket) *ticket = 0;
    if (!handle || !input || !ticket || input->structSize != sizeof(*input) || input->staticInstances
        || (input->modelPose != nullptr) == (input->particleFrame != nullptr)) return kInvalid;
    const auto* poseInput = input->particleFrame ? input->particleFrame->modelPose : input->modelPose;
    if (!poseInput) return kInvalid;
    if (changes) {
        // 清单本身必须完整、严格升序且在实例范围内；是否用得上由插件决定。
        if (changes->structSize != sizeof(*changes) || (changes->instanceCount && !changes->instances)
            || changes->instanceCount > poseInput->instanceCount || !changes->baseContentVersion
            || changes->baseContentVersion >= poseInput->contentVersion) return kInvalid;
        for (std::uint32_t k = 0; k < changes->instanceCount; ++k)
            if (changes->instances[k] >= poseInput->instanceCount || (k && changes->instances[k] <= changes->instances[k - 1])) return kInvalid;
    }
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        FrameState frozen;
        std::shared_ptr<const SkinPoseChangeHistory> history;
        if (changes) {
            SkinPoseChangeRecord record{poseInput->sceneVersion, poseInput->contentVersion, changes->baseContentVersion,
                std::make_shared<const std::vector<std::uint32_t>>(changes->instances, changes->instances + changes->instanceCount)};
            std::lock_guard lock(renderer.mutex);
            renderer.poseChanges = AppendSkinPoseChanges(renderer.poseChanges, std::move(record));
            history = renderer.poseChanges; frozen = renderer.state;
        } else { std::lock_guard lock(renderer.mutex); frozen = renderer.state; }
        PreparedEditorUpdate prepared;
        if (input->particleFrame) {
            if (!frozen.particles || !frozen.skinPose) return kInvalid;
            prepared.particleFrame = TakeRetired(renderer.mutex, renderer.retiredParticles);
            // 粒子与姿势各写各的副本、只读同一输入：粒子在另一线程复制校验，两边都通过才算成功，与先后无关。
            // future 析构会等它结束，异常时引用的对象仍然有效。
            auto particles = std::async(std::launch::async, [&] {
                return War3Map::Render::CopyParticleInput(*input->particleFrame,
                    frozen.particles->TextureCount(), *prepared.particleFrame);
            });
            const bool poseCopied = CopyPoseInto(renderer, history.get(), *poseInput, SkinLayout(frozen), prepared.pose);
            if (!particles.get() || !poseCopied) return kInvalid;
        } else {
            if (!frozen.skinPose || frozen.particles) return kInvalid;
            if (!CopyPoseInto(renderer, history.get(), *poseInput, SkinLayout(frozen), prepared.pose)) return kInvalid;
        }
        prepared.models = frozen.models; prepared.skinLayout = frozen.skinLayout; prepared.particles = frozen.particles;
        prepared.source = SourceOf(*input);
        std::deque<PreparedEditorUpdate> dropped; // 挤出的旧预备在解锁后析构
        {
            std::lock_guard lock(renderer.mutex);
            prepared.ticket = ++renderer.nextPreparedTicket;
            *ticket = prepared.ticket;
            renderer.prepared.push_back(std::move(prepared));
            while (renderer.prepared.size() > 2) { dropped.push_back(std::move(renderer.prepared.front())); renderer.prepared.pop_front(); }
        }
        return 0;
    } catch (...) { *ticket = 0; return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SubmitEditorInstanceRoster(War3RendererHandle handle,
    const War3RenderEditorInstanceRosterV2* input, std::uint64_t* outputTicket) noexcept {
    // 三种结构按 flags 与大小一一对应：旧 base、资产追加、带实例属性（可同时追加资产，assets 同偏移）。
    const bool append = input && (input->flags & WAR3_RENDER_ROSTER_APPEND_ASSETS) != 0;
    const bool attributed = input && (input->flags & WAR3_RENDER_ROSTER_INSTANCE_ATTRIBUTES) != 0;
    if (!handle || !input || !outputTicket
        || (input->flags & ~(WAR3_RENDER_ROSTER_APPEND_ASSETS | WAR3_RENDER_ROSTER_INSTANCE_ATTRIBUTES)) != 0
        || input->structSize != (attributed ? sizeof(War3RenderEditorRosterAttributesV2)
            : append ? sizeof(War3RenderEditorAssetRosterV2) : sizeof(*input))
        || input->reserved[0] || input->reserved[1] || !input->candidatePose || !input->visibility
        || input->expected.structSize < sizeof(input->expected) || !input->expectedAssetIdentity) return kInvalid;
    const auto* assets = append || attributed ? reinterpret_cast<const War3RenderEditorAssetRosterV2*>(input)->assets : nullptr;
    if (append ? (!assets || assets->structSize != sizeof(*assets) || assets->reserved) : assets != nullptr) return kInvalid;
    InstanceRawcodes rawcodes;
    try {
        if (attributed && !CopyInstanceAttributes(reinterpret_cast<const War3RenderEditorRosterAttributesV2*>(input)->attributes,
                input->candidatePose->instanceCount, rawcodes)) return kInvalid;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        FrameState frozen;
        { std::lock_guard lock(renderer.mutex); frozen = renderer.state; }
        const auto& mask = *input->visibility;
        if (!frozen.skinPose || renderer.closing || frozen.assetIdentity != input->expectedAssetIdentity
            || !SamePresentationTarget(PresentationTarget(frozen), input->expected)
            || PresentationRevision(frozen) != input->expectedPresentationRevision
            || frozen.layersRevision != input->expectedLayersRevision
            || frozen.modelEpoch == std::numeric_limits<std::uint64_t>::max()
            || frozen.layersRevision == std::numeric_limits<std::uint64_t>::max()
            || (assets && frozen.assetIdentity == std::numeric_limits<std::uint64_t>::max())
            || input->candidatePose->sceneVersion <= frozen.lastSkinSceneVersion
            || mask.structSize != sizeof(mask) || mask.reserved
            || mask.expected.structSize < sizeof(mask.expected) || !SamePresentationTarget(mask.expected, input->expected)
            || mask.modelPose || mask.particleFrame || mask.staticInstances
            || mask.presentationRevision <= frozen.lastPresentationRevision
            || (!assets && (!!input->candidateParticles != !!frozen.particles))
            || (assets && frozen.particles && !input->candidateParticles)
            || (assets && assets->particleTextureCount && !input->candidateParticles)) return kInvalid;
        const auto& poseInput = *input->candidatePose;
        std::uint64_t poseBytes = std::uint64_t(poseInput.instanceCount) * sizeof(War3RenderSkinnedModelInstanceV2)
            + std::uint64_t(poseInput.groupCount) * sizeof(War3RenderGroupMatrixV2)
            + std::uint64_t(poseInput.alphaCount) * (sizeof(float) + sizeof(War3RenderMeshColorV2));
        const War3RenderMaterialSkinUpdateV2* material = nullptr;
        if (poseInput.structSize == sizeof(War3RenderMaterialStateSkinUpdateV2)) {
            const auto& state = *reinterpret_cast<const War3RenderMaterialStateSkinUpdateV2*>(&poseInput);
            material = &state.base;
            poseBytes += std::uint64_t(state.materialStateCount) * sizeof(War3RenderMaterialStateV2)
                + std::uint64_t(state.materialInstanceSliceCount) * sizeof(War3RenderMaterialLayerSliceV2);
        } else if (poseInput.structSize == sizeof(War3RenderMaterialSkinUpdateV2)) material = reinterpret_cast<const War3RenderMaterialSkinUpdateV2*>(&poseInput);
        if (material) poseBytes += std::uint64_t(material->layerAlphaCount) * sizeof(float)
            + std::uint64_t(material->instanceSliceCount) * sizeof(War3RenderMaterialLayerSliceV2);
        const auto particleBytes = input->candidateParticles
            ? War3Map::Render::ParticleInputPayloadBytes(*input->candidateParticles) : std::optional<std::uint64_t>(0);
        if (!particleBytes) return kInvalid;
        if (poseBytes + *particleBytes + mask.instanceCount + mask.particleDrawCount > War3Map::Render::kMaxPoseAndParticlePayloadBytes) return kInvalid;
        auto roster = std::make_shared<RosterCandidate>();
        roster->assetIdentity = frozen.assetIdentity; roster->expected = input->expected; roster->rawcodes = std::move(rawcodes);
        roster->candidateAssetIdentity = assets ? frozen.assetIdentity + 1 : frozen.assetIdentity;
        roster->expectedPresentationRevision = input->expectedPresentationRevision;
        roster->expectedLayersRevision = input->expectedLayersRevision;
        roster->baseModels = frozen.models; roster->baseLayout = frozen.skinLayout; roster->basePose = frozen.skinPose;
        roster->baseParticles = frozen.particles; roster->baseParticleFrame = frozen.particleFrame;
        roster->baseVisibility = frozen.visibility; roster->layers = std::make_shared<ModelSceneLayers>();
        auto layout = std::make_shared<ModelScene>();
        if (assets) {
            if (assets->prefix.particleTextureCount != (frozen.particles ? frozen.particles->TextureCount() : 0)) return kInvalid;
            std::uint64_t payload = 0;
            if (!War3Map::Render::CopySkinAssetAppend(*assets, poseInput, frozen.models, *layout, payload)) return kInvalid;
            const auto modelBytes = ResidentTextureBytes(*frozen.models);
            const auto particleTextureBytes = frozen.particles ? ResidentTextureBytes(*frozen.particles) : 0;
            if (modelBytes > kMaxModelTextureTotal || particleTextureBytes > kMaxTextureTotal) return kInvalid;
            TextureChains modelChains, particleChains;
            if (!ValidateTextureChains(assets->modelTextures, assets->modelTextureCount,
                    {kMaxTextureBytes, kMaxMipChainBytes, kMaxModelTextureTotal - modelBytes}, modelChains)
                || !ValidateTextureChains(assets->particleTextures, assets->particleTextureCount,
                    {kMaxTextureBytes, kMaxMipChainBytes, kMaxTextureTotal - particleTextureBytes}, particleChains)
                || payload + modelBytes + modelChains.pixelBytes + modelChains.descriptorBytes > kMaxModelBytes) return kInvalid;
            for (const auto& texture : modelChains.descriptions) if (texture.atlasColumns != 1 || texture.atlasRows != 1) return kInvalid;
            for (const auto& texture : particleChains.descriptions) if (texture.atlasColumns != 1 || texture.atlasRows != 1) return kInvalid;
            layout->textures = CopyTextureChains(modelChains);
            layout->SealStaticSuffix();
            roster->models = layout;
            if (input->candidateParticles) {
                auto library = std::make_shared<ParticleSceneData>();
                // 空suffix不增加拥有链深度；最多只保留真正上传过的粒子纹理页。
                library->staticBase = frozen.particles && frozen.particles->textures.empty()
                    ? frozen.particles->staticBase : frozen.particles;
                library->prefixTextures = assets->prefix.particleTextureCount;
                library->textures = CopyTextureChains(particleChains); roster->particleAssets = std::move(library);
            }
        } else if (!War3Map::Render::CopySkinRoster(poseInput, *frozen.models, *layout)) return kInvalid;
        roster->pose = layout->initialSkin; roster->layout = std::move(layout);
        if (input->candidateParticles) {
            if (input->candidateParticles->modelPose != input->candidatePose) return kInvalid;
            auto particles = std::make_shared<ParticleFrameData>();
            if (!War3Map::Render::CopyParticleInput(*input->candidateParticles,
                assets ? roster->particleAssets->TextureCount() : frozen.particles->TextureCount(), *particles)) return kInvalid;
            roster->particleFrame = std::move(particles);
        }
        auto target = input->expected;
        target.mode = roster->particleFrame ? WAR3_EDITOR_PRESENTATION_PARTICLES : WAR3_EDITOR_PRESENTATION_SKINNED;
        ++target.modelEpoch; target.sceneVersion = roster->pose->sceneVersion; target.contentVersion = roster->pose->contentVersion;
        target.instanceCount = static_cast<std::uint32_t>(roster->pose->instances.size());
        target.particleDrawCount = roster->particleFrame ? static_cast<std::uint32_t>(roster->particleFrame->draws.size()) : 0;
        auto visibility = std::make_shared<EditorVisibility>();
        if (!War3Map::Render::CopyEditorVisibility(*roster->layout, roster->particleFrame.get(), target, mask, *visibility)) return kInvalid;
        roster->visibility = std::move(visibility);
        {
            std::lock_guard lock(renderer.mutex);
            if (!RosterBaseMatches(renderer.state, *roster) || renderer.closing
                || mask.presentationRevision <= renderer.state.lastPresentationRevision
                || renderer.nextRosterTicket == std::numeric_limits<std::uint64_t>::max()) return kInvalid;
            if (renderer.state.roster) {
                auto& previous = renderer.rosterResults[(renderer.state.roster->ticket - 1) % renderer.rosterResults.size()];
                if (previous.ticket == renderer.state.roster->ticket && previous.state == WAR3_RENDER_ROSTER_QUEUED) {
                    previous.state = WAR3_RENDER_ROSTER_SUPERSEDED; previous.result = kTimeout;
                }
            }
            roster->ticket = ++renderer.nextRosterTicket;
            auto& ticket = renderer.rosterResults[(roster->ticket - 1) % renderer.rosterResults.size()];
            ticket = {}; ticket.structSize = sizeof(ticket); ticket.state = WAR3_RENDER_ROSTER_QUEUED;
            ticket.result = kTimeout; ticket.ticket = roster->ticket; ticket.assetIdentity = roster->candidateAssetIdentity;
            ticket.layersRevision = frozen.layersRevision + 1; ticket.presentationRevision = mask.presentationRevision;
            ticket.target = target;
            renderer.state.roster = std::move(roster); ++renderer.state.request;
            *outputTicket = ticket.ticket;
        }
        renderer.changed.notify_all(); return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL GetEditorRosterCapabilities(War3RendererHandle handle, std::uint32_t* flags) noexcept {
    if (!handle || !flags) return kInvalid;
    *flags = WAR3_RENDER_ROSTER_APPEND_ASSETS; return 0;
}
std::int32_t WAR3_RENDER_CALL GetEditorInstanceRosterResult(War3RendererHandle handle,
    std::uint64_t ticket, War3RenderInstanceRosterResultV2* output) noexcept {
    if (!handle || !output || output->structSize < sizeof(*output)) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle); std::lock_guard lock(renderer.mutex);
        if (!ticket) {
            War3RenderInstanceRosterResultV2 value{}; value.structSize = sizeof(value);
            value.state = WAR3_RENDER_ROSTER_TARGET; value.assetIdentity = renderer.state.assetIdentity;
            value.target = PresentationTarget(renderer.state);
            value.layersRevision = renderer.state.layersRevision; value.presentationRevision = PresentationRevision(renderer.state);
            *output = value; return 0;
        }
        const auto& value = renderer.rosterResults[(ticket - 1) % renderer.rosterResults.size()];
        if (value.ticket != ticket || !value.structSize) return kInvalid;
        *output = value; return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t WAR3_RENDER_CALL CancelEditorInstanceRoster(War3RendererHandle handle,
    std::uint64_t ticket, War3RenderInstanceRosterResultV2* output) noexcept {
    if (!handle || !ticket || !output || output->structSize < sizeof(*output)) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle); std::lock_guard lock(renderer.mutex);
        auto& value = renderer.rosterResults[(ticket - 1) % renderer.rosterResults.size()];
        if (value.ticket != ticket || !value.structSize) return kInvalid;
        if (value.state == WAR3_RENDER_ROSTER_QUEUED && renderer.state.roster
            && renderer.state.roster->ticket == ticket) {
            value.state = WAR3_RENDER_ROSTER_SUPERSEDED; value.result = kTimeout;
            renderer.state.roster.reset(); ++renderer.state.request;
            renderer.changed.notify_all();
        }
        // 已Publish但尚未Draw/Present的票据仍为QUEUED；不能把它假记成撤销或回滚。
        // 已COMPLETED/REJECTED/SUPERSEDED只返回真实终态，不改GPU/完成帧。
        *output = value; return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
bool Finite(const float* values, std::size_t count, float minimum, float maximum) {
    return std::all_of(values, values + count, [&](float value) { return std::isfinite(value) && value >= minimum && value <= maximum; });
}
std::int32_t WAR3_RENDER_CALL SetEnvironment(War3RendererHandle renderer, const War3RenderEnvironmentV2* input) noexcept {
    if (!renderer || !input || input->structSize != sizeof(*input)) return kInvalid;
    const auto& e = *input;
    const auto lengthSquared = e.towardLight[0] * e.towardLight[0] + e.towardLight[1] * e.towardLight[1]
        + e.towardLight[2] * e.towardLight[2];
    if (!Finite(e.towardLight, 3, -1.0e6f, 1.0e6f) || !(lengthSquared > 1.0e-12f) || !Finite(e.lightColor, 3, 0, 16)
        || !Finite(e.ambientColor, 3, 0, 16) || e.fogMode > WAR3_RENDER_FOG_EXP2 || !Finite(e.fogColor, 3, 0, 1)) return kInvalid;
    if (e.fogMode == WAR3_RENDER_FOG_LINEAR && !(Coordinate(e.fogStart) && Coordinate(e.fogEnd) && e.fogStart < e.fogEnd)) return kInvalid;
    if (e.fogMode >= WAR3_RENDER_FOG_EXP && !(std::isfinite(e.fogDensity) && e.fogDensity >= 0 && e.fogDensity <= 1)) return kInvalid;
    if (e.shadowWidth != 0) {
        if (e.shadowWidth > 8192 || e.shadowHeight == 0 || e.shadowHeight > 8192 || !e.shadow || !Coordinate(e.shadowOriginX)
            || !Coordinate(e.shadowOriginY) || !(std::isfinite(e.shadowCellSize) && e.shadowCellSize > 0 && e.shadowCellSize <= 1.0e5f)
            || !Unit(e.shadowDarkness)) return kInvalid;
    } else if (e.shadowHeight != 0) return kInvalid;
    try {
        auto environment = std::make_shared<Environment>();
        environment->values = e;
        environment->values.shadow = nullptr;
        if (e.shadowWidth != 0) environment->shadow.assign(e.shadow, e.shadow + static_cast<std::size_t>(e.shadowWidth) * e.shadowHeight);
        std::shared_ptr<const Environment> published = std::move(environment);
        return Update(renderer, [&published](auto& state) { state.environment = std::move(published); });
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
// 地表光与天空光的字段相同，范围与 setEnvironment 的模型光相同（RenderPluginTerrainLight.h、RenderPluginSkyLight.h）。
template<class Light> bool ValidLight(const Light& t) noexcept {
    const auto lengthSquared = t.towardLight[0] * t.towardLight[0] + t.towardLight[1] * t.towardLight[1]
        + t.towardLight[2] * t.towardLight[2];
    return t.structSize == sizeof(t) && Finite(t.towardLight, 3, -1.0e6f, 1.0e6f) && lengthSquared > 1.0e-12f
        && Finite(t.lightColor, 3, 0, 16) && Finite(t.ambientColor, 3, 0, 16) && !t.reserved[0] && !t.reserved[1];
}
// 空指针清除。
std::int32_t WAR3_RENDER_CALL SetTerrainLight(War3RendererHandle renderer, const War3RenderTerrainLightV2* light) noexcept {
    if (!kTerrainLight || !renderer) return kInvalid;
    if (!light) return Update(renderer, [](auto& state) { state.terrainLight.reset(); });
    if (!ValidLight(*light)) return kInvalid;
    return Update(renderer, [value = *light](auto& state) { state.terrainLight = value; });
}
std::int32_t WAR3_RENDER_CALL SetSkyLight(War3RendererHandle renderer, const War3RenderSkyLightV2* light) noexcept {
    if (!kSkyLight || !renderer) return kInvalid;
    if (!light) return Update(renderer, [](auto& state) { state.skyLight.reset(); });
    if (!ValidLight(*light)) return kInvalid;
    return Update(renderer, [value = *light](auto& state) { state.skyLight = value; });
}
// 动态水面的范围与贴图布局见 RenderPluginTerrainWater.h；通过后一次深拷贝。
bool ValidTerrainWater(const War3RenderTerrainWaterV2& w, std::size_t& frameBytes) noexcept {
    if (w.structSize != sizeof(w) || (w.flags & ~WAR3_RENDER_TERRAIN_WATER_LIT) || w.reserved || !w.frames
        || w.cells == 0 || w.cells > WAR3_RENDER_TERRAIN_WATER_MAX_CELLS
        || w.frameCount == 0 || w.frameCount > WAR3_RENDER_TERRAIN_WATER_MAX_FRAMES
        || w.mipCount == 0 || w.mipCount > WAR3_RENDER_TERRAIN_WATER_MAX_MIPS
        || !Finite(&w.minDepth, 1, -1.0e6f, 1.0e6f) || !Finite(&w.maxDepth, 1, -1.0e6f, 1.0e6f)
        || !(w.minDepth < w.maxDepth)) return false;
    std::uint64_t total = 0;
    for (std::uint32_t frame = 0; frame < w.frameCount; ++frame) {
        std::uint32_t width = w.frames[0].width, height = w.frames[0].height;
        if (!width || !height || width > WAR3_RENDER_TERRAIN_WATER_MAX_DIMENSION
            || height > WAR3_RENDER_TERRAIN_WATER_MAX_DIMENSION) return false;
        for (std::uint32_t level = 0; level < w.mipCount; ++level) {
            const auto& mip = w.frames[std::size_t(frame) * w.mipCount + level];
            const auto bytes = std::uint64_t(width) * height * 4;
            if (mip.structSize != sizeof(mip) || mip.width != width || mip.height != height || mip.rgbaByteCount != bytes
                || !mip.rgba || (level + 1 < w.mipCount && width == 1 && height == 1)) return false;
            total += bytes;
            width = std::max(1u, width / 2); height = std::max(1u, height / 2);
        }
        if (total > WAR3_RENDER_TERRAIN_WATER_MAX_RGBA_BYTES) return false;
    }
    frameBytes = static_cast<std::size_t>(total / w.frameCount);
    return true;
}
std::int32_t WAR3_RENDER_CALL SetTerrainWater(War3RendererHandle renderer, const War3RenderTerrainWaterV2* input) noexcept {
    if (!kTerrainWater || !renderer) return kInvalid;
    if (!input) return Update(renderer, [](auto& state) { state.terrainWater.reset(); state.terrainWaterFrame = 0; });
    std::size_t frameBytes = 0;
    if (!ValidTerrainWater(*input, frameBytes)) return kInvalid;
    try {
        auto water = std::make_shared<War3Map::Render::TerrainWaterData>();
        water->flags = input->flags; water->cells = input->cells; water->frameCount = input->frameCount;
        water->minDepth = input->minDepth; water->maxDepth = input->maxDepth;
        static_assert(sizeof(water->ramp) == sizeof(input->ramp));
        std::memcpy(water->ramp.data(), input->ramp, sizeof(input->ramp));
        water->frameBytes = frameBytes;
        water->rgba.reserve(frameBytes * input->frameCount);
        for (std::uint32_t index = 0; index < input->frameCount * input->mipCount; ++index) {
            const auto& mip = input->frames[index];
            if (index < input->mipCount) water->levels.push_back({mip.width, mip.height, water->rgba.size()});
            const auto* bytes = static_cast<const std::uint8_t*>(mip.rgba);
            water->rgba.insert(water->rgba.end(), bytes, bytes + static_cast<std::size_t>(mip.rgbaByteCount));
        }
        std::shared_ptr<const War3Map::Render::TerrainWaterData> published = std::move(water);
        return Update(renderer, [&published](auto& state) { state.terrainWater = std::move(published); state.terrainWaterFrame = 0; });
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SetTerrainWaterFrame(War3RendererHandle handle, std::uint32_t frame) noexcept {
    if (!kTerrainWater || !handle) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        {
            std::lock_guard lock(renderer.mutex);
            auto& state = renderer.state;
            if (!state.terrainWater || frame >= state.terrainWater->frameCount) return kInvalid;
            if (state.terrainWaterFrame == frame) return 0;
            state.terrainWaterFrame = frame; ++state.request;
        }
        renderer.changed.notify_all();
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t WAR3_RENDER_CALL UpdateModelInstances(War3RendererHandle handle, const War3RenderModelInstanceV2* input,
    std::uint32_t count) noexcept {
    if (!handle || (count && !input)
        || static_cast<std::uint64_t>(count) * sizeof(War3RenderModelInstanceV2) > kMaxModelBytes) return kInvalid;
    try {
        auto copy = std::make_shared<std::vector<War3RenderModelInstanceV2>>();
        if (count) copy->assign(input, input + count);
        for (const auto& instance : *copy) {
            for (const auto value : instance.transform) if (!Coordinate(value)) return kInvalid;
            for (const auto value : instance.color) if (!Unit(value)) return kInvalid;
        }
        auto& renderer = *static_cast<Renderer*>(handle);
        {
            std::lock_guard lock(renderer.mutex);
            if (renderer.state.models->initialSkin) return kInvalid; // 蒙皮必须走带内容版本的入口
            if (renderer.state.modelEpoch == std::numeric_limits<std::uint64_t>::max()) return kInvalid;
            const auto& current = renderer.state.models->instances;
            if (current.size() != copy->size()) return kInvalid;
            for (std::size_t i = 0; i < copy->size(); ++i) if ((*copy)[i].model != current[i].model) return kInvalid;
            renderer.state.instances = std::move(copy);
            renderer.state.visibility.reset(); ++renderer.state.modelEpoch;
            ++renderer.state.request;
        }
        renderer.changed.notify_all();
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SetOverlayLines(War3RendererHandle renderer, const War3RenderOverlayLineV2* input,
    std::uint32_t count) noexcept {
    constexpr std::uint32_t kMaxOverlayLines = 262144;
    if (!renderer || (count && !input) || count > kMaxOverlayLines) return kInvalid;
    try {
        auto vertices = std::make_shared<std::vector<War3RenderVertexV2>>();
        vertices->reserve(static_cast<std::size_t>(count) * 2);
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto& line = input[i];
            for (int axis = 0; axis < 3; ++axis)
                if (!Coordinate(line.from[axis]) || !Coordinate(line.to[axis]) || !Unit(line.color[axis])) return kInvalid;
            vertices->push_back({line.from[0], line.from[1], line.from[2], line.color[0], line.color[1], line.color[2]});
            vertices->push_back({line.to[0], line.to[1], line.to[2], line.color[0], line.color[1], line.color[2]});
        }
        std::shared_ptr<const std::vector<War3RenderVertexV2>> published = std::move(vertices);
        return Update(renderer, [&published](auto& state) { state.overlay = std::move(published); });
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL SubmitTerrain(War3RendererHandle renderer, const War3RenderTerrainSceneV2* input) noexcept {
    if (!input || input->structSize != sizeof(*input) || input->textureCount > kMaxTerrainTextures
        || (input->textureCount && !input->textures)) return kInvalid;
    // 旧 ABI 仅包装为一层、一个 cell，复用全部预检和原子发布，不改变其布局或 mip0 行为。
    std::array<War3RenderMipRgbaV2, kMaxTerrainTextures> mips{};
    std::array<War3RenderTextureMipChainV2, kMaxTerrainTextures> textures{};
    for (std::uint32_t i = 0; i < input->textureCount; ++i) {
        const auto old = input->textures[i];
        if (old.structSize != sizeof(old)) return kInvalid;
        mips[i] = {sizeof(War3RenderMipRgbaV2), old.width, old.height, old.rgbaByteCount, old.rgba};
        textures[i] = {sizeof(War3RenderTextureMipChainV2), 1, 0, 1, 1, &mips[i]};
    }
    const War3RenderTerrainMipSceneV2 scene{sizeof(War3RenderTerrainMipSceneV2), input->vertexCount,
        input->indexCount, input->textureCount, input->batchCount, input->documentRevision,
        input->vertices, input->indices, textures.data(), input->batches};
    return SubmitTerrainMips(renderer, &scene);
}
void WAR3_RENDER_CALL Frame(War3RendererHandle renderer) noexcept { (void)Update(renderer, [](auto&) {}); }
std::int32_t WAR3_RENDER_CALL Status(War3RendererHandle handle, War3RenderStatusV2* output) noexcept {
    if (!handle || !output || output->structSize != sizeof(*output)) return kInvalid;
    try { auto& renderer = *static_cast<Renderer*>(handle); std::lock_guard lock(renderer.mutex); *output = renderer.status; return 0; }
    catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t CapturePixels(War3RendererHandle handle, void* data, std::uint64_t size,
    War3RenderCaptureInfoV2* legacyReceipt, War3RenderCapturedFrameV2* frameReceipt,
    War3RenderSkinnedCapturedFrameV2* skinReceipt = nullptr, War3RenderParticleCapturedFrameV2* particleReceipt = nullptr,
    War3RenderEditorCapturedFrameV2* presentationReceipt = nullptr, std::uint64_t expectedModelEpoch = 0,
    std::uint64_t expectedPresentationRevision = 0, War3RenderLayeredCapturedFrameV2* layerReceipt = nullptr,
    std::uint64_t expectedLayersRevision = 0) noexcept {
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        std::unique_lock lock(renderer.mutex);
        if (renderer.status.result != 0) return renderer.status.result;
        const auto wantedLayers = renderer.state.modelLayers;
        if (layerReceipt && renderer.state.layersRevision != expectedLayersRevision) return kTimeout;
        const auto wantedVisibility = presentationReceipt ? renderer.state.visibility : nullptr;
        if (presentationReceipt && (!wantedVisibility || wantedVisibility->status.modelEpoch != expectedModelEpoch
            || wantedVisibility->status.presentationRevision != expectedPresentationRevision)) return kTimeout;
        const bool needsSkin = skinReceipt || particleReceipt || (wantedVisibility && wantedVisibility->status.mode != WAR3_EDITOR_PRESENTATION_STATIC);
        const bool needsParticles = particleReceipt || (wantedVisibility && wantedVisibility->status.mode == WAR3_EDITOR_PRESENTATION_PARTICLES);
        if (renderer.captureActive || (needsSkin && !renderer.state.skinPose)
            || (needsParticles && !renderer.state.particles)) return kInvalid;
        if (size < static_cast<std::uint64_t>(renderer.state.width) * renderer.state.height * 4) return kInvalid;
        renderer.captureActive = true;
        struct ResetCapture { Renderer& renderer; ~ResetCapture() { renderer.captureActive = false; } } reset{renderer};
        const bool defer = kDeferredCapture && renderer.deferCapturePixels;
        renderer.state.captureDeferred = defer;
        const auto ticket = ++renderer.state.capture;
        ++renderer.state.request;
        renderer.changed.notify_all();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        const HANDLE worker = static_cast<HANDLE>(renderer.thread.native_handle());
        while (renderer.captureDone < ticket && !renderer.closing && renderer.status.result == 0) {
            if (std::chrono::steady_clock::now() >= deadline) return kTimeout;
            lock.unlock();
            // 显式截图也可能由 HWND 所属线程调用；不可持锁等待同步窗口消息。
            const DWORD waited = MsgWaitForMultipleObjectsEx(1, &worker, 10, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
            MSG message{};
            (void)PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            if (waited == WAIT_FAILED) Sleep(1);
            lock.lock();
        }
        if (renderer.status.result != 0) return renderer.status.result;
        if (renderer.closing || (!defer && (renderer.pixels.empty() || size < renderer.pixels.size()))) return kInvalid;
        if (defer && renderer.deferredTicket != ticket) return kTimeout;
        if (frameReceipt || skinReceipt || particleReceipt || presentationReceipt || layerReceipt) {
            const auto& captured = renderer.capturedFrame;
            const auto& view = captured.view;
            if (captured.capture.ticket != ticket || !view.frameCount ||
                captured.capture.frameCount != view.frameCount ||
                captured.capture.documentRevision != view.documentRevision ||
                captured.capture.width != view.width || captured.capture.height != view.height ||
                view.documentRevision != renderer.state.mesh->revision ||
                view.width != renderer.state.width || view.height != renderer.state.height ||
                view.surfaceEpoch != renderer.state.surfaceEpoch || view.sceneEpoch != renderer.state.sceneEpoch ||
                view.viewEpoch != renderer.state.viewEpoch) return kTimeout;
            if (!defer && renderer.pixels.size() != static_cast<std::uint64_t>(view.width) * view.height * 4) {
                return static_cast<std::int32_t>(E_FAIL);
            }
        }
        if (presentationReceipt) {
            if (renderer.state.visibility != wantedVisibility || renderer.completedVisibilityRequest != wantedVisibility
                || renderer.completedModelEpoch != renderer.state.modelEpoch || renderer.state.modelEpoch != expectedModelEpoch
                || renderer.completedModelRequest != renderer.state.models || renderer.completedPoseRequest != renderer.state.skinPose
                || renderer.completedInstanceRequest != renderer.state.instances
                || renderer.completedParticleScene != renderer.state.particles || renderer.completedParticleFrame != renderer.state.particleFrame)
                return kTimeout;
            if (renderer.visibilityUploadResult < 0) return renderer.visibilityUploadResult;
            const auto& presentation = renderer.capturedPresentationFrame.presentation;
            if (presentation.modelEpoch != expectedModelEpoch || presentation.presentationRevision != expectedPresentationRevision
                || presentation.sceneVersion != wantedVisibility->status.sceneVersion
                || presentation.contentVersion != wantedVisibility->status.contentVersion
                // 实例增量保留静态models资产；当前名册来自已验证的skinPose，不能拿首次上传的实例数校验新完成帧。
                || presentation.instanceCount != PresentationTarget(renderer.state).instanceCount
                || presentation.particleDrawCount != (renderer.state.particleFrame ? renderer.state.particleFrame->draws.size() : 0))
                return kTimeout;
        }
        if (needsSkin) {
            if (renderer.completedModelRequest == renderer.state.models && renderer.completedPoseRequest == renderer.state.skinPose
                && renderer.completedParticleScene == renderer.state.particles && renderer.completedParticleFrame == renderer.state.particleFrame
                && renderer.skinUploadResult < 0) return renderer.skinUploadResult;
            const auto& skin = renderer.capturedSkinFrame.skin;
            if (!renderer.state.skinPose || !skin.active || skin.result != 0
                || skin.frameCount != renderer.capturedFrame.capture.frameCount
                || skin.sceneVersion != renderer.state.skinPose->sceneVersion
                || skin.contentVersion != renderer.state.skinPose->contentVersion) return kTimeout;
        }
        if (needsParticles) {
            const auto& particles = renderer.capturedParticleFrame.particles;
            if (!renderer.state.particles || !renderer.state.particleFrame
                || renderer.completedParticleScene != renderer.state.particles || renderer.completedParticleFrame != renderer.state.particleFrame
                || particles.sceneVersion != renderer.state.particleFrame->sceneVersion
                || particles.contentVersion != renderer.state.particleFrame->contentVersion
                || particles.vertexCount != renderer.state.particleFrame->vertices.size()
                || particles.drawCount != renderer.state.particleFrame->draws.size()) return kTimeout;
        }
        if (layerReceipt) {
            const auto& layered = renderer.capturedLayeredFrame;
            if (renderer.state.layersRevision != expectedLayersRevision || renderer.state.modelLayers != wantedLayers
                || renderer.completedLayers != wantedLayers || layered.layersRevision != expectedLayersRevision
                || layered.layerCount != wantedLayers->size() || renderer.completedModelEpoch != renderer.state.modelEpoch
                || renderer.completedModelRequest != renderer.state.models || renderer.completedPoseRequest != renderer.state.skinPose
                || renderer.completedParticleScene != renderer.state.particles || renderer.completedParticleFrame != renderer.state.particleFrame
                || renderer.completedInstanceRequest != renderer.state.instances) return kTimeout;
            if (renderer.skinUploadResult < 0) return renderer.skinUploadResult;
            for (std::size_t i = 0; i < wantedLayers->size(); ++i) {
                const auto& wanted = *(*wantedLayers)[i]; const auto& actual = layered.layers[i];
                if (actual.result != 0) return actual.result;
                if (actual.layerId != wanted.id || actual.parentModelEpoch != wanted.parentModelEpoch
                    || actual.parentModelEpoch != renderer.state.modelEpoch || actual.revision != wanted.revision
                    || actual.skin.sceneVersion != wanted.pose->sceneVersion || actual.skin.contentVersion != wanted.pose->contentVersion
                    || actual.skin.frameCount != layered.world.frame.capture.frameCount) return kTimeout;
                if (wanted.particleFrame && (actual.particles.sceneVersion != wanted.particleFrame->sceneVersion
                    || actual.particles.contentVersion != wanted.particleFrame->contentVersion
                    || actual.particles.vertexCount != wanted.particleFrame->vertices.size()
                    || actual.particles.drawCount != wanted.particleFrame->draws.size())) return kTimeout;
            }
        }
        if (!defer) std::memcpy(data, renderer.pixels.data(), renderer.pixels.size()); // 推迟截图：像素随后凭票据取回
        if (layerReceipt) *layerReceipt = renderer.capturedLayeredFrame;
        else if (presentationReceipt) *presentationReceipt = renderer.capturedPresentationFrame;
        else if (particleReceipt) *particleReceipt = renderer.capturedParticleFrame;
        else if (skinReceipt) *skinReceipt = renderer.capturedSkinFrame;
        else if (frameReceipt) *frameReceipt = renderer.capturedFrame;
        else *legacyReceipt = renderer.captureInfo;
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_OUTOFMEMORY); }
}
std::int32_t WAR3_RENDER_CALL Capture(War3RendererHandle handle, void* data, std::uint64_t size,
    War3RenderCaptureInfoV2* receipt) noexcept {
    if (!handle || !data || !receipt || receipt->structSize != sizeof(*receipt)) return kInvalid;
    return CapturePixels(handle, data, size, receipt, nullptr);
}
std::int32_t WAR3_RENDER_CALL CaptureFrame(War3RendererHandle handle, void* data, std::uint64_t size,
    War3RenderCapturedFrameV2* receipt) noexcept {
    // 只读取前四字节，先拒绝短结构；接受未来更大的尾部，但只赋值已知结构前缀。
    if (!handle || !data || !receipt || receipt->structSize < sizeof(*receipt)) return kInvalid;
    return CapturePixels(handle, data, size, nullptr, receipt);
}
std::int32_t WAR3_RENDER_CALL CaptureSkinnedFrame(War3RendererHandle handle, void* data, std::uint64_t size,
    War3RenderSkinnedCapturedFrameV2* receipt) noexcept {
    if (!handle || !data || !receipt || receipt->structSize < sizeof(*receipt)) return kInvalid;
    return CapturePixels(handle, data, size, nullptr, nullptr, receipt);
}
std::int32_t WAR3_RENDER_CALL CaptureParticleFrame(War3RendererHandle handle, void* data, std::uint64_t size,
    War3RenderParticleCapturedFrameV2* receipt) noexcept {
    if (!handle || !data || !receipt || receipt->structSize < sizeof(*receipt)) return kInvalid;
    return CapturePixels(handle, data, size, nullptr, nullptr, nullptr, receipt);
}
std::int32_t WAR3_RENDER_CALL CaptureEditorPresentationFrame(War3RendererHandle handle,
    std::uint64_t expectedModelEpoch, std::uint64_t expectedPresentationRevision,
    void* data, std::uint64_t size, War3RenderEditorCapturedFrameV2* receipt) noexcept {
    if (!handle || !data || !receipt || receipt->structSize < sizeof(*receipt)
        || !expectedModelEpoch || !expectedPresentationRevision) return kInvalid;
    return CapturePixels(handle, data, size, nullptr, nullptr, nullptr, nullptr, receipt,
        expectedModelEpoch, expectedPresentationRevision);
}
std::int32_t WAR3_RENDER_CALL CaptureLayeredFrame(War3RendererHandle handle, std::uint64_t expectedLayersRevision,
    void* data, std::uint64_t size, War3RenderLayeredCapturedFrameV2* receipt) noexcept {
    if (!handle || !data || !receipt || receipt->structSize < sizeof(*receipt) || !expectedLayersRevision) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        std::uint64_t epoch = 0, presentation = 0;
        {
            std::lock_guard lock(renderer.mutex);
            if (renderer.state.layersRevision != expectedLayersRevision) return kTimeout;
            if (renderer.state.visibility) {
                epoch = renderer.state.modelEpoch; presentation = renderer.state.visibility->status.presentationRevision;
            }
        }
        War3RenderCapturedFrameV2 frame{sizeof(frame)};
        War3RenderEditorCapturedFrameV2 world{sizeof(world)};
        return CapturePixels(handle, data, size, nullptr, &frame, nullptr, nullptr,
            presentation ? &world : nullptr, epoch, presentation, receipt, expectedLayersRevision);
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t WAR3_RENDER_CALL ViewInfo(War3RendererHandle handle, War3RenderViewInfoV2* output) noexcept {
    if (!handle || !output || output->structSize != sizeof(*output)) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        std::lock_guard lock(renderer.mutex);
        if (renderer.status.result != 0) return renderer.status.result;
        const auto& frame = renderer.viewInfo;
        if (!frame.frameCount || frame.surfaceEpoch != renderer.state.surfaceEpoch ||
            frame.sceneEpoch != renderer.state.sceneEpoch || frame.viewEpoch != renderer.state.viewEpoch) return kTimeout;
        *output = frame;
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t WAR3_RENDER_CALL GetTerrainGridCaptureFacts(War3RendererHandle handle,
    const War3RenderViewInfoV2* expected, War3RenderTerrainGridCaptureFactsV2* output) noexcept {
    if (!handle || !expected || expected->structSize != sizeof(*expected) || !output
        || output->structSize < sizeof(*output) || !expected->frameCount || !expected->width || !expected->height
        || !expected->surfaceEpoch || !expected->sceneEpoch || !expected->viewEpoch
        || !std::all_of(std::begin(expected->viewProjection), std::end(expected->viewProjection),
            [](float value) { return std::isfinite(value); })) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle); std::lock_guard lock(renderer.mutex);
        if (renderer.status.result) return renderer.status.result;
        const auto& facts = renderer.capturedGridFacts; const auto& captured = facts.view;
        const auto& state = renderer.state;
        if (renderer.closing || renderer.captureActive || renderer.captureDone != state.capture
            || !state.mesh->terrainGrid || facts.gridFormat != (state.mesh->unlitGrid
                ? WAR3_RENDER_TERRAIN_GRID_FETCH_UNLIT_V2 : WAR3_RENDER_TERRAIN_GRID_FETCH_V1)
            || captured.structSize != sizeof(captured) || captured.width != expected->width || captured.height != expected->height
            || captured.frameCount != expected->frameCount || captured.documentRevision != expected->documentRevision
            || captured.surfaceEpoch != expected->surfaceEpoch || captured.sceneEpoch != expected->sceneEpoch
            || captured.viewEpoch != expected->viewEpoch
            || !std::equal(std::begin(captured.viewProjection), std::end(captured.viewProjection), expected->viewProjection)
            || state.width != captured.width || state.height != captured.height || state.mesh->revision != captured.documentRevision
            || state.surfaceEpoch != captured.surfaceEpoch || state.sceneEpoch != captured.sceneEpoch || state.viewEpoch != captured.viewEpoch)
            return kTimeout;
        std::memcpy(output, &facts, sizeof(facts)); // 更大caller输出的未知尾部保持原字。
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t WAR3_RENDER_CALL GetEditorCompletedFrame(War3RendererHandle handle,
    War3RenderEditorCompletedFrameV2* output) noexcept {
    if (!handle || !output || output->structSize < sizeof(*output)) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        std::lock_guard lock(renderer.mutex);
        if (renderer.status.result != 0) return renderer.status.result;
        const auto& state = renderer.state;
        const auto& frame = renderer.completedEditorFrame;
        const auto& view = frame.view;
        if (renderer.closing || !state.visibility || !view.frameCount
            || view.surfaceEpoch != state.surfaceEpoch || view.sceneEpoch != state.sceneEpoch || view.viewEpoch != state.viewEpoch
            || view.documentRevision != state.mesh->revision || view.width != state.width || view.height != state.height
            || renderer.completedModelEpoch != state.modelEpoch || renderer.completedModelRequest != state.models
            || renderer.completedPoseRequest != state.skinPose || renderer.completedInstanceRequest != state.instances
            || renderer.completedParticleScene != state.particles || renderer.completedParticleFrame != state.particleFrame
            || renderer.completedVisibilityRequest != state.visibility) return kTimeout;
        if (renderer.skinUploadResult < 0) return renderer.skinUploadResult;
        if (renderer.visibilityUploadResult < 0) return renderer.visibilityUploadResult;
        if (frame.presentation.modelEpoch != state.modelEpoch
            || frame.presentation.presentationRevision != state.visibility->status.presentationRevision) return kTimeout;
        *output = frame;
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
std::int32_t WAR3_RENDER_CALL GetFrameMetrics(War3RendererHandle handle, std::uint64_t afterFrame,
    War3RenderFrameMetricsV2* records, std::uint32_t capacity, War3RenderFrameMetricsPageV2* output) noexcept {
    if (!handle || !output || output->structSize < sizeof(*output)
        || capacity > WAR3_RENDER_FRAME_METRICS_PAGE_LIMIT || (capacity && !records)) return kInvalid;
    try {
        auto& renderer = *static_cast<Renderer*>(handle);
        std::lock_guard lock(renderer.mutex);
        if (renderer.closing) return kTimeout;
        War3RenderFrameMetricsPageV2 page{};
        page.structSize = sizeof(page); page.capacity = WAR3_RENDER_FRAME_METRICS_RING_CAPACITY;
        page.software = renderer.metricsSoftware; page.featureLevel = renderer.metricsFeatureLevel;
        std::copy(renderer.metricsAdapterName.begin(), renderer.metricsAdapterName.end(), page.adapterName);
        if (renderer.metricsCount) {
            page.oldestFrame = renderer.frameMetrics[renderer.metricsFirst].completed.view.frameCount;
            const auto last = (renderer.metricsFirst + renderer.metricsCount - 1) % renderer.frameMetrics.size();
            page.latestFrame = renderer.frameMetrics[last].completed.view.frameCount;
            if (page.oldestFrame > afterFrame) page.lostBeforeCount = page.oldestFrame - afterFrame - 1;
            for (std::size_t i = 0; i < renderer.metricsCount && page.count < capacity; ++i) {
                const auto& metric = renderer.frameMetrics[(renderer.metricsFirst + i) % renderer.frameMetrics.size()];
                if (metric.completed.view.frameCount > afterFrame) records[page.count++] = metric;
            }
        }
        *output = page;
        return 0;
    } catch (...) { return static_cast<std::int32_t>(E_FAIL); }
}
const War3RenderPluginApiV2 api{sizeof(War3RenderPluginApiV2), WAR3_RENDER_PLUGIN_API_V2,
    &Create, &Destroy, &Attach, &Resize, &Submit, &SetCamera, &Frame, &Status, &Capture, &ViewInfo, &SubmitTerrain, &SubmitTerrainMips,
    &CaptureFrame, &SubmitModels, &SetEnvironment, &UpdateModelInstances, &SetOverlayLines,
    &SubmitSkinnedModels, &UpdateSkinMatrices, &GetSkinStatus, &CaptureSkinnedFrame,
    &SubmitParticleModels, &UpdateParticleFrame, &CaptureParticleFrame,
    &GetEditorPresentationTarget, &SubmitEditorVisibility, &CaptureEditorPresentationFrame, &SubmitEditorModelScene, &GetEditorCompletedFrame,
    &SubmitModelSceneLayer, &UpdateModelSceneLayer, &RemoveModelSceneLayer, &GetModelLayersTarget, &CaptureLayeredFrame, &GetFrameMetrics,
    &SubmitEditorInstanceRoster, &GetEditorInstanceRosterResult, &GetEditorRosterCapabilities, &CancelEditorInstanceRoster,
    &GetModelLayerCapabilities, &GetStaticModelSamplerCapabilities,
    &GetTerrainBlightCapabilities, &SubmitTerrainBlightFrame,
    &GetTerrainGridCapabilities, &SubmitTerrainGridFrame, &GetTerrainGridCaptureFacts,
    &GetViewportLightingCapabilities, &SetCameraProjection, &SetSunShadows, &GetSunShadowStatus, &SetTerrainLight,
    &SetPointLights, &GetPointLightStatus, &SetSkyLight, &SetTerrainWater, &SetTerrainWaterFrame};
}
extern "C" WAR3_RENDER_EXPORT const War3RenderPluginApiV2* WAR3_RENDER_CALL
War3MapEditor_GetRenderPluginApiV2(std::uint32_t version) { return version == WAR3_RENDER_PLUGIN_API_V2 ? &api : nullptr; }
// 编辑器设置的显卡（见 RenderAdapterPlugin.h）：本机没有这块卡时记为系统默认并返回 1，不静默冒用。
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3MapEditor_SetRenderAdapterV1(std::uint64_t luid) {
    if (luid) {
        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        const LUID value{static_cast<DWORD>(luid & 0xFFFFFFFFu), static_cast<LONG>(luid >> 32)};
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapterByLuid(value, IID_PPV_ARGS(&adapter)))) {
            renderAdapterLuid.store(0);
            return 1;
        }
    }
    renderAdapterLuid.store(luid);
    return 0;
}
// 预备/凭票提交编辑器更新（见 RenderPreparedUpdatePlugin.h）：只把复制挪到调用线程，检查与结果同 submitEditorVisibility。
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3MapEditor_PrepareEditorUpdateV1(War3RendererHandle handle, const War3RenderEditorVisibilityUpdateV2* input,
    std::uint64_t* ticket) {
    return PrepareEditorUpdate(handle, input, nullptr, ticket);
}
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3MapEditor_PrepareEditorUpdateChangesV1(War3RendererHandle handle, const War3RenderEditorVisibilityUpdateV2* input,
    const War3EditorPoseChangesV1* changes, std::uint64_t* ticket) {
    return PrepareEditorUpdate(handle, input, changes, ticket);
}
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3MapEditor_SubmitPreparedEditorVisibilityV1(War3RendererHandle handle, const War3RenderEditorVisibilityUpdateV2* input,
    std::uint64_t ticket, std::uint32_t* used) {
    return SubmitEditorVisibilityImpl(handle, input, ticket, used);
}
// 截图推迟取像素（见 RenderDeferredCapturePlugin.h）：开关只影响之后的截图调用；后端不支持时返回无效。
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3MapEditor_SetCapturePixelsDeferredV1(War3RendererHandle handle, std::uint32_t enabled) noexcept {
    if (!handle || enabled > 1 || !kDeferredCapture) return kInvalid;
    auto& renderer = *static_cast<Renderer*>(handle);
    std::lock_guard lock(renderer.mutex);
    renderer.deferCapturePixels = enabled != 0;
    return 0;
}
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3MapEditor_CollectDeferredCapturePixelsV1(War3RendererHandle handle, std::uint64_t ticket, void* data,
    std::uint64_t size, std::uint32_t* state) noexcept {
    if (!handle || !ticket || !data || !state) return kInvalid;
    auto& renderer = *static_cast<Renderer*>(handle);
    std::lock_guard lock(renderer.mutex);
    if (renderer.status.result != 0) return renderer.status.result;
    if (renderer.deferredTicket != ticket || renderer.deferredState == 2) { *state = 2; return 0; }
    if (renderer.deferredState == 0) { *state = 0; return 0; }
    if (size < renderer.deferredPixels.size()) return kInvalid;
    std::memcpy(data, renderer.deferredPixels.data(), renderer.deferredPixels.size());
    std::vector<std::uint8_t>().swap(renderer.deferredPixels);
    renderer.deferredState = 2; // 取过即失效
    *state = 1;
    return 0;
}
#ifdef WAR3_RENDER_TEST_FAULTS
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3RenderTest_SetFault(War3RendererHandle handle, std::uint32_t stage) {
    if (!handle || stage > 9) return kInvalid;
    if (stage == 6) static_cast<Renderer*>(handle)->testRosterGateReached.store(false);
    static_cast<Renderer*>(handle)->testFault.store(stage);
    return 0;
}
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3RenderTest_RosterGateReached(War3RendererHandle handle) {
    if (!handle) return kInvalid;
    return static_cast<Renderer*>(handle)->testRosterGateReached.load() ? 1 : 0;
}
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3RenderTest_GetAssetResources(War3RendererHandle handle, std::uint64_t* output, std::uint32_t capacity) {
    if (!handle || !output || capacity < 7) return kInvalid;
    auto& renderer = *static_cast<Renderer*>(handle); std::lock_guard lock(renderer.mutex);
    if (!renderer.completedEditorFrame.view.frameCount) return kTimeout;
    std::copy(renderer.completedAssetResources.begin(), renderer.completedAssetResources.end(), output); return 0;
}
extern "C" WAR3_RENDER_EXPORT std::int32_t WAR3_RENDER_CALL
War3RenderTest_GetTerrainGridResources(War3RendererHandle handle, std::uint64_t* output, std::uint32_t capacity,
    War3RenderTerrainGridCaptureFactsV2* facts) {
    if (!handle || !output || capacity != 16 || !facts || facts->structSize != sizeof(*facts)) return kInvalid;
    auto& renderer = *static_cast<Renderer*>(handle); std::lock_guard lock(renderer.mutex);
    if (!renderer.viewInfo.frameCount) return kTimeout;
    std::copy(renderer.completedTerrainGridResources.begin(), renderer.completedTerrainGridResources.end(), output);
    *facts = renderer.completedTerrainGridTestFacts;
    return 0;
}
#endif
