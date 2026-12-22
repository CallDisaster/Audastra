#include "WorldViewport.h"
#include "WorldViewportToolService.h"
#include "WorldAnimationPlayer.h"
#include "WorldAnimationViewContractChecks.h"
#include "WorldAnimationPlaybackContractChecks.h"
#include "WorldModelPreview.h"
#include "WorldRenderAdapter.h"
#include "War3MapCore/Render/RenderAdapters.h"
#include "../AnimationTestModel.h"
#include "../AnimationParticleContinuityTests.h"
#include "../AnimationParticleVisibilityPreviewTests.h"
#include "../AnimationPreviewFixture.h"
#include "EditorPresentationFixture.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/Render/WarVKLightingPreview.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/Mpq/MpqWriter.h"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QImage>
#include <QJsonArray>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTest>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numbers>
#include <optional>
#include <memory>
#include <string_view>
#include <vector>

using namespace War3Map;
using namespace War3Map::Modules;

namespace {
struct BackendState {
    bool rejectCreate = false;
    int creates = 0, destroys = 0;
    std::vector<void*> attachedWindows; // 每次挂上的窗口句柄
    std::int32_t attachResult = 0, meshResult = 0, resizeResult = 0, statusCallResult = 0, statusResult = 0;
    std::int32_t viewInfoResult = 0, terrainResult = 0;
    bool emptyStatus = false, unterminatedStatus = false;
    EditorPresentationState editor;
    std::uint32_t width = 0, height = 0;
    std::uint64_t revision = 0, frameCount = 0;
    std::uint64_t surfaceEpoch = 1, sceneEpoch = 1, viewEpoch = 1;
    War3RenderCameraV2 camera{sizeof(War3RenderCameraV2), 0, 0, 0, 2048, 0, 0.8f};
    bool rejectCamera = false, rejectModels = false, staleCaptureEpoch = false, staleCaptureScene = false;
    bool staleCaptureCamera = false, timeoutCapture = false, modelUploadFailed = false;
    int captures = 0;
    std::uint32_t modelInstances = 0, updatedModelInstances = 0;
    std::uint64_t skinScene = 0, skinContent = 0, skinUploads = 0, matrixUploads = 0;
    bool staleSkin = false;
    bool redrawOnCompleted = false;
    bool freezeCompletedDraw = false;
    War3RenderParticleStatusV2 particles{sizeof(War3RenderParticleStatusV2)};
    bool staleParticles = false;
    int nextSkinUpdateDelayMs = 0;
    std::uint64_t layersRevision = 1;
    std::vector<War3RenderModelLayerStatusV2> layers;
    int layeredCaptures = 0;
    bool shortLayerWorld = false, shortLayerSkin = false, inactiveLayerSkin = false;
    std::uint32_t staticSamplerFormat = 1, staticSamplerMask = 3, staticSamplerReserved = 0;
    std::int32_t gridCapabilityResult = 0, gridFactsResult = 0;
    int gridFactFault = 0, gridFactReads = 0;
    bool gridCapabilityLostDuringCapture = false, advanceGridFrame = false;
    War3RenderTerrainGridCaptureFactsV2 gridAccepted{sizeof(War3RenderTerrainGridCaptureFactsV2), 1};
    War3RenderViewInfoV2 gridCapturedView{sizeof(War3RenderViewInfoV2)}, gridExpected{sizeof(War3RenderViewInfoV2)};
    std::uint32_t viewportCaps = 0;
    std::uint32_t gridSubmitFormat = 0;
    std::vector<War3RenderEnvironmentV2> environments;
    bool rejectProjection = false;
    std::vector<War3RenderCameraProjectionV2> projections;
    bool rejectSunShadows = false;
    std::vector<War3RenderSunShadowsV2> sunShadows;
    War3RenderSunShadowStatusV2 sunShadowStatus{sizeof(War3RenderSunShadowStatusV2)};
    bool rejectTerrainLight = false;
    std::vector<std::optional<War3RenderTerrainLightV2>> terrainLights; // 空 = 清除
    std::vector<std::optional<War3RenderSkyLightV2>> skyLights;         // 空 = 清除
    struct TerrainWater { War3RenderTerrainWaterV2 values; std::vector<std::vector<std::uint8_t>> levels; };
    bool rejectTerrainWaterFrame = false;
    std::vector<std::optional<TerrainWater>> terrainWaters; // 空 = 清除
    std::vector<std::uint32_t> terrainWaterFrames;
};
BackendState* active = nullptr;

War3RendererHandle WAR3_RENDER_CALL Create(const War3RenderCreateInfoV2* info) {
    if (active->rejectCreate) return nullptr;
    ++active->creates;
    active->width = info->width; active->height = info->height;
    return active;
}
void WAR3_RENDER_CALL Destroy(War3RendererHandle handle) { ++static_cast<BackendState*>(handle)->destroys; }
std::int32_t WAR3_RENDER_CALL Attach(War3RendererHandle handle, void* window) {
    static_cast<BackendState*>(handle)->attachedWindows.push_back(window);
    if (static_cast<BackendState*>(handle)->attachResult) return static_cast<BackendState*>(handle)->attachResult;
    ++static_cast<BackendState*>(handle)->surfaceEpoch;
    return window ? 0 : 1;
}
std::int32_t WAR3_RENDER_CALL Resize(War3RendererHandle handle, std::uint32_t width, std::uint32_t height) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.resizeResult) return state.resizeResult;
    state.width = width; state.height = height; ++state.surfaceEpoch;
    return 0;
}
std::int32_t WAR3_RENDER_CALL Mesh(War3RendererHandle handle, const War3RenderMeshV2* mesh) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.meshResult) return state.meshResult;
    state.revision = mesh->documentRevision; ++state.sceneEpoch;
    return 0;
}
std::int32_t WAR3_RENDER_CALL TerrainScene(War3RendererHandle handle, const War3RenderTerrainSceneV2* scene) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.terrainResult) return state.terrainResult;
    state.revision = scene->documentRevision;
    ++state.sceneEpoch;
    return 0;
}
std::int32_t WAR3_RENDER_CALL TerrainMips(War3RendererHandle handle, const War3RenderTerrainMipSceneV2* scene) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.terrainResult) return state.terrainResult;
    state.revision = scene->documentRevision; ++state.sceneEpoch; return 0;
}
std::int32_t WAR3_RENDER_CALL GridCapabilities(War3RendererHandle handle, War3RenderTerrainGridCapabilitiesV2* output) {
    const auto& state = handle ? *static_cast<BackendState*>(handle) : *active;
    if (state.gridCapabilityResult) return state.gridCapabilityResult;
    *output = {sizeof(*output), 1, 16, 32, 1, 0}; return 0;
}
std::int32_t WAR3_RENDER_CALL GridSubmit(War3RendererHandle handle, const War3RenderTerrainGridFrameV2* frame) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.terrainResult) return state.terrainResult;
    state.revision = frame->groundScene.documentRevision; ++state.sceneEpoch; state.gridSubmitFormat = frame->gridFormat;
    state.gridAccepted = {sizeof(state.gridAccepted), frame->gridFormat, {}, frame->gridVertexCount, frame->baseQuadCount,
        frame->groundScene.vertexCount, frame->blightIndexCount, frame->blightBatchCount, frame->waterQuadCount,
        frame->groundScene.textureCount, (frame->blightIndexCount ? WAR3_RENDER_TERRAIN_GRID_HAS_BLIGHT : 0u)
            | (frame->waterQuadCount ? WAR3_RENDER_TERRAIN_GRID_HAS_WATER : 0u)};
    return 0;
}
std::int32_t WAR3_RENDER_CALL GridCaptureFacts(War3RendererHandle handle, const War3RenderViewInfoV2* expected,
    War3RenderTerrainGridCaptureFactsV2* output) {
    auto& state = *static_cast<BackendState*>(handle); ++state.gridFactReads;
    if (state.gridFactsResult) return state.gridFactsResult;
    state.gridExpected = *expected;
    auto facts = state.gridAccepted; facts.view = state.gridCapturedView;
    switch (state.gridFactFault) {
    case 1: --facts.structSize; break;
    case 2: ++facts.gridFormat; break;
    case 3: ++facts.view.frameCount; break;
    case 4: ++facts.view.sceneEpoch; break;
    case 5: facts.view.viewProjection[0] += 1; break;
    case 6: ++facts.gridVertexCount; break;
    case 7: ++facts.baseQuadCount; break;
    case 8: facts.transitionVertexCount += 4; break;
    case 9: facts.blightIndexCount += 6; break;
    case 10: ++facts.blightBatchCount; break;
    case 11: ++facts.waterQuadCount; break;
    case 12: ++facts.groundTextureCount; break;
    case 13: facts.passBits ^= WAR3_RENDER_TERRAIN_GRID_HAS_WATER; break;
    case 14: ++facts.view.width; break;
    case 15: ++facts.view.documentRevision; break;
    default: break;
    }
    if (state.advanceGridFrame) ++state.frameCount; // 普通后续帧不得覆盖本次captured事实。
    *output = facts; return 0;
}
std::int32_t WAR3_RENDER_CALL Camera(War3RendererHandle handle, const War3RenderCameraV2* camera) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.rejectCamera) return 1;
    state.camera = *camera; ++state.viewEpoch;
    return 0;
}
std::int32_t WAR3_RENDER_CALL ViewportCaps(War3RendererHandle handle, std::uint32_t* flags) {
    *flags = static_cast<BackendState*>(handle)->viewportCaps;
    return 0;
}
std::int32_t WAR3_RENDER_CALL EnvironmentValues(War3RendererHandle handle, const War3RenderEnvironmentV2* values) {
    static_cast<BackendState*>(handle)->environments.push_back(*values);
    return 0;
}
std::int32_t WAR3_RENDER_CALL SunShadows(War3RendererHandle handle, const War3RenderSunShadowsV2* settings) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.rejectSunShadows) return 1;
    state.sunShadows.push_back(*settings);
    return 0;
}
std::int32_t WAR3_RENDER_CALL SunShadowStatus(War3RendererHandle handle, War3RenderSunShadowStatusV2* status) {
    *status = static_cast<BackendState*>(handle)->sunShadowStatus;
    status->structSize = sizeof(*status);
    return 0;
}
std::int32_t WAR3_RENDER_CALL SkyLight(War3RendererHandle handle, const War3RenderSkyLightV2* light) {
    static_cast<BackendState*>(handle)->skyLights.push_back(light ? std::optional<War3RenderSkyLightV2>(*light) : std::nullopt);
    return 0;
}
std::int32_t WAR3_RENDER_CALL TerrainWater(War3RendererHandle handle, const War3RenderTerrainWaterV2* water) {
    auto& state = *static_cast<BackendState*>(handle);
    if (!water) { state.terrainWaters.push_back(std::nullopt); return 0; }
    BackendState::TerrainWater copy{*water, {}};
    for (std::uint32_t i = 0; i < water->frameCount * water->mipCount; ++i) {
        const auto* bytes = static_cast<const std::uint8_t*>(water->frames[i].rgba);
        copy.levels.emplace_back(bytes, bytes + water->frames[i].rgbaByteCount);
    }
    state.terrainWaters.push_back(std::move(copy));
    return 0;
}
std::int32_t WAR3_RENDER_CALL TerrainWaterFrame(War3RendererHandle handle, std::uint32_t frame) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.rejectTerrainWaterFrame) return 1;
    state.terrainWaterFrames.push_back(frame);
    return 0;
}
std::int32_t WAR3_RENDER_CALL TerrainLight(War3RendererHandle handle, const War3RenderTerrainLightV2* light) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.rejectTerrainLight) return 1;
    state.terrainLights.push_back(light ? std::optional<War3RenderTerrainLightV2>(*light) : std::nullopt);
    return 0;
}
std::int32_t WAR3_RENDER_CALL Projection(War3RendererHandle handle, const War3RenderCameraProjectionV2* projection) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.rejectProjection) return 1;
    state.projections.push_back(*projection); ++state.viewEpoch;
    return 0;
}
std::int32_t WAR3_RENDER_CALL ModelScene(War3RendererHandle handle, const War3RenderModelSceneV2* scene) {
    auto& state = *static_cast<BackendState*>(handle);
    if (state.rejectModels) return 1;
    state.modelInstances = scene->instanceCount;
    return 0;
}
std::int32_t WAR3_RENDER_CALL ModelInstances(War3RendererHandle handle,
    const War3RenderModelInstanceV2*, std::uint32_t count) {
    static_cast<BackendState*>(handle)->updatedModelInstances = count;
    return 0;
}
std::int32_t WAR3_RENDER_CALL StaticSamplerCapabilities(War3RendererHandle handle, War3RenderStaticSamplerCapabilitiesV2* output) {
    const auto& state=*static_cast<BackendState*>(handle);
    *output={sizeof(*output),state.staticSamplerFormat,state.staticSamplerMask,state.staticSamplerReserved};
    return 0;
}
void WAR3_RENDER_CALL Frame(War3RendererHandle handle) {
    auto& state = *static_cast<BackendState*>(handle); ++state.frameCount;
    if (!state.freezeCompletedDraw) EditorPresentationFixture<BackendState>::Draw(handle);
}
std::int32_t WAR3_RENDER_CALL Status(War3RendererHandle handle, War3RenderStatusV2* output) {
    const auto& state = *static_cast<BackendState*>(handle);
    output->result = state.statusResult; output->deviceReady = 1; output->width = state.width; output->height = state.height;
    output->frameCount = state.frameCount; output->documentRevision = state.revision;
    constexpr char success[] = "D3D11 WARP / Feature Level 11.0 / model ready";
    constexpr char failure[] = "Model upload failed: previous models retained";
    if (state.emptyStatus) output->message[0] = '\0';
    else if (state.unterminatedStatus) std::memset(output->message, 'x', sizeof(output->message));
    else if (state.modelUploadFailed) std::memcpy(output->message, failure, sizeof(failure));
    else std::memcpy(output->message, success, sizeof(success));
    return state.statusCallResult;
}
std::int32_t WAR3_RENDER_CALL LegacyCapture(War3RendererHandle, void*, std::uint64_t, War3RenderCaptureInfoV2*) { return 1; }
War3RenderViewInfoV2 View(const BackendState& state) {
    War3RenderViewInfoV2 view{sizeof(War3RenderViewInfoV2), state.width, state.height,
        state.frameCount, state.revision, state.surfaceEpoch, state.sceneEpoch, state.viewEpoch, {}};
    view.viewProjection[0] = view.viewProjection[5] = view.viewProjection[10] = view.viewProjection[15] = 1;
    return view;
}
std::int32_t WAR3_RENDER_CALL ViewInfo(War3RendererHandle handle, War3RenderViewInfoV2* output) {
    const auto& state = *static_cast<BackendState*>(handle);
    if (state.viewInfoResult != 0) return state.viewInfoResult;
    *output = View(state);
    return 0;
}
std::int32_t WAR3_RENDER_CALL CaptureFrame(War3RendererHandle handle, void* rgba, std::uint64_t bytes,
    War3RenderCapturedFrameV2* output) {
    auto& state = *static_cast<BackendState*>(handle);
    ++state.captures;
    if (state.timeoutCapture) return 2;
    const auto needed = static_cast<std::uint64_t>(state.width) * state.height * 4;
    if (bytes < needed) return 1;
    std::memset(rgba, 42, static_cast<std::size_t>(needed));
    ++state.frameCount;
    output->structSize = sizeof(*output);
    output->capture = {sizeof(War3RenderCaptureInfoV2), state.width, state.height, state.frameCount, state.revision, 1};
    output->view = View(state);
    if (state.staleCaptureEpoch) ++output->view.viewEpoch;
    if (state.staleCaptureScene) ++output->view.sceneEpoch;
    output->camera = state.camera;
    if (state.staleCaptureCamera) ++output->camera.targetX;
    state.gridCapturedView = output->view;
    if (state.gridCapabilityLostDuringCapture) state.gridCapabilityResult = 1;
    return 0;
}
// 仅验证 UI/服务/同帧回执接线，不把这些填充像素当成 WARP 画面证据。
std::int32_t WAR3_RENDER_CALL SkinScene(War3RendererHandle h, const War3RenderSkinnedModelSceneV2* input) {
    auto& s = *static_cast<BackendState*>(h);
    if (s.rejectModels || !input || !input->initialPose) return 1;
    s.skinScene = input->initialPose->sceneVersion; s.skinContent = input->initialPose->contentVersion;
    ++s.skinUploads; ++s.matrixUploads; ++s.sceneEpoch;
    return 0;
}
std::int32_t WAR3_RENDER_CALL SkinUpdate(War3RendererHandle h, const War3RenderSkinUpdateV2* input) {
    auto& s = *static_cast<BackendState*>(h);
    if (s.rejectModels || input->sceneVersion != s.skinScene || input->contentVersion <= s.skinContent) return 1;
    const auto delay = s.nextSkinUpdateDelayMs; s.nextSkinUpdateDelayMs = 0;
    if (delay) QTest::qSleep(delay); // 一次受控慢提交，覆盖 GUI 预算暂停而非依赖机器速度。
    // 生产 UpdateSkinMatrices 只推进 pose/content 和 request；动态姿势不改变地形 sceneEpoch。
    // 完成帧可以落后 CPU 一个内容版本，但仍属于同一静态视图和拥有的场景。
    s.skinContent = input->contentVersion; ++s.matrixUploads;
    return 0;
}
std::int32_t WAR3_RENDER_CALL SkinStatus(War3RendererHandle h, War3RenderSkinStatusV2* out) {
    const auto& s = *static_cast<BackendState*>(h);
    *out = {sizeof(*out), 0, s.skinScene ? 1u : 0u, 0, s.frameCount,
        s.skinScene, s.skinContent, s.skinUploads, s.matrixUploads};
    return 0;
}
std::int32_t WAR3_RENDER_CALL SkinCapture(War3RendererHandle h, void* rgba, std::uint64_t bytes,
    War3RenderSkinnedCapturedFrameV2* out) {
    const auto code = CaptureFrame(h, rgba, bytes, &out->frame);
    if (code) return code;
    out->structSize = sizeof(*out);
    (void)SkinStatus(h, &out->skin);
    if (static_cast<BackendState*>(h)->staleSkin) ++out->skin.contentVersion;
    return 0;
}
std::int32_t WAR3_RENDER_CALL ParticleScene(War3RendererHandle h, const War3RenderParticleSceneV2* input) {
    if (SkinScene(h,input->models)) return 1;
    auto& p=static_cast<BackendState*>(h)->particles; const auto& f=*input->initialFrame;
    p={sizeof(p),f.vertexCount,f.drawCount,0,f.sceneVersion,f.contentVersion,input->textureCount?1u:0u,1}; return 0;
}
std::int32_t WAR3_RENDER_CALL ParticleUpdate(War3RendererHandle h, const War3RenderParticleUpdateV2* input) {
    if (SkinUpdate(h,input->modelPose)) return 1;
    auto& p=static_cast<BackendState*>(h)->particles;
    p.vertexCount=input->vertexCount; p.drawCount=input->drawCount; p.contentVersion=input->contentVersion;
    ++p.dynamicUploadCount; return 0;
}
std::int32_t WAR3_RENDER_CALL ParticleCapture(War3RendererHandle h, void* rgba, std::uint64_t bytes,
    War3RenderParticleCapturedFrameV2* out) {
    if (SkinCapture(h,rgba,bytes,&out->models)) return 1;
    const auto& s=*static_cast<BackendState*>(h); out->structSize=sizeof(*out); out->particles=s.particles;
    if (s.staleParticles) ++out->particles.contentVersion;
    return 0;
}
std::int32_t WAR3_RENDER_CALL LayersTarget(War3RendererHandle h, War3RenderModelLayersTargetV2* out) {
    const auto& s = *static_cast<BackendState*>(h);
    *out = {sizeof(*out), static_cast<std::uint32_t>(s.layers.size()), s.editor.target.modelEpoch, s.layersRevision};
    return 0;
}
std::int32_t WAR3_RENDER_CALL SubmitLayer(War3RendererHandle h, const War3RenderModelSceneLayerV2* in) {
    auto& s = *static_cast<BackendState*>(h);
    const auto* pose = in->models ? in->models->initialPose : in->particles->models->initialPose;
    War3RenderModelLayerStatusV2 layer{};
    layer.structSize = sizeof(layer); layer.layerId = in->layerId;
    layer.parentModelEpoch = in->parentModelEpoch; layer.revision = in->revision;
    layer.skin = {sizeof(layer.skin), 0, 1, 0, 0, pose->sceneVersion, pose->contentVersion, 1, 1};
    s.layers.push_back(layer); ++s.layersRevision; return 0;
}
std::int32_t WAR3_RENDER_CALL UpdateLayer(War3RendererHandle, const War3RenderModelLayerUpdateV2*) { return 1; }
std::int32_t WAR3_RENDER_CALL RemoveLayer(War3RendererHandle, std::uint64_t, std::uint64_t, std::uint64_t) { return 1; }
std::int32_t WAR3_RENDER_CALL CaptureLayers(War3RendererHandle h, std::uint64_t revision,
    void* rgba, std::uint64_t bytes, War3RenderLayeredCapturedFrameV2* out) {
    auto& s = *static_cast<BackendState*>(h); ++s.layeredCaptures;
    if (revision != s.layersRevision) return 2;
    out->structSize = sizeof(*out); out->layerCount = static_cast<std::uint32_t>(s.layers.size());
    out->layersRevision = revision; out->world.structSize = sizeof(out->world);
    const auto result = s.editor.api ? EditorPresentationFixture<BackendState>::Capture(h,
        s.editor.target.modelEpoch, s.editor.presentation.presentationRevision, rgba, bytes, &out->world)
        : CaptureFrame(h, rgba, bytes, &out->world.frame);
    if (result) return result;
    for (std::size_t i = 0; i < s.layers.size(); ++i) {
        out->layers[i] = s.layers[i]; out->layers[i].skin.frameCount = out->world.frame.capture.frameCount;
        if (s.shortLayerSkin) out->layers[i].skin.structSize = 4;
        if (s.inactiveLayerSkin) out->layers[i].skin.active = 0;
    }
    if (s.shortLayerWorld) out->world.structSize = 4;
    return 0;
}
void EnableLayers(War3RenderPluginApiV2& api) {
    api.submitModelSceneLayer = SubmitLayer; api.updateModelSceneLayer = UpdateLayer;
    api.removeModelSceneLayer = RemoveLayer; api.getModelLayersTarget = LayersTarget;
    api.captureLayeredFrameRgba = CaptureLayers;
}
const War3RenderPluginApiV2 backend{sizeof(War3RenderPluginApiV2), WAR3_RENDER_PLUGIN_API_V2,
    Create, Destroy, Attach, Resize, Mesh, Camera, Frame, Status, LegacyCapture, ViewInfo,
    nullptr, nullptr, CaptureFrame};

bool Bind(WorldViewport& viewport, std::uint64_t revision) {
    const std::vector<War3RenderVertexV2> vertices{{-64, -64, 0, 1, 1, 1}, {64, -64, 0, 1, 1, 1},
        {-64, 64, 0, 1, 1, 1}, {64, 64, 0, 1, 1, 1}};
    return viewport.SetMesh(vertices, {0, 1, 2, 1, 3, 2}, revision);
}

// 3×2 顶点、两格（第一格隐藏底面）带水的共享 grid 地形；地表颜色不含烘焙光照。
struct GridFixture {
    std::shared_ptr<MapData::TerrainGridSnapshot> terrain;
    std::vector<War3RenderVertexV2> heights;
    std::shared_ptr<const Render::TerrainGroundMesh> ground;
};
const std::vector<std::uint32_t> kGridFixtureIndices{0, 1, 3, 1, 4, 3, 1, 2, 4, 2, 5, 4};
GridFixture MakeGridFixture(bool lit = false) {
    GridFixture fixture;
    auto terrain = std::make_shared<MapData::TerrainGridSnapshot>();
    terrain->header.width = 3; terrain->header.height = 2; terrain->header.offset = {-64, -64};
    terrain->header.groundTilesets = {"Ldrt"}; terrain->minimum = {-64, -64, 0}; terrain->maximum = {192, 64, 0};
    for (std::uint32_t y = 0; y < 2; ++y) for (std::uint32_t x = 0; x < 3; ++x) {
        MapData::TerrainVertex vertex; vertex.cliffAndLayerRaw = 2; vertex.textureAndFlagsRaw = 0x60;
        vertex.position = {-64 + static_cast<float>(x) * 128, -64 + static_cast<float>(y) * 128, 0}; vertex.waterBaseHeight = 40;
        terrain->vertices.push_back(vertex); fixture.heights.push_back({vertex.position[0], vertex.position[1], 0, 1, 1, 1});
    }
    terrain->tiles = {{{0, 1, 3, 4}}, {{1, 2, 4, 5}}};
    const auto atlas = [](std::uint32_t columns) {
        auto value = std::make_shared<Render::TerrainAtlasSnapshot>(); value->columns = columns;
        value->sourceWidth = value->image.width = columns; value->sourceHeight = value->image.height = 4;
        value->image.rgba.assign(columns * 4 * 4, std::byte{255});
        for (std::uint32_t y = 0; y < 4; ++y) for (std::uint32_t x = 0; x < columns; ++x) value->cells.push_back({x, y, x, y, 1, 1});
        return value;
    };
    const std::vector<std::shared_ptr<const Render::TerrainAtlasSnapshot>> atlases{atlas(4)};
    const std::vector<std::uint8_t> hidden{1, 0};
    Render::TerrainWaterStyle water{0, {30, 60, 90, 100}, {80, 110, 150, 200}, {20, 40, 70, 180}, {10, 30, 60, 240}};
    const auto built = Render::BuildTerrainGroundMesh(*terrain, atlases, {}, Render::TerrainLighting{lit}, &water, hidden, atlas(8), {},
        Render::TerrainGroundBudgetPolicy::PreserveBasePreview, Render::TerrainGroundBlightPolicy::SharedBase,
        Render::TerrainGroundRepresentation::SharedGrid);
    fixture.terrain = std::move(terrain);
    if (built.Succeeded() && built.value) fixture.ground = std::make_shared<const Render::TerrainGroundMesh>(*built.value);
    return fixture;
}
} // namespace

namespace War3Map::Modules {
// 只验证旁路历史的拥有权/预算；不创建模型回执，也不向生产接口开放可写帧。
class WorldViewportPickHistoryTestAccess final {
public:
    static void Append(WorldViewport& viewport, const std::shared_ptr<const Render::AnimationFrame>& frame) {
        if (!viewport.animationScene_) viewport.animationScene_ = std::make_shared<Render::AnimatedModelScene>();
        viewport.animationFrame_ = frame;
        viewport.editorPresentationTarget_.emplace();
        viewport.editorPresentationTarget_->sceneVersion = frame->sceneVersion;
        viewport.editorPresentationTarget_->contentVersion = frame->contentVersion;
        viewport.editorPresentationRevision_ = 1;
        viewport.RetainAnimationPickFrame();
    }
    static std::size_t Count(const WorldViewport& viewport) { return viewport.animationPickHistory_.size(); }
    static std::size_t Bytes(const WorldViewport& viewport) {
        std::size_t total = 0;
        for (const auto& retained : viewport.animationPickHistory_) total += retained.ownedBytes;
        return total;
    }
    static std::size_t LastBytes(const WorldViewport& viewport) { return viewport.animationPickHistory_.back().ownedBytes; }
    static void SetBudget(WorldViewport& viewport, std::uint64_t bytes) { viewport.animationPickHistoryBudget_ = bytes; }
    static std::shared_ptr<const Render::AnimationFrame> Borrow(const WorldViewport& viewport, std::size_t index) {
        return viewport.animationPickHistory_.at(index).frame;
    }
    static std::weak_ptr<const Render::AnimationFrame> Observe(const WorldViewport& viewport, std::size_t index) {
        return viewport.animationPickHistory_.at(index).frame;
    }
    // 与点选同一入口取实际完成帧，持有期间等同一次点选正在读它。
    static std::shared_ptr<const Render::AnimationFrame> HoldPickFrame(const WorldViewport& viewport) {
        const auto completed = viewport.ReadCompletedModelPickFrame();
        return completed.Succeeded() ? completed.value->frame : nullptr;
    }
    static void ClearLegacyHeightStorage(WorldViewport& viewport) {
        viewport.vertices_.clear(); viewport.indices_.clear();
    }
};
} // namespace War3Map::Modules

class WorldViewportTests : public QObject {
    Q_OBJECT
private slots:
    // 后台接收准备每帧都与整份扫描逐项比对；全部用例跑完须核对过且没有不一致。
    void initTestCase() { WorldViewport::SetAcceptPreparationCheckInterval(1); }
    void cleanupTestCase() {
        const auto counts = WorldViewport::AcceptPreparationChecks();
        QVERIFY(counts.checks > 0); QCOMPARE(counts.mismatches, std::uint64_t{0});
    }
    void RestartRendererUsesFreshNativeWindow();
    void BlockedBackendKeepsFirstReason();
    void PluginFailuresPreserveOperationAndBoundedRawStatus_data();
    void PluginFailuresPreserveOperationAndBoundedRawStatus();
    void OptionalCapabilitiesAndPhysicalLimitDoNotEmitPluginFailure();
    void GroundSubmissionReportsReasonAndPreservesPreviousMesh();
    void UnsupportedCliffSamplerKeepsPairedGroundAndModels();
    void CaptureViewPendingKeepsStaleResultWithoutProgramFailure_data();
    void CaptureViewPendingKeepsStaleResultWithoutProgramFailure();
    void CameraAndCompletedFrameStayBound();
    void GameProjectionFollowsSettingDistanceAndLink();
    void WarVKPreviewNearPlaneFollowsDistance();
    void SunShadowsCarryGroundHintAndFollowCapability();
    void TerrainLightFollowsCapabilityAndSkipsRepeats();
    void SkyLightYieldsToTheLightingOverride();
    void TerrainWaterPlaysAndFollowsTheGroundLighting();
    void ViewportServiceFreezesCompletedFrameAndRejectsReplacedContext();
    void CaptureRejectsUnsupportedStaleAndBudget();
    void GridCaptureBindsActualCountsAndRejectsStaleFacts();
    void WarVKLightingUsesUnlitGridAndOverridesOnlyLight();
    void LayeredCaptureBindsAdditionalLayersAndRejectsMalformedReceipts_data();
    void LayeredCaptureBindsAdditionalLayersAndRejectsMalformedReceipts();
    void ModelOnlyCompletedFrameKeepsSceneAndCameraBinding();
    void RejectedModelSceneKeepsCpuSceneAndSelection();
    void AnimationPauseStepAndCaptureStayBound();
    void EffectBudgetFollowsCompletedFramesWhilePlaying();
    void AnimationPickHistorySharesAcceptedFrames();
    void AnimationPickHistoryChargesWholeSharedFrames();
    void RenderAdapterPreferenceFindsKeysNamesAndOverride();
    void ModelPreviewUsesGameOrderAndSubmitsMotion();
    void ModelPreviewParticleGameOrderStaysStrictAboutInvalidData();
    void ModelPreviewRealSequences();
};

void WorldViewportTests::RestartRendererUsesFreshNativeWindow() {
    // 运行时重启（world.renderer.restart）：销毁渲染器、换一个新的原生窗口、重建并重交场景（渲染会话 12-09）。
    BackendState state; active = &state;
    WorldViewport viewport(nullptr, &backend);
    QSignalSpy created(&viewport, &WorldViewport::RendererCreated);
    viewport.resize(320, 240);
    QVERIFY(Bind(viewport, 17));
    viewport.show();
    QTRY_COMPARE(created.size(), 1);
    QCOMPARE(state.creates, 1);
    QCOMPARE(state.attachedWindows.size(), std::size_t{1});
    QVERIFY(WorldViewport::AnyRendererActive());
    const auto firstWindow = state.attachedWindows.front();
    const auto sceneBefore = state.sceneEpoch;
    QVERIFY(viewport.RestartRenderer());
    // 旧渲染器当场销毁；新渲染器在重新显示时当场建好，或在下一轮事件循环建好。
    QCOMPARE(state.destroys, 1);
    QTRY_COMPARE(created.size(), 2);
    QCOMPARE(state.destroys, 1);
    QCOMPARE(state.creates, 2);
    QCOMPARE(state.attachedWindows.size(), std::size_t{2});
    QVERIFY(state.attachedWindows.back() != firstWindow);
    QCOMPARE(state.attachedWindows.back(), reinterpret_cast<void*>(viewport.winId()));
    QVERIFY(state.sceneEpoch > sceneBefore);
    QCOMPARE(state.revision, std::uint64_t{17});
    QVERIFY(viewport.RendererReady());
    // 所有视口一起重启。
    QCOMPARE(WorldViewport::RestartAll(), 1);
    QTRY_COMPARE(created.size(), 3);
    QCOMPARE(state.destroys, 2);
    QVERIFY(state.attachedWindows.back() != state.attachedWindows[1]);
}

void WorldViewportTests::BlockedBackendKeepsFirstReason() {
    // 本进程里出过问题的后端只记第一次的原因；没出过问题的不受影响。只用 Vulkan，本测试进程里不建真后端。
    QVERIFY(!RenderBackendBlockedThisProcess(RenderBackend::D3D11));
    BlockRenderBackendThisProcess(RenderBackend::Vulkan, QStringLiteral("first"));
    BlockRenderBackendThisProcess(RenderBackend::Vulkan, QStringLiteral("second"));
    QCOMPARE(RenderBackendBlockedThisProcess(RenderBackend::Vulkan).value_or(QString()), QStringLiteral("first"));
    QVERIFY(!RenderBackendBlockedThisProcess(RenderBackend::D3D11));
    QVERIFY(!RenderBackendOverridden());
}

void WorldViewportTests::PluginFailuresPreserveOperationAndBoundedRawStatus_data() {
    QTest::addColumn<QString>("operation");
    QTest::addColumn<bool>("specificMessage");
    for (const auto* operation : {"createRenderer", "attachNativeWindow", "submitMesh", "getStatus", "resize", "setCamera"})
        QTest::newRow(operation) << QString::fromLatin1(operation) << false;
    QTest::newRow("bounded-unterminated-message") << QStringLiteral("getStatus") << true;
}

void WorldViewportTests::PluginFailuresPreserveOperationAndBoundedRawStatus() {
    QFETCH(QString, operation);
    QFETCH(bool, specificMessage);
    BackendState state; active = &state;
    state.emptyStatus = !specificMessage;
    state.unterminatedStatus = specificMessage;
    if (operation == QStringLiteral("createRenderer")) state.rejectCreate = true;
    if (operation == QStringLiteral("attachNativeWindow")) state.attachResult = -11;
    if (operation == QStringLiteral("submitMesh")) state.meshResult = -12;
    if (operation == QStringLiteral("getStatus")) { state.statusCallResult = -13; state.statusResult = -14; }
    WorldViewport viewport(nullptr, &backend);
    QSignalSpy failures(&viewport, &WorldViewport::PluginFailed);
    viewport.resize(320, 240);
    QVERIFY(Bind(viewport, 17));
    viewport.show(); QApplication::processEvents();
    if (operation == QStringLiteral("resize")) {
        state.resizeResult = -15;
        viewport.resize(400, 260); QApplication::processEvents();
    }
    if (operation == QStringLiteral("setCamera")) {
        state.rejectCamera = true;
        auto camera = viewport.Camera(); camera.targetX = 30;
        QVERIFY(!viewport.SetCamera(camera, 17).Succeeded());
    }
    QVERIFY(!failures.isEmpty());
    bool found = false;
    for (const auto& signal : failures) {
        const auto failure = qvariant_cast<RenderPluginFailure>(signal[0]);
        if (failure.operation != operation) continue;
        found = true;
        QCOMPARE(failure.result, operation == QStringLiteral("createRenderer") ? -1
            : operation == QStringLiteral("attachNativeWindow") ? -11
            : operation == QStringLiteral("submitMesh") ? -12
            : operation == QStringLiteral("getStatus") ? -13
            : operation == QStringLiteral("resize") ? -15 : 1);
        QCOMPARE(failure.statusAvailable, operation != QStringLiteral("createRenderer"));
        if (operation == QStringLiteral("getStatus")) {
            QCOMPARE(failure.statusCallResult, -13);
            QCOMPARE(failure.statusResult, -14);
        }
        if (specificMessage) QCOMPARE(failure.message.size(), qsizetype{sizeof(War3RenderStatusV2{}.message)});
        else QVERIFY(failure.message.isEmpty());
    }
    QVERIFY(found);
}

void WorldViewportTests::OptionalCapabilitiesAndPhysicalLimitDoNotEmitPluginFailure() {
    BackendState state; active = &state;
    auto unsupported = backend;
    unsupported.setEnvironment = nullptr;
    // 子窗口不受窗口管理器对顶层窗口按屏幕尺寸的限制，物理上限检查与测试机显示器无关。
    QWidget host; host.resize(320, 240);
    WorldViewport viewport(&host, &unsupported);
    QSignalSpy failures(&viewport, &WorldViewport::PluginFailed);
    viewport.resize(5000, 200); QVERIFY(Bind(viewport, 17));
    host.show(); QApplication::processEvents();
    QVERIFY(viewport.isVisible() && viewport.width() == 5000);
    QVERIFY(!viewport.RendererReady());
    QCOMPARE(failures.count(), 0);
    viewport.resize(320, 240); QApplication::processEvents();
    QVERIFY(viewport.RendererReady());
    QVERIFY(!viewport.SetEnvironment(std::make_shared<Render::SceneEnvironment>()));
    QCOMPARE(failures.count(), 0);
}

void WorldViewportTests::GroundSubmissionReportsReasonAndPreservesPreviousMesh() {
    BackendState state; active = &state;
    auto api = backend;
    api.submitTerrainScene = TerrainScene;
    WorldViewport viewport(nullptr, &api);
    viewport.resize(320, 240);
    auto terrain = std::make_shared<MapData::TerrainGridSnapshot>();
    terrain->header.width = terrain->header.height = 2;
    terrain->header.offset = {-64, -64};
    terrain->header.groundTilesets = {"Ldrt"};
    terrain->minimum = {-64, -64, 0}; terrain->maximum = {64, 64, 0};
    terrain->vertices.resize(4); terrain->tiles.push_back({{0, 1, 2, 3}});
    for (std::size_t i = 0; i < 4; ++i)
        terrain->vertices[i].position = {i & 1 ? 64.0f : -64.0f, i & 2 ? 64.0f : -64.0f, 0};
    const std::array<std::shared_ptr<const Render::TerrainAtlasSnapshot>, 1> missingAtlas{};
    auto built = Render::BuildTerrainGroundMesh(*terrain, missingAtlas);
    QVERIFY(built.Succeeded());
    auto ground = std::make_shared<Render::TerrainGroundMesh>(std::move(*built.value));
    QVERIFY(!viewport.SetGroundMesh(ground));
    QCOMPARE(viewport.LastGroundFailure().diagnostics.front().code, std::string("WORLD_GROUND_SOURCE"));
    QVERIFY(Bind(viewport, 17));
    QVERIFY(viewport.LastGroundFailure().diagnostics.empty());
    QVERIFY(viewport.SetPickingTerrain(terrain, 1, 17));
    viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.RendererReady());
    QVERIFY(viewport.SetGroundMesh(ground));

    auto changed = std::make_shared<Render::TerrainGroundMesh>(*ground);
    changed->vertices.front().x += 1;
    const auto acceptedEpoch = state.sceneEpoch;
    QVERIFY(!viewport.SetGroundMesh(changed));
    QVERIFY(viewport.HasGroundMesh());
    QCOMPARE(state.sceneEpoch, acceptedEpoch);
    QCOMPARE(viewport.LastGroundFailure().diagnostics.front().code, std::string("WORLD_GROUND_POSITION"));
    const auto rows = viewport.BackendDiagnosticSnapshot().value("ground_failure").toArray();
    QCOMPARE(rows.size(), qsizetype{1});
    QCOMPARE(rows.first().toObject().value("code").toString(), QStringLiteral("WORLD_GROUND_POSITION"));

    state.terrainResult = -20;
    QVERIFY(!viewport.SetGroundMesh(ground));
    QVERIFY(viewport.HasGroundMesh());
    QCOMPARE(state.sceneEpoch, acceptedEpoch);
    QCOMPARE(viewport.LastGroundFailure().diagnostics.front().code, std::string("WORLD_GROUND_PLUGIN_REJECTED"));
    state.terrainResult = 0;
    QVERIFY(viewport.SetGroundMesh(ground));
    QVERIFY(viewport.LastGroundFailure().diagnostics.empty());

    // 三个原格只隐藏中间格：后一个可见格必须仍绑定原 tile 2；这里只验来源/提交，不代替动态点击验收。
    auto wide = std::make_shared<MapData::TerrainGridSnapshot>();
    wide->header.width = 4; wide->header.height = 2; wide->header.offset = {-64, -64};
    wide->header.groundTilesets = {"Ldrt"};
    wide->minimum = {-64, -64, 0}; wide->maximum = {320, 64, 0};
    std::vector<War3RenderVertexV2> sourceVertices;
    std::vector<std::uint32_t> sourceIndices;
    for (std::uint32_t y = 0; y < 2; ++y) for (std::uint32_t x = 0; x < 4; ++x) {
        MapData::TerrainVertex vertex;
        vertex.cliffAndLayerRaw = 2;
        vertex.position = {-64.0f + static_cast<float>(x) * 128.0f, -64.0f + static_cast<float>(y) * 128.0f, 0};
        wide->vertices.push_back(vertex);
        sourceVertices.push_back({vertex.position[0], vertex.position[1], 0, 1, 1, 1});
    }
    for (std::uint32_t tile = 0; tile < 3; ++tile) {
        wide->tiles.push_back({{tile, tile + 1, tile + 4, tile + 5}});
        for (const auto index : {tile, tile + 1, tile + 4, tile + 1, tile + 5, tile + 4}) sourceIndices.push_back(index);
    }
    QVERIFY(viewport.SetMesh(sourceVertices, sourceIndices, 18));
    QVERIFY(viewport.SetPickingTerrain(wide, 1, 18));
    const std::array<std::uint8_t, 3> covered{0, 1, 0};
    auto compactResult = Render::BuildTerrainGroundMesh(*wide, missingAtlas, {}, {}, nullptr, covered);
    QVERIFY(compactResult.Succeeded());
    auto compact = std::make_shared<Render::TerrainGroundMesh>(std::move(*compactResult.value));
    QVERIFY(compact->baseTiles == std::vector<std::uint32_t>({0, 2}));
    QVERIFY(viewport.SetGroundMesh(compact));
    const auto compactEpoch = state.sceneEpoch;
    const auto rejectCompact = [&](std::shared_ptr<Render::TerrainGroundMesh> candidate, const char* code) {
        QVERIFY(!viewport.SetGroundMesh(std::move(candidate)));
        QVERIFY(viewport.HasGroundMesh());
        QCOMPARE(state.sceneEpoch, compactEpoch);
        QCOMPARE(viewport.LastGroundFailure().diagnostics.front().code, std::string(code));
    };
    const std::vector<std::vector<std::uint32_t>> badMaps{{0}, {0, 0}, {2, 0}, {0, 1}, {0, 99}};
    for (const auto& badMap : badMaps) {
        auto candidate = std::make_shared<Render::TerrainGroundMesh>(*compact);
        candidate->baseTiles = badMap;
        rejectCompact(candidate, "WORLD_GROUND_BASE_LAYOUT");
    }
    auto candidate = std::make_shared<Render::TerrainGroundMesh>(*compact);
    candidate->hiddenTiles[1] = 2;
    rejectCompact(candidate, "WORLD_GROUND_HIDDEN_COUNT");
    candidate = std::make_shared<Render::TerrainGroundMesh>(*compact);
    ++candidate->hiddenTileCount;
    rejectCompact(candidate, "WORLD_GROUND_HIDDEN_COUNT");
    candidate = std::make_shared<Render::TerrainGroundMesh>(*compact);
    candidate->vertices[4].x = candidate->vertices[0].x;
    rejectCompact(candidate, "WORLD_GROUND_POSITION");
    candidate = std::make_shared<Render::TerrainGroundMesh>(*compact);
    std::copy_n(candidate->indices.begin(), 6, candidate->indices.begin() + 6);
    rejectCompact(candidate, "WORLD_GROUND_FACE_LAYOUT");
    QVERIFY(viewport.SetGroundMesh(compact));
    QVERIFY(viewport.LastGroundFailure().diagnostics.empty());
}

void WorldViewportTests::UnsupportedCliffSamplerKeepsPairedGroundAndModels() {
    BackendState state; active=&state;
    auto api=backend; api.submitTerrainScene=TerrainScene; api.submitModelScene=ModelScene;
    WorldViewport viewport(nullptr,&api);
    viewport.resize(320,240); QVERIFY(Bind(viewport,17)); viewport.show(); QApplication::processEvents();
    auto original=std::make_shared<Render::WorldModelScene>(); original->instances.resize(1);
    QVERIFY(viewport.SetModelScene(original));
    const auto oldEpoch=state.sceneEpoch; const auto oldRevision=state.revision;
    auto ground=std::make_shared<Render::TerrainGroundMesh>();
    Render::BakedModelMesh cliff; cliff.samplerFlags=0;
    const auto rejectPair=[&] {
        QVERIFY(!viewport.ReplaceTerrainPresentation({}, {}, {}, 1, ground,18,std::span(&cliff,1)));
        QCOMPARE(viewport.LastGroundFailure().diagnostics.front().code,std::string("WORLD_STATIC_SAMPLER_UNSUPPORTED"));
        QCOMPARE(state.sceneEpoch,oldEpoch); QCOMPARE(state.revision,oldRevision);
        QCOMPARE(state.modelInstances,std::uint32_t(1)); QVERIFY(viewport.HasModelScene());
    };
    rejectPair(); // 缺getter。
    api.getStaticModelSamplerCapabilities=StaticSamplerCapabilities;
    api.structSize=offsetof(War3RenderPluginApiV2,getStaticModelSamplerCapabilities); rejectPair();
    api.structSize=sizeof(api);
    state.staticSamplerFormat=0; rejectPair(); state.staticSamplerFormat=1;
    state.staticSamplerMask=1; rejectPair(); state.staticSamplerMask=3;
    state.staticSamplerReserved=1; rejectPair(); state.staticSamplerReserved=0;
    QVERIFY(viewport.CheckCliffSamplerSupport(std::span(&cliff,1),false).Succeeded());
    QVERIFY(!viewport.CheckCliffSamplerSupport(std::span(&cliff,1),true).Succeeded()); // 静态能力不能冒充skin/material-state能力。
    auto candidate=std::make_shared<Render::WorldModelScene>(); candidate->instances.resize(2);
    candidate->layers.resize(1); candidate->layerSamplerFlags={0};
    api.getStaticModelSamplerCapabilities=nullptr;
    QVERIFY(!viewport.SetModelScene(candidate)); QCOMPARE(state.modelInstances,std::uint32_t(1));
    api.getStaticModelSamplerCapabilities=StaticSamplerCapabilities;
    QVERIFY(viewport.SetModelScene(candidate)); QCOMPARE(state.modelInstances,std::uint32_t(2));
    cliff.samplerFlags=3; api.getStaticModelSamplerCapabilities=nullptr;
    QVERIFY(viewport.CheckCliffSamplerSupport(std::span(&cliff,1),false).Succeeded());
}

void WorldViewportTests::CaptureViewPendingKeepsStaleResultWithoutProgramFailure_data() {
    QTest::addColumn<int>("viewResult");
    QTest::addColumn<bool>("captured");
    QTest::addColumn<bool>("programFailure");
    QTest::newRow("pending-view-after-readback") << 2 << false << false;
    QTest::newRow("real-view-failure-after-readback") << -19 << false << true;
    QTest::newRow("matching-completed-view") << 0 << true << false;
}

void WorldViewportTests::CaptureViewPendingKeepsStaleResultWithoutProgramFailure() {
    QFETCH(int, viewResult);
    QFETCH(bool, captured);
    QFETCH(bool, programFailure);
    BackendState state; active = &state; // 状态接口仍给真实 stub 的旧成功状态串。
    WorldViewport viewport(nullptr, &backend);
    viewport.resize(320, 240); QVERIFY(Bind(viewport, 17));
    viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.RendererReady());
    QSignalSpy failures(&viewport, &WorldViewport::PluginFailed);
    state.viewInfoResult = viewResult;
    const auto result = viewport.CaptureCompletedFrame(17);
    QCOMPARE(result.Succeeded(), captured);
    QCOMPARE(state.captures, 1); // 确实在完整图像读回之后进入最后的 getViewInfo 复核。
    if (!captured) QCOMPARE(result.diagnostics.front().code, std::string("WORLD_CAPTURE_FRAME_STALE"));
    QCOMPARE(failures.count(), programFailure ? 1 : 0);
    if (programFailure) {
        const auto failure = qvariant_cast<RenderPluginFailure>(failures.front()[0]);
        QCOMPARE(failure.operation, QStringLiteral("getViewInfo"));
        QCOMPARE(failure.result, viewResult);
        QVERIFY(failure.message.startsWith(QStringLiteral("D3D11 WARP / Feature Level 11.0 / ")));
    }
}

void WorldViewportTests::AnimationPickHistorySharesAcceptedFrames() {
    using History = WorldViewportPickHistoryTestAccess;
    BackendState state; active = &state;
    WorldViewport viewport(nullptr, &backend);
    // 已发布的帧不可变：历史直接持有同一帧，不复制；至多三帧，同身份不重复。
    std::vector<std::weak_ptr<const Render::AnimationFrame>> published;
    const auto append = [&](std::uint64_t version) {
        auto frame = std::make_shared<Render::AnimationFrame>();
        frame->sceneVersion = 7; frame->documentRevision = 11; frame->contentVersion = version;
        frame->states.resize(8); frame->poses.resize(8); frame->states[0].elapsedMs = version;
        published.push_back(frame);
        History::Append(viewport, std::move(frame));
    };
    append(1);
    QCOMPARE(History::Count(viewport), std::size_t{1});
    QCOMPARE(History::Borrow(viewport, 0).get(), published[0].lock().get());
    for (std::uint64_t version = 2; version <= 4; ++version) append(version);
    QCOMPARE(History::Count(viewport), std::size_t{3});
    QCOMPARE(History::Borrow(viewport, 0)->contentVersion, std::uint64_t{2});
    QCOMPARE(History::Borrow(viewport, 2).get(), viewport.AnimationTarget().get()); // 最新一帧就是当前绘制帧。
    QThreadPool::globalInstance()->waitForDone();
    QVERIFY(published[0].expired()); // 挤出的帧没有其他持有者时在后台释放，不进备用池。

    const auto borrowed = History::Borrow(viewport, 0); // 实际点选的 const 借用尚未归还。
    append(5);
    QCOMPARE(History::Count(viewport), std::size_t{3});
    QCOMPARE(History::Borrow(viewport, 0)->contentVersion, std::uint64_t{3});
    QCOMPARE(borrowed->contentVersion, std::uint64_t{2}); // 借出的帧不受淘汰影响。
    QCOMPARE(borrowed->states[0].elapsedMs, std::uint64_t{2});
    append(5); QCOMPARE(History::Count(viewport), std::size_t{3}); // 同身份不添加重复历史。
    QCOMPARE(History::Borrow(viewport, 2).get(), published[4].lock().get());
    viewport.InvalidateAnimationPicking();
    QCOMPARE(History::Count(viewport), std::size_t{0});
    QThreadPool::globalInstance()->waitForDone();
    QVERIFY(published[2].expired()); // 没有脱离失效机制的备用池。
    append(6); QCOMPARE(History::Count(viewport), std::size_t{0});
    QCOMPARE(borrowed->contentVersion, std::uint64_t{2}); // 失效不改已借出的帧。
}

void WorldViewportTests::AnimationPickHistoryChargesWholeSharedFrames() {
    using History = WorldViewportPickHistoryTestAccess;
    constexpr std::size_t mib = 1024 * 1024, budget = 64 * mib;
    BackendState state; active = &state;
    WorldViewport viewport(nullptr, &backend);
    History::SetBudget(viewport, budget);
    const auto make = [](std::uint64_t version, std::size_t groupBytes) {
        auto frame = std::make_shared<Render::AnimationFrame>();
        frame->sceneVersion = 7; frame->documentRevision = 11; frame->contentVersion = version;
        frame->groups.resize(groupBytes / sizeof(War3RenderGroupMatrixV2));
        frame->particleVertices.resize(1024); // 粒子等整帧内容随共享帧一起驻留，同样计费。
        frame->poses.resize(1); frame->poses[0].rejectionMessage.assign(256, 'x');
        return frame;
    };
    auto first = make(1, 32 * mib);
    History::Append(viewport, first);
    QCOMPARE(History::LastBytes(viewport), static_cast<std::size_t>(Render::AnimationFrameRetainedBytes(*first)));
    QVERIFY(History::LastBytes(viewport) >= 32 * mib + 1024 * sizeof(War3RenderParticleVertexV2) + 256);
    const std::weak_ptr<const Render::AnimationFrame> large = first;
    first.reset();
    History::Append(viewport, make(2, 20 * mib));
    QCOMPARE(History::Count(viewport), std::size_t{2});
    History::Append(viewport, make(3, 20 * mib));
    QCOMPARE(History::Count(viewport), std::size_t{2}); // 32+20+20 MiB 超预算：挤出最旧的大帧。
    QVERIFY(History::Bytes(viewport) <= budget);
    QCOMPARE(History::Borrow(viewport, 0)->contentVersion, std::uint64_t{2});
    QThreadPool::globalInstance()->waitForDone();
    QVERIFY(large.expired());
    const auto oversized = make(4, budget + sizeof(War3RenderGroupMatrixV2));
    History::Append(viewport, oversized);
    QCOMPARE(History::Count(viewport), std::size_t{0});
    QCOMPARE(viewport.AnimationTarget().get(), oversized.get()); // 拒绝旁路历史，不丢绘制源帧。
}

void WorldViewportTests::RenderAdapterPreferenceFindsKeysNamesAndOverride() {
    // 显卡键精确匹配优先；名称片段不区分大小写；都不匹配返回空，由调用方退回系统默认。
    std::vector<Render::RenderAdapter> adapters(3);
    adapters[0].key = "8086:3E98:08711028:02#0"; adapters[0].name = "Synthetic Integrated Adapter"; adapters[0].luid = 11;
    adapters[1].key = "10DE:1CB1:11BC1028:A1#0"; adapters[1].name = "Synthetic Discrete Adapter"; adapters[1].luid = 22;
    adapters[2].key = "10DE:1CB1:11BC1028:A1#1"; adapters[2].name = "Synthetic Discrete Adapter"; adapters[2].luid = 33;
    QCOMPARE(Render::FindRenderAdapter(adapters, "10DE:1CB1:11BC1028:A1#1")->luid, std::uint64_t{33});
    QCOMPARE(Render::FindRenderAdapter(adapters, "discrete")->luid, std::uint64_t{22}); // 同名取第一块。
    QCOMPARE(Render::FindRenderAdapter(adapters, "INTEGRATED")->luid, std::uint64_t{11});
    QVERIFY(!Render::FindRenderAdapter(adapters, "10DE:1CB1:11BC1028:A1#2"));
    QVERIFY(!Render::FindRenderAdapter(adapters, ""));
    QVERIFY(Render::ValidRenderAdapterKey("") && Render::ValidRenderAdapterKey(adapters[2].key));
    QVERIFY(!Render::ValidRenderAdapterKey("10DE:1CB1:11BC1028:A1") && !Render::ValidRenderAdapterKey("discrete"));
    // 本机实际枚举：只列硬件显卡，键合法且互不相同。
    const auto actual = Render::EnumerateRenderAdapters();
    QVERIFY(actual.Succeeded());
    std::set<std::string> keys;
    for (const auto& adapter : *actual.value) {
        QVERIFY2(Render::ValidRenderAdapterKey(adapter.key) && !adapter.key.empty(), adapter.key.c_str());
        QVERIFY(keys.insert(adapter.key).second);
        QVERIFY(adapter.luid != 0);
    }
    // 命令行覆盖：default 表示跟随系统；其他文本原样作为查找条件和说明名。
    SetRenderAdapterOverride(QStringLiteral(" Discrete "));
    QCOMPARE(ReadRenderAdapterPreference().text, QStringLiteral("Discrete"));
    SetRenderAdapterOverride(QStringLiteral("DEFAULT"));
    QVERIFY(ReadRenderAdapterPreference().text.isEmpty());
}

void WorldViewportTests::CameraAndCompletedFrameStayBound() {
    BackendState state; active = &state;
    WorldViewport viewport(nullptr, &backend);
    viewport.resize(320, 240);
    QVERIFY(Bind(viewport, 17));
    viewport.show(); QApplication::processEvents();
    auto requested = viewport.Camera();
    requested.targetX = 72; requested.targetY = -16; requested.distance = 1400;
    const auto set = viewport.SetCamera(requested, 17);
    QVERIFY(set.Succeeded());
    QCOMPARE(viewport.Camera().targetX, 72.0f);
    const auto read = viewport.ReadCamera(17);
    QVERIFY(read.Succeeded()); QCOMPARE(read.value->targetX, requested.targetX);
    QVERIFY(!viewport.ReadCamera(18).Succeeded());
    const auto captured = viewport.CaptureCompletedFrame(17);
    QVERIFY(captured.Succeeded());
    QCOMPARE(captured.value->documentRevision, std::uint64_t{17});
    QCOMPARE(captured.value->view.physicalWidth, state.width);
    QCOMPARE(captured.value->view.physicalHeight, state.height);
    QCOMPARE(captured.value->view.identity.sceneEpoch, state.sceneEpoch);
    QCOMPARE(captured.value->view.identity.viewEpoch, state.viewEpoch);
    QCOMPARE(captured.value->camera.targetX, requested.targetX);
    QCOMPARE(captured.value->camera.distance, requested.distance);
    QCOMPARE(captured.value->rgba.size(), static_cast<std::size_t>(state.width) * state.height * 4);
    QVERIFY(std::all_of(captured.value->rgba.begin(), captured.value->rgba.end(), [](std::byte pixel) {
        return pixel == std::byte{42};
    }));
    QCOMPARE(state.captures, 1);
    auto invalid = requested;
    invalid.distance = std::numeric_limits<float>::infinity();
    QVERIFY(!viewport.SetCamera(invalid, 17).Succeeded());
    QCOMPARE(viewport.Camera().distance, requested.distance);
    QVERIFY(!viewport.SetCamera(requested, 18).Succeeded());
    state.rejectCamera = true;
    requested.targetX = 90;
    const auto rejected = viewport.SetCamera(requested, 17);
    QVERIFY(!rejected.Succeeded());
    QCOMPARE(rejected.diagnostics.front().code, std::string("WORLD_CAMERA_REJECTED"));
    QCOMPARE(viewport.Camera().targetX, 72.0f);
}

// 按游戏投影：开关、镜头距离、联动近远面与 Home 都按约定发投影；插件拒绝或不支持时动画视锥保持旧投影。
void WorldViewportTests::GameProjectionFollowsSettingDistanceAndLink() {
    BackendState state; active = &state; state.viewportCaps = WAR3_RENDER_VIEWPORT_CAP_PROJECTION;
    auto api = backend; api.getViewportLightingCapabilities = ViewportCaps; api.setCameraProjection = Projection;
    WorldViewport viewport(nullptr, &api);
    viewport.resize(320, 240);
    QVERIFY(Bind(viewport, 17));
    viewport.show(); QApplication::processEvents();
    QVERIFY(state.projections.empty());
    QCOMPARE(viewport.AnimationViewSnapshot().projection.mode, WAR3_RENDER_PROJECTION_DEFAULT);
    auto camera = viewport.Camera(); camera.distance = 1000;
    QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QVERIFY(state.projections.empty());
    viewport.SetGameProjection(true);
    QCOMPARE(state.projections.size(), std::size_t{1});
    const auto game = state.projections.back();
    QCOMPARE(game.structSize, std::uint32_t{sizeof(War3RenderCameraProjectionV2)});
    QCOMPARE(game.mode, WAR3_RENDER_PROJECTION_PERSPECTIVE);
    QCOMPARE(game.verticalFovRadians, static_cast<float>(0.4902613 * 70 * std::numbers::pi / 180));
    QCOMPARE(game.aspect, 16.0f / 9.0f);
    QCOMPARE(game.nearZ, 100.0f);
    QCOMPARE(game.farZ, 5000.0f);
    const auto snapshot = viewport.AnimationViewSnapshot();
    QVERIFY(std::memcmp(&snapshot.projection, &game, sizeof(game)) == 0);
    QCOMPARE(state.camera.distance, 1000.0f);
    camera.distance = 4000; QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QCOMPARE(state.projections.back().farZ, 8000.0f); // 拉远后远裁剪面跟随
    const auto sent = state.projections.size();
    camera.targetX += 16; QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QCOMPARE(state.projections.size(), sent); // 投影没变不重发
    viewport.SetGameClipPlanes(std::array<double, 2>{4, 10000});
    QCOMPARE(state.projections.back().nearZ, 4.0f);
    QCOMPARE(state.projections.back().farZ, 10000.0f);
    viewport.SetGameClipPlanes(std::array<double, 2>{0, 10000}); // 无效：按没有联动处理
    QCOMPARE(state.projections.back().nearZ, 100.0f);
    QCOMPARE(state.projections.back().farZ, 8000.0f);
    viewport.SetGameClipPlanes(std::array<double, 2>{4, std::numeric_limits<double>::quiet_NaN()});
    QCOMPARE(state.projections.size(), sent + 2);
    viewport.ResetCamera();
    QCOMPARE(viewport.Camera().distance, 1650.0f);
    QCOMPARE(state.projections.back().farZ, 5000.0f);
    viewport.SetGameProjection(false);
    QCOMPARE(state.projections.back().mode, WAR3_RENDER_PROJECTION_DEFAULT);
    QCOMPARE(viewport.AnimationViewSnapshot().projection.mode, WAR3_RENDER_PROJECTION_DEFAULT);
    state.rejectProjection = true;
    viewport.SetGameProjection(true);
    QCOMPARE(viewport.AppliedProjection().mode, WAR3_RENDER_PROJECTION_DEFAULT); // 被拒绝：保持旧投影
    QCOMPARE(viewport.AnimationViewSnapshot().projection.mode, WAR3_RENDER_PROJECTION_DEFAULT);
    state.rejectProjection = false; state.viewportCaps = 0;
    const auto beforeUnsupported = state.projections.size();
    QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QCOMPARE(state.projections.size(), beforeUnsupported); // 插件不支持：不调用
    QCOMPARE(viewport.AppliedProjection().mode, WAR3_RENDER_PROJECTION_DEFAULT);
}

// 光照提供者要求的最小近裁剪面（WarVK：min(100, 镜头距离 / 16)，不小于 1）：没按游戏投影时近裁剪面取它，视场 45°、
// 画布宽高比与远裁剪面 1e6 同旧投影；钩子在每次提交镜头前重算，所以跟着镜头距离走。不要求时回到旧投影；
// 按游戏投影时不受影响。光照覆盖本身不改投影。
void WorldViewportTests::WarVKPreviewNearPlaneFollowsDistance() {
    BackendState state; active = &state; state.viewportCaps = WAR3_RENDER_VIEWPORT_CAP_PROJECTION;
    auto api = backend; api.getViewportLightingCapabilities = ViewportCaps; api.setCameraProjection = Projection;
    WorldViewport viewport(nullptr, &api);
    viewport.resize(320, 240);
    QVERIFY(Bind(viewport, 17));
    viewport.show(); QApplication::processEvents();
    bool lighting = false; // 模拟 WarVK 的提供者：开着时按将要提交的镜头给最小近裁剪面
    int hookCalls = 0;
    viewport.SetLightingHook([&] {
        ++hookCalls;
        viewport.SetMinNearClip(lighting ? std::clamp(viewport.Camera().distance / 16.0f, 1.0f, 100.0f) : 0.0f);
    });
    auto camera = viewport.Camera(); camera.distance = 1000;
    QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QVERIFY(hookCalls > 0);
    QVERIFY(state.projections.empty());
    const War3RenderEnvironmentV2 light{sizeof(War3RenderEnvironmentV2), {0.6f, 0, 0.8f}, {1.5f, 1.2f, 1}, {0.3f, 0.35f, 0.4f},
        WAR3_RENDER_FOG_NONE, 0, 1, 0, {0, 0, 0}, 0, 0, 0, 0, 0, 0, nullptr};
    (void)viewport.SetLightingOverride(light);
    QVERIFY(state.projections.empty()); // 光照覆盖不改投影
    lighting = true;
    viewport.SetMinNearClip(62.5f); // 世界页开光照时直接交提供者的结果
    QCOMPARE(state.projections.size(), std::size_t{1});
    const auto preview = state.projections.back();
    QCOMPARE(preview.mode, WAR3_RENDER_PROJECTION_PERSPECTIVE);
    QCOMPARE(preview.verticalFovRadians, static_cast<float>(std::numbers::pi / 4.0));
    QCOMPARE(preview.aspect, 0.0f);
    QCOMPARE(preview.nearZ, 62.5f);
    QCOMPARE(preview.farZ, 1000000.0f);
    viewport.SetMinNearClip(62.5f); // 值没变：投影不重发
    QCOMPARE(state.projections.size(), std::size_t{1});
    camera.distance = 3500; QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QCOMPARE(state.projections.back().nearZ, 100.0f);
    camera.distance = 16; QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QCOMPARE(state.projections.back().nearZ, 1.0f);
    camera.distance = 400; QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QCOMPARE(state.projections.back().nearZ, 25.0f);
    QCOMPARE(viewport.AppliedProjection().nearZ, 25.0f);
    lighting = false; viewport.SetMinNearClip(0);
    QCOMPARE(state.projections.back().mode, WAR3_RENDER_PROJECTION_DEFAULT);
    QCOMPARE(viewport.AppliedProjection().mode, WAR3_RENDER_PROJECTION_DEFAULT);
    viewport.SetGameProjection(true);
    QCOMPARE(state.projections.back().nearZ, 100.0f);
    const auto game = state.projections.size();
    lighting = true; viewport.SetMinNearClip(62.5f); // 按游戏投影时不改投影
    QCOMPARE(state.projections.size(), game);
    viewport.SetLightingHook({});
    QCOMPARE(state.projections.back().farZ, 5000.0f);
}

// 太阳阴影：插件声明 SUN_SHADOWS 时才提交；地面高度由光照提供者按将要提交的镜头求（这里的钩子照 WarVK 提供者的算法：
// 15 条视线穿过游戏取深度的像素、与地形求交取中位数，投影取视口交给提供者的那一份），视口原样提交，值没变不重交；
// 关时交 enabled=0；插件拒绝时保持上次接受的；能力没了不调用也读不到状态。
void WorldViewportTests::SunShadowsCarryGroundHintAndFollowCapability() {
    BackendState state; active = &state; auto api = backend;
    api.getViewportLightingCapabilities = ViewportCaps; api.setCameraProjection = Projection;
    api.setSunShadows = SunShadows; api.getSunShadowStatus = SunShadowStatus;
    WorldViewport viewport(nullptr, &api); viewport.resize(320, 240);
    auto fixture = MakeGridFixture();
    QVERIFY(viewport.SetMesh(std::move(fixture.heights), kGridFixtureIndices, 17));
    QVERIFY(viewport.SetPickingTerrain(fixture.terrain, 1, 17)); viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.RendererReady());
    War3RenderSunShadowsV2 settings{sizeof(settings), 1, {0.6f, 0, -0.8f}, {0, 0, -1}, 0.6f, {1, 1, 1}, 4, 4000, 0.0004f, 120,
        0, 0, 0, 0, {0, 0}};
    const auto withoutHint = [&](War3RenderSunShadowsV2 sent) {
        sent.groundHintZ = 0; sent.groundHintValid = 0;
        return std::memcmp(&sent, &settings, sizeof(sent)) == 0;
    };
    QVERIFY(!viewport.HasSunShadowSupport()); // 能力没报：不调用
    QVERIFY(!viewport.SetSunShadows(settings));
    QVERIFY(state.sunShadows.empty()); QVERIFY(!viewport.AppliedSunShadows()); QVERIFY(!viewport.SunShadowStatus());
    state.viewportCaps = WAR3_RENDER_VIEWPORT_CAP_SUN_SHADOWS; QVERIFY(viewport.HasSunShadowSupport());
    War3RenderSunShadowsV2 provided = settings;
    viewport.SetLightingHook([&] {
        provided = settings;
        const auto projection = viewport.CurrentLightingProjection();
        const double aspect = projection.aspect > 0 ? projection.aspect
            : projection.height ? static_cast<double>(projection.width) / projection.height : 0.0;
        if (const auto hint = War3Map::Render::WarVKShadowGroundHint(*fixture.terrain, viewport.Camera(), projection.verticalFovRadians,
                aspect, static_cast<float>(projection.width), static_cast<float>(projection.height))) {
            provided.groundHintZ = *hint; provided.groundHintValid = 1;
        }
        (void)viewport.SetSunShadows(provided);
    });
    // 镜头贴近平地（z=0）往下看：15 条视线落在目标 ±35 内，都在 256×128 的地形上，地面高度为 0，随镜头一起提交。
    auto camera = viewport.Camera();
    camera.targetX = 64; camera.targetY = 0; camera.targetZ = 0; camera.distance = 120; camera.pitchRadians = 1.5f;
    QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QCOMPARE(state.sunShadows.size(), std::size_t{1});
    QCOMPARE(state.sunShadows.back().groundHintValid, 1u); QCOMPARE(state.sunShadows.back().groundHintZ, 0.0f);
    QVERIFY(withoutHint(state.sunShadows.back()));
    QCOMPARE(viewport.SunShadowsRevision(), std::uint64_t{1});
    QVERIFY(viewport.AppliedSunShadows() && std::memcmp(&*viewport.AppliedSunShadows(), &state.sunShadows.back(), sizeof(settings)) == 0);
    camera.yawRadians += 0.1f; QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QVERIFY(viewport.SetSunShadows(provided));
    QCOMPARE(state.sunShadows.size(), std::size_t{1}); // 地面高度与设置都没变：不重交
    // 镜头拉远压低：视线大多落在小块地形外，不给地面高度并重交。
    camera.distance = 4000; camera.pitchRadians = 0.3f; QVERIFY(viewport.SetCamera(camera, 17).Succeeded());
    QCOMPARE(state.sunShadows.size(), std::size_t{2});
    QCOMPARE(state.sunShadows.back().groundHintValid, 0u); QVERIFY(withoutHint(state.sunShadows.back()));
    viewport.SetLightingHook({});
    // 插件拒绝：保持上次接受的设置与序号。
    state.rejectSunShadows = true;
    auto weaker = settings; weaker.shadowStrength = 0.3f;
    QVERIFY(!viewport.SetSunShadows(weaker));
    QCOMPARE(viewport.AppliedSunShadows()->shadowStrength, 0.6f); QCOMPARE(viewport.SunShadowsRevision(), std::uint64_t{2});
    state.rejectSunShadows = false;
    // 关：交 enabled=0 的设置；再关不重交。enabled=0 的设置等同于关。
    QVERIFY(viewport.SetSunShadows(std::nullopt));
    QCOMPARE(state.sunShadows.size(), std::size_t{3}); QCOMPARE(state.sunShadows.back().enabled, 0u);
    QCOMPARE(state.sunShadows.back().structSize, std::uint32_t{sizeof(War3RenderSunShadowsV2)});
    QVERIFY(!viewport.AppliedSunShadows()); QCOMPARE(viewport.SunShadowsRevision(), std::uint64_t{3});
    auto disabled = settings; disabled.enabled = 0;
    QVERIFY(viewport.SetSunShadows(disabled)); QCOMPARE(state.sunShadows.size(), std::size_t{3});
    // 状态原样读出；能力没了读不到。
    state.sunShadowStatus.frameCount = 9; state.sunShadowStatus.flags = WAR3_RENDER_SUN_SHADOWS_DRAWN;
    const auto status = viewport.SunShadowStatus();
    QVERIFY(status && status->frameCount == 9 && status->flags == WAR3_RENDER_SUN_SHADOWS_DRAWN);
    state.viewportCaps = 0; QVERIFY(!viewport.SunShadowStatus());
}

// 地表光：插件声明 TERRAIN_LIGHT 时才提交，不支持时只有“不要地表光”算成功；值没变不重交；
// 插件拒绝时保留上次接受的；清除交空指针，再清不重交。
void WorldViewportTests::TerrainLightFollowsCapabilityAndSkipsRepeats() {
    BackendState state; active = &state; auto api = backend;
    api.getViewportLightingCapabilities = ViewportCaps; api.setCameraProjection = Projection; api.setTerrainLight = TerrainLight;
    WorldViewport viewport(nullptr, &api); viewport.resize(320, 240);
    auto fixture = MakeGridFixture();
    QVERIFY(viewport.SetMesh(std::move(fixture.heights), kGridFixtureIndices, 17));
    viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.RendererReady());
    const War3RenderTerrainLightV2 light{sizeof(War3RenderTerrainLightV2), {-0.4f, 0.6f, 0.7f}, {1.2f, 0.9f, 0.5f},
        {0.1f, 0.15f, 0.25f}, {0, 0}};
    QVERIFY(!viewport.HasTerrainLightSupport()); // 能力没报：不调用
    QVERIFY(!viewport.SetTerrainLight(light));
    QVERIFY(state.terrainLights.empty()); QVERIFY(!viewport.AppliedTerrainLight());
    QVERIFY(viewport.SetTerrainLight(std::nullopt)); QVERIFY(state.terrainLights.empty());
    state.viewportCaps = WAR3_RENDER_VIEWPORT_CAP_TERRAIN_LIGHT; QVERIFY(viewport.HasTerrainLightSupport());
    QVERIFY(viewport.SetTerrainLight(light));
    QCOMPARE(state.terrainLights.size(), std::size_t{1});
    QVERIFY(state.terrainLights.back() && std::memcmp(&*state.terrainLights.back(), &light, sizeof(light)) == 0);
    QVERIFY(viewport.AppliedTerrainLight() && std::memcmp(&*viewport.AppliedTerrainLight(), &light, sizeof(light)) == 0);
    QVERIFY(viewport.SetTerrainLight(light)); QCOMPARE(state.terrainLights.size(), std::size_t{1}); // 没变不重交
    // 插件拒绝：保留上次接受的；之后接受时再交。
    state.rejectTerrainLight = true;
    auto dimmer = light; dimmer.lightColor[0] = 0.5f;
    QVERIFY(!viewport.SetTerrainLight(dimmer));
    QCOMPARE(viewport.AppliedTerrainLight()->lightColor[0], 1.2f);
    state.rejectTerrainLight = false;
    QVERIFY(viewport.SetTerrainLight(dimmer)); QCOMPARE(state.terrainLights.size(), std::size_t{2});
    QCOMPARE(viewport.AppliedTerrainLight()->lightColor[0], 0.5f);
    // 清除：交空指针，地表回到 setEnvironment 的光；再清不重交。
    QVERIFY(viewport.SetTerrainLight(std::nullopt));
    QCOMPARE(state.terrainLights.size(), std::size_t{3}); QVERIFY(!state.terrainLights.back());
    QVERIFY(!viewport.AppliedTerrainLight());
    QVERIFY(viewport.SetTerrainLight(std::nullopt)); QCOMPARE(state.terrainLights.size(), std::size_t{3});
}

// 水面动画：插件声明 TERRAIN_WATER 时才提交，帧随补画推进；地表已烘焙光照时光乘进色带，否则由插件打光；
// 渲染器重建后重交；换帧被拒绝后不再每次补画都重试。
void WorldViewportTests::TerrainWaterPlaysAndFollowsTheGroundLighting() {
    BackendState state; active = &state; auto api = backend;
    api.submitTerrainScene = TerrainScene; api.submitTerrainMipScene = TerrainMips;
    api.getTerrainGridCapabilities = GridCapabilities; api.submitTerrainGridFrame = GridSubmit;
    api.getViewportLightingCapabilities = ViewportCaps; api.setCameraProjection = Projection;
    api.getTerrainGridCaptureFacts = GridCaptureFacts; api.setTerrainWater = TerrainWater; api.setTerrainWaterFrame = TerrainWaterFrame;
    WorldViewport viewport(nullptr, &api); viewport.resize(320, 240);
    auto fixture = MakeGridFixture(); QVERIFY(fixture.ground); QVERIFY(!fixture.ground->lit);
    const auto litGround = MakeGridFixture(true).ground; QVERIFY(litGround && litGround->lit);
    QVERIFY(viewport.SetMesh(std::move(fixture.heights), kGridFixtureIndices, 17));
    QVERIFY(viewport.SetPickingTerrain(fixture.terrain, 1, 17)); viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.RendererReady()); QVERIFY(viewport.SetGroundMesh(fixture.ground));

    auto water = std::make_shared<Render::TerrainWaterAnimation>();
    water->cells = 2; water->frameCount = 3; water->mipCount = 1; water->framesPerSecond = 50; water->lighting = true;
    water->light = {0.5f, 1, 2}; water->ramp.fill({200, 100, 150, 180});
    for (std::uint8_t frame = 0; frame < 3; ++frame) water->levels.push_back({1, 1, std::vector<std::byte>(4, std::byte{frame})});
    QVERIFY(!viewport.HasTerrainWaterSupport());
    QVERIFY(!viewport.SetTerrainWater(water)); QVERIFY(!viewport.AnimatesTerrainWater()); // 不支持：水面照旧静止
    QVERIFY(viewport.SetTerrainWater(nullptr)); QVERIFY(state.terrainWaters.empty());
    state.viewportCaps = WAR3_RENDER_VIEWPORT_CAP_TERRAIN_WATER; QVERIFY(viewport.HasTerrainWaterSupport());

    // 未烘焙的地表：由插件打光，色带原样。
    QVERIFY(viewport.SetTerrainWater(water)); QVERIFY(viewport.SetTerrainWater(water)); QVERIFY(viewport.AnimatesTerrainWater());
    QCOMPARE(state.terrainWaters.size(), std::size_t{1}); QVERIFY(state.terrainWaters.back());
    const auto& first = *state.terrainWaters.back();
    QCOMPARE(first.values.flags, WAR3_RENDER_TERRAIN_WATER_LIT); QCOMPARE(first.values.cells, 2u);
    QCOMPARE(first.values.minDepth, 10.0f); QCOMPARE(first.values.maxDepth, 72.0f);
    QCOMPARE(first.levels.size(), std::size_t{3}); QCOMPARE(int(first.levels[2][0]), 2);
    QCOMPARE(int(first.values.ramp[7][0]), 200); QCOMPARE(int(first.values.ramp[7][3]), 180);
    // 帧随补画推进，三帧都会出现。
    QTRY_VERIFY(std::set<std::uint32_t>(state.terrainWaterFrames.begin(), state.terrainWaterFrames.end()).size() == 3);
    for (std::size_t i = 1; i < state.terrainWaterFrames.size(); ++i)
        QVERIFY(state.terrainWaterFrames[i] != state.terrainWaterFrames[i - 1]); // 没换帧不提交

    // 烘焙了光照的地表：光乘进色带（到 255 为止），不透明度不变。
    QVERIFY(viewport.SetGroundMesh(litGround)); QVERIFY(viewport.SetTerrainWater(water));
    QCOMPARE(state.terrainWaters.size(), std::size_t{2}); QVERIFY(state.terrainWaters.back());
    const auto& baked = *state.terrainWaters.back();
    QCOMPARE(baked.values.flags, 0u);
    QCOMPARE(int(baked.values.ramp[7][0]), 100); QCOMPARE(int(baked.values.ramp[7][1]), 100);
    QCOMPARE(int(baked.values.ramp[7][2]), 255); QCOMPARE(int(baked.values.ramp[7][3]), 180);

    // 渲染器重建后自动重交。
    const auto creates = state.creates;
    QVERIFY(viewport.RestartRenderer()); QTRY_VERIFY(viewport.RendererReady()); QVERIFY(state.creates > creates);
    QTRY_COMPARE(state.terrainWaters.size(), std::size_t{3}); QVERIFY(viewport.AnimatesTerrainWater());

    // 换帧被拒绝：报告一次后停在当前帧，不反复重试。
    QSignalSpy failures(&viewport, &WorldViewport::PluginFailed);
    state.rejectTerrainWaterFrame = true;
    QTRY_COMPARE(failures.size(), 1);
    QTest::qWait(150); QCOMPARE(failures.size(), 1); QVERIFY(!viewport.AnimatesTerrainWater());
    state.rejectTerrainWaterFrame = false;
    QVERIFY(viewport.SetTerrainWater(water)); QCOMPARE(state.terrainWaters.size(), std::size_t{4});
    QVERIFY(viewport.SetTerrainWater(nullptr)); QCOMPARE(state.terrainWaters.size(), std::size_t{5}); QVERIFY(!state.terrainWaters.back());
    QVERIFY(!viewport.AnimatesTerrainWater());
}

// 天空光：声明 SKY_LIGHT 才提交；有光照覆盖（WarVK 光照）时撤下，覆盖撤掉后自动恢复；值没变不重交。
void WorldViewportTests::SkyLightYieldsToTheLightingOverride() {
    BackendState state; active = &state; auto api = backend;
    api.getViewportLightingCapabilities = ViewportCaps; api.setCameraProjection = Projection; api.setSkyLight = SkyLight;
    WorldViewport viewport(nullptr, &api); viewport.resize(320, 240);
    auto fixture = MakeGridFixture();
    QVERIFY(viewport.SetMesh(std::move(fixture.heights), kGridFixtureIndices, 17));
    viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.RendererReady());
    const War3RenderSkyLightV2 light{sizeof(War3RenderSkyLightV2), {0, 0, 1}, {1.3f, 1.3f, 1.3f}, {0.8f, 0.8f, 0.8f}, {0, 0}};
    QVERIFY(!viewport.HasSkyLightSupport());
    QVERIFY(!viewport.SetSkyLight(light)); QVERIFY(state.skyLights.empty()); QVERIFY(!viewport.AppliedSkyLight());
    QVERIFY(viewport.SetSkyLight(std::nullopt)); QVERIFY(state.skyLights.empty());
    state.viewportCaps = WAR3_RENDER_VIEWPORT_CAP_SKY_LIGHT; QVERIFY(viewport.HasSkyLightSupport());
    QVERIFY(viewport.SetSkyLight(light)); QVERIFY(viewport.SetSkyLight(light));
    QCOMPARE(state.skyLights.size(), std::size_t{1});
    QVERIFY(state.skyLights.back() && std::memcmp(&*state.skyLights.back(), &light, sizeof(light)) == 0);

    War3RenderEnvironmentV2 values{}; values.structSize = sizeof(values); values.towardLight[2] = 1;
    (void)viewport.SetLightingOverride(values);
    QCOMPARE(state.skyLights.size(), std::size_t{2}); QVERIFY(!state.skyLights.back()); QVERIFY(!viewport.AppliedSkyLight());
    auto dusk = light; dusk.lightColor[0] = 0.5f;
    QVERIFY(viewport.SetSkyLight(dusk)); QCOMPARE(state.skyLights.size(), std::size_t{2}); // 覆盖期间只记下
    (void)viewport.SetLightingOverride(std::nullopt);
    QCOMPARE(state.skyLights.size(), std::size_t{3});
    QVERIFY(state.skyLights.back()); QCOMPARE(state.skyLights.back()->lightColor[0], 0.5f);
    QVERIFY(viewport.SetSkyLight(std::nullopt));
    QCOMPARE(state.skyLights.size(), std::size_t{4}); QVERIFY(!state.skyLights.back());
}

void WorldViewportTests::ViewportServiceFreezesCompletedFrameAndRejectsReplacedContext() {
    BackendState state; active = &state;
    WorldViewport viewport(nullptr, &backend);
    viewport.resize(320, 240); QVERIFY(Bind(viewport, 17));
    viewport.show(); QApplication::processEvents();
    WorldViewport* current = &viewport;
    WorldViewportToolService service([&current] { return current; });
    QJsonObject args{{"project_identity", "fixture"}, {"expected_revision", "3"}};
    const auto read = service.Invoke("world_viewport_camera_read", args);
    QVERIFY(read.value("ok").toBool());
    QCOMPARE(read.value("viewport_revision").toString(), QString("17"));
    QCOMPARE(read.value("camera_state").toString(), QString("requested"));
    args["expected_viewport_revision"] = "17";
    auto camera = read.value("camera").toObject(); camera["target_x"] = 72;
    args["camera"] = camera; args["dry_run"] = true;
    const auto previousX = viewport.Camera().targetX;
    QVERIFY(service.Invoke("world_viewport_camera_set", args).value("ok").toBool());
    QCOMPARE(viewport.Camera().targetX, previousX);
    args["dry_run"] = false;
    QVERIFY(service.Invoke("world_viewport_camera_set", args).value("ok").toBool());
    QCOMPARE(viewport.Camera().targetX, 72.f);
    args.remove("camera"); args.remove("dry_run"); args["max_rgba_bytes"] = 4;
    QVERIFY(!service.Invoke("world_viewport_capture", args).value("ok").toBool());
    args.remove("max_rgba_bytes");
    const auto start = service.Invoke("world_viewport_capture", args);
    QVERIFY(start.value("ok").toBool()); QCOMPARE(start.value("status").toString(), QString("pending"));
    QJsonObject resultArgs{{"project_identity", "fixture"}, {"expected_revision", "3"},
        {"capture_id", start.value("capture_id")}};
    QJsonObject result;
    QTRY_VERIFY(([&] {
        result = service.Invoke("world_viewport_capture_result", resultArgs);
        return result.value("status").toString() == "ready";
    })());
    QVERIFY(result.value("ok").toBool()); QVERIFY(!result.contains("image"));
    const auto completion = result.value("metadata").toObject().value("completion").toObject();
    QCOMPARE(completion.value("camera").toObject().value("target_x").toDouble(), 72.0);
    QCOMPARE(completion.value("viewport_revision").toString(), QString("17"));
    QVERIFY(completion.value("map_edit_revision").isNull());
    const auto frame = completion.value("frame_number");
    auto nextCamera = viewport.Camera(); nextCamera.targetX = 100;
    QVERIFY(viewport.SetCamera(nextCamera, 17).Succeeded());
    resultArgs["include_png"] = true;
    result = service.Invoke("world_viewport_capture_result", resultArgs);
    const auto image = QImage::fromData(QByteArray::fromBase64(result.value("image").toObject().value("data").toString().toLatin1()), "PNG");
    QVERIFY(!image.isNull()); QCOMPARE(image.width(), static_cast<int>(state.width));
    QCOMPARE(result.value("metadata").toObject().value("completion").toObject().value("frame_number"), frame);
    QCOMPARE(result.value("metadata").toObject().value("completion").toObject().value("camera").toObject().value("target_x").toDouble(), 72.0);
    auto stale = resultArgs; stale["expected_revision"] = "4";
    const auto rejected = service.Invoke("world_viewport_capture_result", stale);
    QVERIFY(!rejected.value("ok").toBool()); QVERIFY(!rejected.contains("image"));
    QCOMPARE(rejected.value("diagnostics").toArray().first().toObject().value("code").toString(), QString("WORLD_CAPTURE_CONTEXT_CHANGED"));
    current = nullptr;
    QVERIFY(!service.Invoke("world_viewport_capture_result", resultArgs).value("ok").toBool());
}

void WorldViewportTests::CaptureRejectsUnsupportedStaleAndBudget() {
    BackendState state; active = &state;
    auto legacy = backend;
    legacy.structSize = static_cast<std::uint32_t>(offsetof(War3RenderPluginApiV2, captureFrameRgba));
    {
        WorldViewport viewport(nullptr, &legacy);
        viewport.resize(320, 240);
        QVERIFY(Bind(viewport, 5));
        viewport.show(); QApplication::processEvents();
        const auto unsupported = viewport.CaptureCompletedFrame(5);
        QVERIFY(!unsupported.Succeeded());
        QCOMPARE(unsupported.diagnostics.front().code, std::string("WORLD_CAPTURE_UNSUPPORTED"));
    }
    WorldViewport viewport(nullptr, &backend);
    viewport.resize(320, 240);
    QVERIFY(Bind(viewport, 5));
    viewport.show(); QApplication::processEvents();
    const auto wrongRevision = viewport.CaptureCompletedFrame(6);
    QVERIFY(!wrongRevision.Succeeded());
    QCOMPARE(wrongRevision.diagnostics.front().code, std::string("WORLD_CAPTURE_REVISION"));
    const auto overBudget = viewport.CaptureCompletedFrame(5, 100);
    QVERIFY(!overBudget.Succeeded());
    QCOMPARE(overBudget.diagnostics.front().code, std::string("WORLD_CAPTURE_BUDGET"));
    QCOMPARE(state.captures, 0);
    state.timeoutCapture = true;
    const auto timeout = viewport.CaptureCompletedFrame(5);
    QVERIFY(!timeout.Succeeded());
    QCOMPARE(timeout.diagnostics.front().code, std::string("WORLD_CAPTURE_STALE_OR_TIMEOUT"));
    state.timeoutCapture = false; state.staleCaptureEpoch = true;
    const auto stale = viewport.CaptureCompletedFrame(5);
    QVERIFY(!stale.Succeeded());
    QCOMPARE(stale.diagnostics.front().code, std::string("WORLD_CAPTURE_FRAME_STALE"));
}

void WorldViewportTests::GridCaptureBindsActualCountsAndRejectsStaleFacts() {
    BackendState state; active = &state; auto api = backend;
    api.submitTerrainScene = TerrainScene; api.submitTerrainMipScene = TerrainMips;
    api.getTerrainGridCapabilities = GridCapabilities; api.submitTerrainGridFrame = GridSubmit;
    api.getTerrainGridCaptureFacts = GridCaptureFacts;
    WorldViewport viewport(nullptr, &api); viewport.resize(320, 240);
    auto fixture = MakeGridFixture(); QVERIFY(fixture.ground);
    const auto terrain = fixture.terrain; const auto ground = fixture.ground;
    QVERIFY(viewport.SetMesh(std::move(fixture.heights), kGridFixtureIndices, 17));
    QVERIFY(viewport.SetPickingTerrain(terrain, 1, 17)); viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.SetGroundMesh(ground));
    // 共享grid本身就是可用地形，截图不能再要求冗余height VB或伪装成model-only回执。
    WorldViewportPickHistoryTestAccess::ClearLegacyHeightStorage(viewport); state.emptyStatus = true;
    QSignalSpy failures(&viewport, &WorldViewport::PluginFailed);
    const auto capture = viewport.CaptureCompletedFrame(17); QVERIFY(capture.Succeeded()); QVERIFY(capture.value->terrainGrid);
    const auto& sealed = *capture.value->terrainGrid;
    QCOMPARE(sealed.accepted.gridVertexCount, 6u); QCOMPARE(sealed.accepted.baseQuadCount, 1u);
    QCOMPARE(sealed.accepted.waterQuadCount, 2u); QCOMPARE(sealed.accepted.blightIndexCount, 6u);
    QCOMPARE(sealed.hiddenTileCount, std::size_t{1}); QCOMPARE(sealed.sourceWidth, 3u); QCOMPARE(sealed.sourceHeight, 2u);
    QCOMPARE(sealed.budget.water.requested, std::size_t{2}); QCOMPARE(sealed.budget.water.displayed, std::size_t{2});
    QCOMPARE(sealed.accepted.view.frameCount, capture.value->view.identity.frameCount);
    QCOMPARE(state.gridExpected.frameCount, capture.value->view.identity.frameCount);
    QCOMPARE(state.gridExpected.sceneEpoch, capture.value->view.identity.sceneEpoch);
    const auto rejects = [&](const char* code) {
        const auto result = viewport.CaptureCompletedFrame(17);
        QVERIFY(!result.Succeeded()); QVERIFY(!result.value); QCOMPARE(result.diagnostics.front().code, std::string(code));
    };
    state.gridFactsResult = 2; rejects("WORLD_CAPTURE_TERRAIN_STALE"); state.gridFactsResult = 0;
    for (int fault = 1; fault <= 15; ++fault) {
        state.gridFactFault = fault; rejects("WORLD_CAPTURE_TERRAIN_STALE");
    }
    state.gridFactFault = 0;
    const auto reads = state.gridFactReads;
    api.getTerrainGridCaptureFacts = nullptr; rejects("WORLD_CAPTURE_TERRAIN_STALE"); api.getTerrainGridCaptureFacts = GridCaptureFacts;
    QCOMPARE(state.gridFactReads, reads);
    state.gridCapabilityLostDuringCapture = true; rejects("WORLD_CAPTURE_TERRAIN_STALE");
    state.gridCapabilityLostDuringCapture = false; state.gridCapabilityResult = 0; QCOMPARE(state.gridFactReads, reads);
    QCOMPARE(failures.count(), 0); // stale/不匹配是拒绝证据，不是无因程序错误。
    state.advanceGridFrame = true;
    const auto later = viewport.CaptureCompletedFrame(17); QVERIFY(later.Succeeded()); QVERIFY(later.value->terrainGrid);
    QCOMPARE(later.value->terrainGrid->accepted.view.frameCount, later.value->view.identity.frameCount);
    QVERIFY(state.frameCount > later.value->view.identity.frameCount); state.advanceGridFrame = false;
    state.gridFactsResult = -1; rejects("WORLD_CAPTURE_TERRAIN_FAILED"); QCOMPARE(failures.count(), 1);
    state.gridFactsResult = 0;
    QCOMPARE(sealed.accepted.waterQuadCount, 2u); QCOMPARE(sealed.accepted.view.frameCount, capture.value->view.identity.frameCount);
}

// WarVK 光照预览：设了光照覆盖且插件声明 TERRAIN_GRID_UNLIT 时，不含烘焙光照的地表按格式 2 提交，完成帧按同一格式核对；
// 没有覆盖时（预览关着，或地图读不出昼夜模型的常规地表）照旧按格式 1。光照覆盖只替换光向、直射光与环境光，
// 雾与静态阴影仍取地图环境，撤掉覆盖后原样恢复。
void WorldViewportTests::WarVKLightingUsesUnlitGridAndOverridesOnlyLight() {
    BackendState state; active = &state; auto api = backend;
    api.submitTerrainScene = TerrainScene; api.submitTerrainMipScene = TerrainMips;
    api.getTerrainGridCapabilities = GridCapabilities; api.submitTerrainGridFrame = GridSubmit;
    api.getTerrainGridCaptureFacts = GridCaptureFacts; api.getViewportLightingCapabilities = ViewportCaps;
    api.setCameraProjection = Projection; // 视口光照扩展整块提供时才读能力
    api.setEnvironment = EnvironmentValues;
    WorldViewport viewport(nullptr, &api); viewport.resize(320, 240);
    auto fixture = MakeGridFixture(); QVERIFY(fixture.ground); QVERIFY(!fixture.ground->lit);
    QVERIFY(viewport.SetMesh(std::move(fixture.heights), kGridFixtureIndices, 17));
    QVERIFY(viewport.SetPickingTerrain(fixture.terrain, 1, 17)); viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.RendererReady());
    const auto capturedFormat = [&](std::uint32_t expected) {
        const auto capture = viewport.CaptureCompletedFrame(17);
        return capture.Succeeded() && capture.value->terrainGrid && capture.value->terrainGrid->accepted.gridFormat == expected;
    };
    state.viewportCaps = WAR3_RENDER_VIEWPORT_CAP_TERRAIN_GRID_UNLIT; QVERIFY(viewport.HasTerrainGridUnlitSupport());
    QVERIFY(viewport.SetGroundMesh(fixture.ground)); QVERIFY(!viewport.GroundMeshLit());
    QCOMPARE(state.gridSubmitFormat, WAR3_RENDER_TERRAIN_GRID_FETCH_V1); QVERIFY(capturedFormat(1));

    auto environment = std::make_shared<Render::SceneEnvironment>();
    environment->values = {sizeof(War3RenderEnvironmentV2), {0, 0, 1}, {0.5f, 0.5f, 0.5f}, {0.2f, 0.2f, 0.2f},
        WAR3_RENDER_FOG_LINEAR, 100, 900, 0, {0.1f, 0.2f, 0.3f}, 2, 2, -64, -64, 64, 0.5f, nullptr};
    environment->shadow = {0, 255, 128, 64};
    QVERIFY(!viewport.HasLightingOverride());
    QVERIFY(viewport.SetEnvironment(environment)); QCOMPARE(state.environments.size(), std::size_t{1});
    War3RenderEnvironmentV2 light{sizeof(War3RenderEnvironmentV2), {0.6f, 0, 0.8f}, {1.5f, 1.2f, 1}, {0.3f, 0.35f, 0.4f},
        WAR3_RENDER_FOG_EXP, 1, 2, 0.01f, {1, 1, 1}, 0, 0, 0, 0, 0, 0, nullptr};
    QVERIFY(viewport.SetLightingOverride(light)); QVERIFY(viewport.HasLightingOverride());
    QCOMPARE(state.environments.size(), std::size_t{2});
    const auto keepsMapFogAndShadow = [](const War3RenderEnvironmentV2& values, float fogBlue) {
        return values.fogMode == WAR3_RENDER_FOG_LINEAR && values.fogStart == 100 && values.fogEnd == 900
            && values.fogColor[2] == fogBlue && values.shadowWidth == 2 && values.shadowHeight == 2
            && values.shadowDarkness == 0.5f && values.shadow;
    };
    const auto hasLight = [](const War3RenderEnvironmentV2& values, const War3RenderEnvironmentV2& expected) {
        for (std::size_t i = 0; i < 3; ++i)
            if (values.towardLight[i] != expected.towardLight[i] || values.lightColor[i] != expected.lightColor[i]
                || values.ambientColor[i] != expected.ambientColor[i]) return false;
        return true;
    };
    QVERIFY(hasLight(state.environments.back(), light)); QVERIFY(keepsMapFogAndShadow(state.environments.back(), 0.3f));

    // 预览开着：不含光照的地表按格式 2。
    QVERIFY(viewport.SetGroundMesh(fixture.ground));
    QCOMPARE(state.gridSubmitFormat, WAR3_RENDER_TERRAIN_GRID_FETCH_UNLIT_V2); QVERIFY(capturedFormat(2));
    // 已烘焙光照的地表即使插件支持也按格式 1，避免二次打光。
    auto lit = std::make_shared<Render::TerrainGroundMesh>(*fixture.ground); lit->lit = true;
    QVERIFY(viewport.SetGroundMesh(lit)); QVERIFY(viewport.GroundMeshLit());
    QCOMPARE(state.gridSubmitFormat, WAR3_RENDER_TERRAIN_GRID_FETCH_V1); QVERIFY(capturedFormat(1));
    // 插件不支持时照旧按格式 1。
    state.viewportCaps = 0; QVERIFY(!viewport.HasTerrainGridUnlitSupport());
    QVERIFY(viewport.SetGroundMesh(fixture.ground));
    QCOMPARE(state.gridSubmitFormat, WAR3_RENDER_TERRAIN_GRID_FETCH_V1); QVERIFY(capturedFormat(1));
    state.viewportCaps = WAR3_RENDER_VIEWPORT_CAP_TERRAIN_GRID_UNLIT;

    // 地图环境变了（例如重读雾）时仍带着覆盖的光。
    auto foggier = std::make_shared<Render::SceneEnvironment>(*environment); foggier->values.fogColor[2] = 0.6f;
    QVERIFY(viewport.SetEnvironment(foggier));
    QVERIFY(hasLight(state.environments.back(), light)); QVERIFY(keepsMapFogAndShadow(state.environments.back(), 0.6f));
    // 撤掉覆盖后回到地图自己的光；地表重新提交时回到格式 1。
    QVERIFY(viewport.SetLightingOverride(std::nullopt)); QVERIFY(!viewport.HasLightingOverride());
    QVERIFY(hasLight(state.environments.back(), foggier->values)); QVERIFY(keepsMapFogAndShadow(state.environments.back(), 0.6f));
    QVERIFY(viewport.SetGroundMesh(fixture.ground));
    QCOMPARE(state.gridSubmitFormat, WAR3_RENDER_TERRAIN_GRID_FETCH_V1); QVERIFY(capturedFormat(1));
}

void WorldViewportTests::LayeredCaptureBindsAdditionalLayersAndRejectsMalformedReceipts_data() {
    QTest::addColumn<qulonglong>("sourceRevision");
    QTest::newRow("viewport23-source0") << qulonglong{0};
    QTest::newRow("viewport23-source23") << qulonglong{23};
    QTest::newRow("viewport23-source32") << qulonglong{32};
}
void WorldViewportTests::LayeredCaptureBindsAdditionalLayersAndRejectsMalformedReceipts() {
    QFETCH(qulonglong, sourceRevision);
    BackendState state; active = &state;
    auto api = backend; EnableLayers(api);
    WorldViewport viewport(nullptr, &api);
    viewport.resize(320, 240); QVERIFY(Bind(viewport, 23));
    viewport.show(); QApplication::processEvents();
    auto scene = std::make_shared<Render::AnimatedModelScene>();
    scene->sceneVersion = 37; scene->documentRevision = sourceRevision;
    scene->generation = 5; scene->sourceIdentity = "fixture-source-sha";
    auto pose = std::make_shared<Render::AnimationFrame>();
    pose->sceneVersion = 37; pose->contentVersion = 41; pose->documentRevision = sourceRevision;
    QVERIFY(viewport.SetModelLayer(7, scene, pose).Succeeded());
    const auto captured = viewport.CaptureCompletedFrame(23);
    QVERIFY(captured.Succeeded()); QCOMPARE(state.layeredCaptures, 1);
    QCOMPARE(captured.value->modelLayersRevision, state.layersRevision);
    QCOMPARE(captured.value->modelLayers.size(), std::size_t{1});
    QCOMPARE(captured.value->modelLayers.front().layerId, std::uint64_t{7});
    QCOMPARE(captured.value->modelLayers.front().skin.frameCount, captured.value->view.identity.frameCount);
    QCOMPARE(captured.value->modelLayerFrames.front().get(), pose.get());
    QCOMPARE(captured.value->documentRevision, std::uint64_t{23});
    QCOMPARE(captured.value->modelLayerFrames.front()->documentRevision, std::uint64_t{sourceRevision});
    // 不同编号空间合法，但同一来源的错误修订不能进入桥；失败保留原绑定。
    auto wrongSource = std::make_shared<Render::AnimationFrame>(*pose);
    ++wrongSource->documentRevision; ++wrongSource->contentVersion;
    QVERIFY(!viewport.SetModelLayer(7, scene, wrongSource).Succeeded());
    QVERIFY(!viewport.UpdateModelLayer(7, wrongSource).Succeeded());
    // 畸形回执必须拒绝，不能退回不含选择圈的普通帧。
    const auto rejected = [&] {
        const auto result = viewport.CaptureCompletedFrame(23);
        return !result.Succeeded() && result.diagnostics.front().code == "WORLD_CAPTURE_LAYER_STALE";
    };
    state.shortLayerWorld = true; QVERIFY(rejected()); state.shortLayerWorld = false;
    state.shortLayerSkin = true; QVERIFY(rejected()); state.shortLayerSkin = false;
    state.inactiveLayerSkin = true; QVERIFY(rejected()); state.inactiveLayerSkin = false;
    ++state.layers.front().skin.contentVersion; QVERIFY(rejected()); --state.layers.front().skin.contentVersion;
    state.layers.push_back(state.layers.front()); QVERIFY(rejected()); state.layers.pop_back();
    ++scene->documentRevision; QVERIFY(rejected()); --scene->documentRevision;
    ++pose->documentRevision; QVERIFY(rejected()); --pose->documentRevision;
    ++scene->generation; QVERIFY(rejected()); --scene->generation;
    scene->sourceIdentity = "different-source-sha"; QVERIFY(rejected()); scene->sourceIdentity = "fixture-source-sha";
    state.staleCaptureCamera = true;
    QVERIFY(!viewport.CaptureCompletedFrame(23).Succeeded()); state.staleCaptureCamera = false;
    QVERIFY(viewport.CaptureCompletedFrame(23).Succeeded());
    QCOMPARE(state.layeredCaptures, state.captures); // 每次均经过层读回，无失败回退。
    // 父场景变化后旧层必须拒绝；插件清空该父的层后，宿主移除也释放拥有的来源。
    ++state.editor.target.modelEpoch;
    QVERIFY(rejected());
    state.layers.clear(); ++state.layersRevision;
    std::weak_ptr<const Render::AnimatedModelScene> oldSource = scene;
    scene.reset();
    QVERIFY(viewport.RemoveModelLayer(7).Succeeded());
    QVERIFY(oldSource.expired());
    const auto cleared = viewport.CaptureCompletedFrame(23);
    QVERIFY(cleared.Succeeded()); QVERIFY(cleared.value->modelLayers.empty());
}

void WorldViewportTests::ModelOnlyCompletedFrameKeepsSceneAndCameraBinding() {
    BackendState state; active = &state;
    auto modelBackend = backend;
    modelBackend.submitModelScene = ModelScene;
    WorldViewport viewport(nullptr, &modelBackend);
    viewport.resize(320, 240);
    viewport.ClearMesh(31);
    viewport.show(); QApplication::processEvents();
    QCOMPARE(viewport.VertexCount(), std::size_t{0});
    const auto empty = viewport.CaptureCompletedFrame(31);
    QVERIFY(!empty.Succeeded());
    QCOMPARE(empty.diagnostics.front().code, std::string("WORLD_CAPTURE_UNAVAILABLE"));
    QCOMPARE(state.captures, 0);

    auto scene = std::make_shared<Render::WorldModelScene>();
    scene->vertices = {{-1, -1, 0, 0, 0, 1, 0, 0}, {1, -1, 0, 0, 0, 1, 1, 0},
        {0, 1, 0, 0, 0, 1, 0.5f, 1}};
    scene->indices = {0, 1, 2};
    scene->layers = {{WAR3_RENDER_MODEL_NO_TEXTURE, 0, 0, 1}};
    scene->meshes = {{0, 3, 0, 0, 1}};
    scene->models = {{0, 1}};
    scene->instances = {{0, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, {1, 1, 1}}};
    QVERIFY(viewport.SetModelScene(scene));
    QCOMPARE(state.modelInstances, std::uint32_t{1});
    auto requested = viewport.Camera();
    requested.targetX = 9;
    QVERIFY(viewport.SetCamera(requested, 31).Succeeded());

    const auto captured = viewport.CaptureCompletedFrame(31);
    QVERIFY(captured.Succeeded());
    QCOMPARE(captured.value->documentRevision, std::uint64_t{31});
    QCOMPARE(captured.value->view.identity.sceneEpoch, state.sceneEpoch);
    QCOMPARE(captured.value->view.identity.viewEpoch, state.viewEpoch);
    QCOMPARE(captured.value->camera.targetX, requested.targetX);
    QCOMPARE(state.captures, 1);

    state.modelUploadFailed = true;
    const auto failedUpload = viewport.CaptureCompletedFrame(31);
    QVERIFY(!failedUpload.Succeeded());
    QCOMPARE(failedUpload.diagnostics.front().code, std::string("WORLD_CAPTURE_MODEL_UPLOAD"));
    state.modelUploadFailed = false;

    const auto wrongRevision = viewport.CaptureCompletedFrame(32);
    QVERIFY(!wrongRevision.Succeeded());
    QCOMPARE(wrongRevision.diagnostics.front().code, std::string("WORLD_CAPTURE_REVISION"));
    QCOMPARE(state.captures, 2);
    state.staleCaptureScene = true;
    const auto staleScene = viewport.CaptureCompletedFrame(31);
    QVERIFY(!staleScene.Succeeded());
    QCOMPARE(staleScene.diagnostics.front().code, std::string("WORLD_CAPTURE_FRAME_STALE"));
    state.staleCaptureScene = false;
    state.staleCaptureCamera = true;
    const auto staleCamera = viewport.CaptureCompletedFrame(31);
    QVERIFY(!staleCamera.Succeeded());
    QCOMPARE(staleCamera.diagnostics.front().code, std::string("WORLD_CAPTURE_FRAME_STALE"));
    state.staleCaptureCamera = false;

    QVERIFY(viewport.SetModelScene(nullptr));
    const auto cleared = viewport.CaptureCompletedFrame(31);
    QVERIFY(!cleared.Succeeded());
    QCOMPARE(cleared.diagnostics.front().code, std::string("WORLD_CAPTURE_UNAVAILABLE"));
}

void WorldViewportTests::RejectedModelSceneKeepsCpuSceneAndSelection() {
    BackendState state; active = &state;
    auto modelBackend = backend;
    modelBackend.submitModelScene = ModelScene;
    modelBackend.updateModelInstances = ModelInstances;
    auto original = std::make_shared<Render::WorldModelScene>();
    original->instances.resize(1);
    auto replacement = std::make_shared<Render::WorldModelScene>();
    replacement->instances.resize(2);

    WorldViewport viewport(nullptr, &modelBackend);
    viewport.resize(320, 240);
    QVERIFY(Bind(viewport, 19));
    viewport.show(); QApplication::processEvents();
    QVERIFY(viewport.SetModelScene(original));
    QCOMPARE(state.modelInstances, std::uint32_t{1});
    viewport.SetSelectedInstance(0);

    state.rejectModels = true;
    QVERIFY(!viewport.SetModelScene(replacement));
    QVERIFY(viewport.HasModelScene());
    QVERIFY(viewport.SelectedInstance().has_value());
    QCOMPARE(*viewport.SelectedInstance(), std::uint32_t{0});
    QCOMPARE(state.modelInstances, std::uint32_t{1});
    QVERIFY(!viewport.SetModelScene(nullptr));
    QVERIFY(viewport.HasModelScene());
    QVERIFY(viewport.SelectedInstance().has_value());

    state.rejectModels = false;
    QVERIFY(viewport.UpdateModelInstances());
    QCOMPARE(state.updatedModelInstances, std::uint32_t{1}); // 仍从旧 CPU 场景取实例。
    QVERIFY(viewport.SetModelScene(replacement));
    QCOMPARE(state.modelInstances, std::uint32_t{2});
    QVERIFY(!viewport.SelectedInstance().has_value());
    viewport.SetSelectedInstance(1);
    QVERIFY(viewport.SetModelScene(nullptr));
    QVERIFY(!viewport.HasModelScene());
    QVERIFY(!viewport.SelectedInstance().has_value());
    QCOMPARE(state.modelInstances, std::uint32_t{0});

    WorldViewport unsupported(nullptr, &backend);
    unsupported.SetSelectedInstance(0);
    QVERIFY(!unsupported.SetModelScene(original));
    QVERIFY(!unsupported.HasModelScene());
    QVERIFY(unsupported.SelectedInstance().has_value());
}

void WorldViewportTests::AnimationPauseStepAndCaptureStayBound() {
    using namespace War3Map::Render;
    BackendState state; active = &state;
    auto api = backend;
    api.submitModelScene = ModelScene;
    api.submitSkinnedModelScene = SkinScene; api.updateSkinMatrices = SkinUpdate;
    api.getSkinStatus = SkinStatus; api.captureSkinnedFrameRgba = SkinCapture;
    EditorPresentationFixture<BackendState>::Enable(api, state.editor);
    WorldViewport viewport(nullptr, &api);
    viewport.resize(320, 240); QVERIFY(Bind(viewport, 99));
    auto terrain = std::make_shared<MapData::TerrainGridSnapshot>();
    terrain->header.width = terrain->header.height = 2; terrain->header.offset = {-64, -64};
    terrain->minimum = {-64, -64, 0}; terrain->maximum = {64, 64, 0};
    terrain->vertices.resize(4); terrain->tiles.push_back({{0, 1, 2, 3}});
    for (std::size_t i = 0; i < 4; ++i)
        terrain->vertices[i].position = {i & 1 ? 64.0f : -64.0f, i & 2 ? 64.0f : -64.0f, 0};
    QVERIFY(viewport.SetPickingTerrain(terrain, 1, 99));
    viewport.show(); QApplication::processEvents();
    {
        QSignalSpy hovered(&viewport, &WorldViewport::PlacementHovered);
        QSignalSpy lost(&viewport, &WorldViewport::PlacementHoverLost);
        QEvent firstLeave(QEvent::Leave); QApplication::sendEvent(&viewport, &firstLeave);
        viewport.SetPlacing(true);
        QMouseEvent firstMove(QEvent::MouseMove, QPointF(160, 120), QPointF(160, 120),
            Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &firstMove);
        QVERIFY(!hovered.isEmpty()); // 首次落点不等待50ms周期，仍来自已完成视图。
        QVERIFY(viewport.HoverCoordinate());
        auto camera = viewport.Camera(); camera.targetX += 1;
        QVERIFY(viewport.SetCamera(camera, 99).Succeeded());
        QVERIFY(!viewport.HoverCoordinate()); // 旧坐标不可用于新镜头的正式摆放。
        QCOMPARE(lost.size(), 0); // 等待新回执时保留最后有效预览。
        QEvent leave(QEvent::Leave); QApplication::sendEvent(&viewport, &leave);
        QCOMPARE(lost.size(), 1); // 即使精确坐标已清空，真离开仍移除预览。
        viewport.SetPlacing(false);
    }
    auto bytes = AnimationTest::Bytes();
    const auto track = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()).find("KGTR");
    QVERIFY(track != std::string_view::npos);
    // 有限输入的局部奇异继承：首段零缩放，200ms后恢复单位缩放。
    // 原版首末缺键合法；NaN则会被parser提前拒绝，均不能充当此运行期夹具。
    const auto patch = [&](std::size_t at, std::uint32_t value) { std::memcpy(bytes.data() + at, &value, 4); };
    patch(track + 8, 0); patch(track + 32, 200); patch(track + 48, 1000); patch(track + 20, 0);
    for (const auto offset : {24u, 28u, 36u, 40u, 44u, 52u, 56u, 60u, 68u, 72u, 76u}) patch(track + offset, 0x3f800000u);
    const auto bone = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()).find("BONE");
    QVERIFY(bone != std::string_view::npos); patch(bone + 100, 2); patch(track, 0x4353474bu);
    AnimationInstanceSpec spec; spec.identity = {1, 8}; spec.hostKey = "preview-1";
    spec.model.modelPath = "synthetic.mdx"; spec.action = "Stand"; spec.elapsedMs = 500;
    spec.model.scale = {0.1f, 0.1f, 0.1f}; spec.model.position = {-0.8f, -0.5f, 0.1f}; // 真三角覆盖顶视中心。
    std::array specs{spec, spec}; specs[1].identity.value = 2; specs[1].hostKey = "preview-2";
    specs[0].elapsedMs = 100;
    AnimationLimits limits; limits.retainUnsupportedStatic = true;
    auto service = ModelAnimationService::Create({8, 99, "Qt-synthetic"}, specs,
        [&](auto path, auto) -> Result<AnimationResource> {
            if (path != "synthetic.mdx") return Result<AnimationResource>::Failure("Test", "RESOURCE_NOT_FOUND", "原创模型没有游戏贴图。");
            return Result<AnimationResource>::Success({bytes, "synthetic", std::string(64, 'a')});
        }, limits);
    QVERIFY2(service.Succeeded(), service.diagnostics.empty() ? "Animation service has no diagnostics" : service.diagnostics.front().code.c_str());
    AnimationAdvance initial;
    initial.worldView = viewport.AnimationViewSnapshot();
    initial.worldCamera = AnimationWorldCamera(initial.worldView->camera);
    auto first = (*service.value)->Prepare(nullptr, initial); QVERIFY(first.Succeeded());
    bool current = true;
    WorldAnimationPlayer player(viewport);
    QVERIFY(player.Install(*service.value, *first.value, {}, [&] { return current; }));
    QVERIFY(player.Playing()); player.SetPlaying(false); // 首次可见安装自动播放；下方精确帧断言显式暂停。
    const auto capture = viewport.CaptureCompletedFrame(99);
    QVERIFY(capture.Succeeded()); QVERIFY(capture.value->skin.has_value()); QVERIFY(capture.value->animation);
    QCOMPARE(capture.value->skin->contentVersion, capture.value->animation->contentVersion);
    QCOMPARE(capture.value->animation->poses.front().identity.value, std::uint64_t{1});
    QCOMPARE(capture.value->animation->hiddenInstances, std::size_t{1});
    QCOMPARE(player.Picking()->instances.size(), std::size_t{1});
    QCOMPARE(player.Picking()->instanceRequests.front(), std::uint32_t{1});
    QSignalSpy picked(&viewport, &WorldViewport::RequestClicked);
    const auto fullApiSize = api.structSize;
    api.structSize = static_cast<std::uint32_t>(offsetof(War3RenderPluginApiV2, getEditorCompletedFrame));
    QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
    QCOMPARE(picked.size(), qsizetype{0});
    QVERIFY(viewport.HoverText().contains(QStringLiteral("缺少同帧姿势/显隐绘制回执"))); // 旧尾部不回退 AABB/像素辅助。
    api.structSize = fullApiSize; Frame(&state);
    QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
    // 请求 0 采样失败（前 200ms 零缩放）只能是排在最后的边界级；先轮到可见的来源请求 1。
    QCOMPARE(picked.size(), qsizetype{1}); QCOMPARE(picked.first()[0].toInt(), 1);
    // 同一点再单击（起点是请求 1）轮换到采样失败的请求 0：它不在点选表里，只有排在最后的边界级。
    viewport.SetClickCycleAnchor(1u); picked.clear();
    QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
    QCOMPARE(picked.size(), qsizetype{1}); QCOMPARE(picked.first()[0].toInt(), 0);
    viewport.SetClickCycleAnchor(std::nullopt);
    // 框选按名册：请求 0 这一帧不在点选表里，摆放中心在框内照样选中（下面全部可见时再框一次，结果相同）。
    QCOMPARE(viewport.PickTableCount(), std::size_t{1}); QCOMPARE(viewport.ModelInstanceCount(), std::size_t{2});
    QSignalSpy phaseBox(&viewport, &WorldViewport::RequestsBoxSelected);
    {
        QTest::mousePress(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
        QMouseEvent move(QEvent::MouseMove, QPointF(300, 220), QPointF(300, 220), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &move);
        QTest::mouseRelease(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(300, 220));
    }
    QTRY_COMPARE(phaseBox.size(), qsizetype{1}); // 完成帧未到时框选会等一帧再判定
    QCOMPARE(qvariant_cast<QVector<int>>(phaseBox.first()[0]), (QVector<int>{0, 1}));
    api.getFrameMetrics = [](War3RendererHandle h, std::uint64_t after, War3RenderFrameMetricsV2* records,
        std::uint32_t capacity, War3RenderFrameMetricsPageV2* page) -> std::int32_t {
        if (static_cast<BackendState*>(h)->redrawOnCompleted) Frame(h);
        return EditorPresentationFixture<BackendState>::Metrics(h, after, records, capacity, page);
    };
    state.redrawOnCompleted = true; picked.clear();
    QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
    QCOMPARE(picked.size(), qsizetype{1}); // 相同内容的重绘不能废弃查询。
    state.redrawOnCompleted = false; picked.clear();
    state.freezeCompletedDraw = true;
    auto waitingCamera = viewport.Camera(); waitingCamera.targetX += 1;
    QVERIFY(viewport.SetCamera(waitingCamera, 99).Succeeded()); // 旧完成的相机确实失效，不能只设置pending布尔。
    QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
    QCOMPARE(picked.size(), qsizetype{0}); state.freezeCompletedDraw = false; Frame(&state);
    QTRY_COMPARE(picked.size(), qsizetype{1}); // 不必再点一次，等待真实完成回执。
    state.freezeCompletedDraw = true;
    const auto visibleContent = state.editor.completed.skin.contentVersion;
    player.Step(); QTRY_VERIFY(player.Frame()->contentVersion > visibleContent);
    QCOMPARE(state.editor.completed.skin.contentVersion, visibleContent); // 最新CPU已经推进，真正显示的姿势仍保留。
    picked.clear(); QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
    QCOMPARE(picked.size(), qsizetype{1}); QCOMPARE(picked.first()[0].toInt(), 1); // 显示中的姿势里请求 0 仍零缩放
    state.freezeCompletedDraw = false; Frame(&state);
    {
        // 点选历史只留仍可能在屏幕上的帧：比最近一次成功呈现的完成帧更旧的历史随下一帧接收退回，
        // 不靠三帧上限挤出；显示中的帧与尚未画完的新帧都保留，渲染滞后时点选仍对准屏幕上的姿势。
        using History = WorldViewportPickHistoryTestAccess;
        const auto shown = state.editor.completed.skin.contentVersion;
        state.freezeCompletedDraw = true;
        player.Step(); QTRY_VERIFY(player.Frame()->contentVersion > shown);
        QCOMPARE(History::Count(viewport), std::size_t{2}); // 屏幕上的一帧 + 刚接收的一帧，更早的已退回。
        QCOMPARE(History::Borrow(viewport, 0)->contentVersion, shown);
        QCOMPARE(History::Borrow(viewport, 1).get(), viewport.AnimationTarget().get());
        const auto lagging = player.Frame()->contentVersion;
        player.Step(); QTRY_VERIFY(player.Frame()->contentVersion > lagging);
        QCOMPARE(History::Count(viewport), std::size_t{3}); // 新帧都没画完，屏幕上的帧仍保留。
        QCOMPARE(History::Borrow(viewport, 0)->contentVersion, shown);
        picked.clear(); QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
        QCOMPARE(picked.size(), qsizetype{1});
        state.freezeCompletedDraw = false; Frame(&state);
        picked.clear(); QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
        QCOMPARE(picked.size(), qsizetype{1});

        // 点选正读着选中的历史帧时新帧到达：裁剪只放手历史这一份引用，帧要等点选放手才回帧池，
        // 期间不会被再借出、改写。（点选与接收新帧本就都在界面线程串行执行，这里用持有引用模拟点选未结束。）
        auto held = History::HoldPickFrame(viewport); QVERIFY(held); QVERIFY(!held->groups.empty());
        const auto heldVersion = held->contentVersion;
        const auto heldElapsed = held->states.front().elapsedMs;
        const QByteArray heldGroups(reinterpret_cast<const char*>(held->groups.data()),
            static_cast<qsizetype>(held->groups.size() * sizeof(held->groups.front())));
        for (int step = 0; step < 4; ++step) {
            const auto before = player.Frame()->contentVersion;
            player.Step(); QTRY_VERIFY(player.Frame()->contentVersion > before); Frame(&state);
            QVERIFY(player.Frame().get() != held.get()); // 被持有的帧没有被帧池再借出。
        }
        QCOMPARE(History::Count(viewport), std::size_t{2}); // 历史里只剩显示中的帧与最新帧，held 已退出历史。
        for (std::size_t i = 0; i < History::Count(viewport); ++i) QVERIFY(History::Borrow(viewport, i).get() != held.get());
        QCOMPARE(held->contentVersion, heldVersion); // 持有期间内容未被改写。
        QCOMPARE(held->states.front().elapsedMs, heldElapsed);
        QCOMPARE(QByteArray(reinterpret_cast<const char*>(held->groups.data()),
            static_cast<qsizetype>(held->groups.size() * sizeof(held->groups.front()))), heldGroups);
        held.reset(); // 点选结束放手后帧才回帧池，可以再被借出。
        const auto afterRelease = player.Frame()->contentVersion;
        player.Step(); QTRY_VERIFY(player.Frame()->contentVersion > afterRelease); Frame(&state);
        picked.clear(); QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
        QCOMPARE(picked.size(), qsizetype{1});

        // 窗口被遮挡（每次 Present 都是 DXGI_STATUS_OCCLUDED）：成功呈现的完成帧滑出最近四条后，
        // 以最近画完的帧为准裁剪，历史回到“画完的一帧 + 新帧”；遮挡期间点选照旧不可用，取消遮挡画完即恢复。
        state.editor.occluded = true; state.editor.presentResult = 0x087A0001;
        for (int step = 0; step < 5; ++step) {
            const auto before = player.Frame()->contentVersion;
            player.Step(); QTRY_VERIFY(player.Frame()->contentVersion > before); Frame(&state);
        }
        const auto occludedLatest = player.Frame()->contentVersion;
        const auto beforeStep = occludedLatest;
        player.Step(); QTRY_VERIFY(player.Frame()->contentVersion > beforeStep);
        QCOMPARE(History::Count(viewport), std::size_t{2});
        QCOMPARE(History::Borrow(viewport, 0)->contentVersion, occludedLatest);
        // 一直遮挡：重试到上限后放弃，选取提示写明没选中及原因，不静默丢掉这次单击。
        picked.clear(); QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
        QTRY_VERIFY_WITH_TIMEOUT(viewport.SelectionText().startsWith(QStringLiteral("这次单击没有选中：")), 5000);
        QVERIFY(viewport.SelectionText().contains(QStringLiteral("画面被遮挡或窗口不可见")));
        QCOMPARE(picked.size(), qsizetype{0});
        QVERIFY(viewport.HoverText() != QStringLiteral("等待当前姿势完成绘制后选取…"));
        // 等待中窗口被隐藏：中止并写明原因，不停在“等待……”。
        picked.clear(); QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
        viewport.hide();
        QTRY_COMPARE(viewport.SelectionText(), QStringLiteral("这次单击没有选中：窗口不可见"));
        QCOMPARE(picked.size(), qsizetype{0});
        viewport.show(); QApplication::processEvents();
        // 新的一次单击重新等待；取消遮挡后在第一张成功呈现的完成帧上完成。
        picked.clear(); QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
        QCOMPARE(picked.size(), qsizetype{0});
        state.editor.occluded = false; state.editor.presentResult = 0; Frame(&state);
        QTRY_COMPARE(picked.size(), qsizetype{1}); // 等待中的点选在第一张成功呈现的完成帧上完成。
        // 上面多推的帧让第二个实例越过动作循环进入零缩放段；拨回它的原播放时间，后续断言沿用原夹具时间线。
        AnimationEdit rewind; rewind.identity = specs[1].identity; rewind.elapsedMs = 500; player.Edit(rewind);
        QTRY_VERIFY(std::any_of(player.Frame()->states.begin(), player.Frame()->states.end(), [&](const auto& instance) {
            return instance.identity.value == specs[1].identity.value && instance.elapsedMs == 500; }));
        Frame(&state);
    }
    QSignalSpy boxed(&viewport, &WorldViewport::RequestsBoxSelected);
    QTest::mousePress(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
    QMouseEvent boxMove(QEvent::MouseMove, QPointF(300, 220), QPointF(300, 220), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &boxMove);
    QTest::mouseRelease(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(300, 220));
    QCOMPARE(boxed.size(), qsizetype{1}); QVERIFY(!qvariant_cast<QVector<int>>(boxed.first()[0]).empty());
    state.staleSkin = true;
    QVERIFY(!viewport.CaptureCompletedFrame(99).Succeeded());
    state.staleSkin = false;
    AnimationEdit edit; edit.identity = specs[0].identity; edit.elapsedMs = 500;
    player.Edit(edit);
    QTRY_VERIFY(player.Frame() && player.Frame()->hiddenInstances == 0);
    {
        // 两个实例都可见的相位：点选表和名册一样大，框选结果与采样失败相位逐项相同。
        Frame(&state);
        QTRY_COMPARE(viewport.PickTableCount(), std::size_t{2});
        QSignalSpy visibleBox(&viewport, &WorldViewport::RequestsBoxSelected);
        {
            QTest::mousePress(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
            QMouseEvent move(QEvent::MouseMove, QPointF(300, 220), QPointF(300, 220), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&viewport, &move);
            QTest::mouseRelease(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(300, 220));
        }
        QTRY_COMPARE(visibleBox.size(), qsizetype{1});
        QCOMPARE(qvariant_cast<QVector<int>>(visibleBox.first()[0]), (QVector<int>{0, 1}));
    }
    const auto beforePlay = state.matrixUploads;
    player.SetPlaying(true);
    QTRY_VERIFY(state.matrixUploads > beforePlay);
    player.SetPlaying(false);
    const auto paused = player.Frame(); const auto uploads = state.matrixUploads;
    QTest::qWait(120); // 正在返回的 worker 也不能在暂停后提交。
    QCOMPARE(state.matrixUploads, uploads);
    player.Step();
    QTRY_VERIFY(player.Frame()->contentVersion > paused->contentVersion);
    QCOMPARE(player.Frame()->states.front().elapsedMs, paused->states.front().elapsedMs + 33);
    QCOMPARE(state.skinUploads, std::uint64_t{1});

    const auto picking = player.Picking();
    viewport.SetSelectedInstance(1);
    edit.elapsedMs = 100;
    player.Edit(edit);
    QTRY_VERIFY(player.Frame() && player.Frame()->hiddenInstances == 1);
    QCOMPARE(player.Frame()->animatedInstances, std::size_t{1});
    QCOMPARE(player.Picking(), picking); // 宿主持有的同一轻量场景必须同步过滤。
    QCOMPARE(picking->instances.size(), std::size_t{1});
    QCOMPARE(picking->instanceRequests.front(), std::uint32_t{1});
    QCOMPARE(viewport.SelectedInstance(), std::optional<std::uint32_t>{0});
    const auto hiddenFrame = player.Frame();
    QVERIFY(hiddenFrame->poses.front().hidden);
    QCOMPARE(hiddenFrame->poses.front().rejection.code, War3RenderCore::Code::PoseInheritanceSingular);
    {
        // 后台预先整理的点选列表与界面线程原地计算逐项相同；占位快照绑定同一帧。
        const auto scene = (*service.value)->Scene();
        WorldViewport::AnimationFramePreparation prepared;
        WorldViewport::PrepareAnimationFrame(scene, *hiddenFrame, prepared);
        WorldModelScene inPlace; AnimationPickingInstances(*scene, *hiddenFrame, inPlace);
        QVERIFY(prepared.scene == scene);
        QCOMPARE(prepared.picking.instanceRequests, inPlace.instanceRequests);
        QCOMPARE(prepared.picking.skippedInstances, inPlace.skippedInstances);
        QCOMPARE(prepared.picking.instances.size(), inPlace.instances.size());
        QVERIFY(std::equal(prepared.picking.instances.begin(), prepared.picking.instances.end(), inPlace.instances.begin(),
            [](const auto& a, const auto& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }));
        QVERIFY(prepared.bugSnapshot && prepared.bugSnapshot->Succeeded());
        QCOMPARE(prepared.bugSnapshot->value->contentVersion, hiddenFrame->contentVersion);
        WorldViewport::PrepareAnimationFrame(nullptr, *hiddenFrame, prepared);
        QVERIFY(!prepared.scene && !prepared.bugSnapshot); // 没有场景时不准备，界面线程照常计算。
    }
    QVERIFY(!viewport.UpdateAnimationFrame(hiddenFrame, picking)); // 旧内容版本仍被拒绝。

    edit.elapsedMs = 500;
    player.Edit(edit);
    QTRY_VERIFY(player.Frame() && player.Frame()->hiddenInstances == 0);
    QCOMPARE(picking->instances.size(), std::size_t{2});
    QCOMPARE(viewport.SelectedInstance(), std::optional<std::uint32_t>{1});

    // 宿主拖动适配：临时变换经服务接受；隐藏取消按稳定身份恢复，不能倒退到旧时间。
    const auto dragOrigin = player.Frame()->states[0].transform;
    int cancelled = 0;
    std::shared_ptr<const AnimationFrame> cancelledFrame;
    const auto cancelConnection = connect(&viewport, &WorldViewport::MoveCancelled, &player, [&] {
        ++cancelled;
        cancelledFrame = viewport.AnimationTarget();
        AnimationEdit rollback; rollback.identity = specs[0].identity; rollback.transform = dragOrigin;
        player.Edit(std::move(rollback));
    });
    viewport.SetSelectedInstance(0);
    Frame(&state); // 只有 Draw 接受当前姿势/显隐后，拖动才可精确命中。
    QTest::mousePress(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
    QMouseEvent move(QEvent::MouseMove, QPointF(180, 120), QPointF(180, 120), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &move);
    QVERIFY(viewport.Moving());
    picking->instances[0].transform[3] += 25;
    QVERIFY(viewport.UpdateModelInstances());
    QTRY_VERIFY(player.Frame()->states[0].transform[3] == dragOrigin[3] + 25);
    const auto dragged = player.Frame();
    edit.elapsedMs = 100;
    AnimationAdvance hide; hide.edits.push_back(edit);
    const auto candidate = (*service.value)->Prepare(dragged.get(), hide);
    QVERIFY(candidate.Succeeded());
    state.rejectModels = true;
    QVERIFY(!viewport.UpdateAnimationFrame(*candidate.value, picking));
    QCOMPARE(viewport.LastAnimationFailure().diagnostics.front().code, std::string("ANIMATION_UPDATE_REJECTED"));
    QVERIFY(viewport.Moving()); QCOMPARE(cancelled, 0);
    QCOMPARE(viewport.AnimationTarget(), dragged); QCOMPARE(picking->instances.size(), std::size_t{2});
    QVERIFY(!player.Install(*service.value, *first.value, {}, [&] { return current; }));
    QVERIFY(player.Ready()); QCOMPARE(player.Frame(), dragged); QCOMPARE(player.Picking(), picking);
    QVERIFY(viewport.ModelPresentationCurrent()); // 同来源新场景提交失败不能先 Clear 原播放器。
    QSignalSpy animationMessage(&player, &WorldAnimationPlayer::Message);
    player.Edit(edit);
    WORLD_WAIT_IDLE(player);
    QVERIFY(player.Ready()); QVERIFY(!player.Playing()); QCOMPARE(player.Frame(), dragged);
    QVERIFY(viewport.ModelPresentationCurrent());
    QVERIFY(std::any_of(animationMessage.begin(), animationMessage.end(), [](const auto& row) {
        return row.front().toString().contains(QStringLiteral("ANIMATION_UPDATE_REJECTED"));
    }));
    state.rejectModels = false;
    state.nextSkinUpdateDelayMs = 550;
    player.SetPlaying(true);
    player.Edit(edit);
    QTRY_COMPARE(cancelled, 1);
    WORLD_WAIT_IDLE(player);
    QVERIFY(player.Playing()); // 合法慢帧只降频，拖动补偿仍继续提交。
    player.SetPlaying(false); WORLD_WAIT_IDLE(player);
    // 550ms 提交后的实时时钟允许继续推进；隐藏必须绑定实际取消拖动的帧，不能要求更晚的当前帧仍隐藏。
    QVERIFY(cancelledFrame && cancelledFrame->poses[0].hidden);
    QCOMPARE(cancelledFrame->states[0].elapsedMs, std::uint64_t{100});
    QVERIFY(player.Frame()->states[0].elapsedMs >= cancelledFrame->states[0].elapsedMs);
    QVERIFY(player.Frame()->states[0].elapsedMs >= std::uint64_t{100});
    QCOMPARE(player.Frame()->states[0].transform, dragOrigin);
    QVERIFY(!player.Playing());
    QVERIFY(!viewport.Moving());
    disconnect(cancelConnection);
    QTest::mouseRelease(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(180, 120));
    // 550ms 慢提交后两实例时钟已独立推进；恢复共同合法姿势须显式绑定两者。
    edit.elapsedMs = 500; auto restorePeer = edit; restorePeer.identity = specs[1].identity;
    player.EditMany({edit, restorePeer});
    QTRY_VERIFY(player.Frame()->states[0].elapsedMs == 500 && player.Frame()->states[1].elapsedMs == 500);
    QCOMPARE(player.Frame()->hiddenInstances, std::size_t{0});
    QCOMPARE(picking->instances[0].transform[3], dragOrigin[3]);

    edit.elapsedMs = 100; player.Edit(edit);
    edit.identity = specs[1].identity; player.Edit(edit);
    QTRY_VERIFY(player.Frame() && player.Frame()->hiddenInstances == 2);
    QVERIFY(picking->instances.empty()); QVERIFY(picking->instanceRequests.empty());
    QVERIFY(!viewport.SelectedInstance().has_value());
    player.SetPlaying(true);
    QTRY_VERIFY(player.Frame() && player.Frame()->hiddenInstances == 0); // 全隐藏仍推进到合法区间。
    player.SetPlaying(false); WORLD_WAIT_IDLE(player);
    QCOMPARE(picking->instances.size(), std::size_t{2});
    QCOMPARE(state.skinUploads, std::uint64_t{1});
    const auto pausedBeforeHide=player.Frame();
    viewport.hide(); QTest::qWait(100); viewport.show(); QApplication::processEvents();
    QVERIFY(!player.Playing()); QCOMPARE(player.Frame(),pausedBeforeHide);
    player.Clear();
    QVERIFY(player.Install(*service.value,*first.value,{},[&]{return current;}));
    QVERIFY(!player.Playing()); // 用户暂停也跨场景重建保留。
    player.SetPlaying(true); QTRY_VERIFY(player.Frame()->contentVersion>1);
    viewport.hide(); QVERIFY(!player.Playing());
    const auto hidden=player.Frame(); QTest::qWait(100); QCOMPARE(player.Frame(),hidden);
    player.Clear();
    QVERIFY(player.Install(*service.value,*first.value,{},[&]{return current;}));
    QVERIFY(!player.Playing()); // 隐藏安装不推进时间，保留播放意图。
    viewport.show(); QTRY_VERIFY(player.Playing());
    QTRY_VERIFY(player.Frame()->contentVersion>1);
    player.SetPlaying(false); WORLD_WAIT_IDLE(player);
    const auto phase=WorldStandStartMs("units:0:hfoo:17",1000);
    QVERIFY(phase<1000); QCOMPARE(WorldStandStartMs("units:0:hfoo:17",1000),phase);
    QVERIFY(WorldStandStartMs("units:1:hfoo:18",1000)!=phase);
    QCOMPARE(WorldStandStartMs("units:0:hfoo:17",0),std::uint64_t{0});
    WorldAnimationViewContractChecks::PausedViewReplay(viewport,player);
    // 离屏调度用可证明边界的原始模型；继承剥离夹具必须保持未知边界。
    auto bounded = ModelAnimationService::Create({8,99,"Qt-bounded-offscreen"}, specs,
        [](auto,auto) { return Result<AnimationResource>::Success({AnimationTest::Bytes(),"synthetic",std::string(64,'b')}); }, limits);
    QVERIFY(bounded.Succeeded());
    initial.worldView=viewport.AnimationViewSnapshot(); initial.worldCamera=AnimationWorldCamera(initial.worldView->camera);
    auto boundedFirst=(*bounded.value)->Prepare(nullptr,initial); QVERIFY(boundedFirst.Succeeded());
    QCOMPARE((*boundedFirst.value)->visibilityUnknownInstances,std::size_t{0});
    QVERIFY(player.Install(*bounded.value,*boundedFirst.value,{},[&]{return current;}));
    WorldAnimationViewContractChecks::MovingViewKeepsScheduling(viewport,player);
    WorldAnimationPlaybackContractChecks::ResumeDuringPausedWork(player);
    WorldAnimationPlaybackContractChecks::PlaybackClockKeepsTime();
    WorldAnimationPlaybackContractChecks::ChainSkipsOnRevoke(player);
    WorldAnimationViewContractChecks::OffscreenKeepsScheduling(viewport,player);
    const auto frozen = viewport.AnimationTarget(); const auto frozenUploads = state.skinUploads;
    current = false; player.SetPlaying(true);
    QVERIFY(!player.Ready()); QVERIFY(viewport.HasAnimationScene());
    QCOMPARE(viewport.AnimationTarget(), frozen); QCOMPARE(state.skinUploads, frozenUploads);
    QVERIFY(!viewport.ModelPresentationCurrent()); picked.clear(); Frame(&state);
    QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, QPoint(160, 120));
    QVERIFY(picked.isEmpty()); QVERIFY(viewport.HoverText().contains(QStringLiteral("只读")));

    // 同帧粒子接线：无地形/mesh 的合法零发射帧；不是实际GPU像素或模拟正确性证明。
    auto particles=std::make_shared<AnimatedModelScene>(); particles->sceneVersion=NextAnimationSerial();
    particles->documentRevision=99; particles->particlesEnabled=true; particles->particleInstanceCount=1;
    particles->specs.push_back(spec); particles->particleCapabilities.push_back({1,0,0,true,{}});
    auto zero=std::make_shared<AnimationFrame>(); zero->sceneVersion=particles->sceneVersion;
    zero->contentVersion=1; zero->documentRevision=99;
    auto emptyPicking=AnimationPickingScene(*particles,*zero); viewport.ClearMesh(99);
    zero->worldCamera=AnimationWorldCamera(viewport.Camera());
    QVERIFY(!viewport.SetAnimationScene(particles,zero,emptyPicking)); // 旧尾部不能伪造纯粒子空图。
    api.submitParticleModelScene=ParticleScene; api.updateParticleModelFrame=ParticleUpdate;
    api.captureParticleFrameRgba=ParticleCapture;
    QVERIFY(viewport.SetAnimationScene(particles,zero,emptyPicking));
    const auto firstParticle=viewport.CaptureCompletedFrame(99);
    QVERIFY(firstParticle.Succeeded()); QVERIFY(firstParticle.value->particles);
    QCOMPARE(firstParticle.value->particles->vertexCount,std::uint32_t{0});
    auto emitted=std::make_shared<AnimationFrame>(*zero); emitted->contentVersion=2;
    emitted->particleVertices.resize(3); emitted->particleDraws.push_back({0,3,WAR3_RENDER_MODEL_NO_TEXTURE,WAR3_PARTICLE_BLEND});
    emitted->particleMaterialFlags.push_back(0);
    state.rejectModels=true;
    QVERIFY(!viewport.UpdateAnimationFrame(emitted,emptyPicking)); QVERIFY(viewport.AnimationTarget()==zero);
    QCOMPARE(state.particles.contentVersion,std::uint64_t{1}); state.rejectModels=false;
    QVERIFY(viewport.UpdateAnimationFrame(emitted,emptyPicking));
    const auto sameFrame=viewport.CaptureCompletedFrame(99); QVERIFY(sameFrame.Succeeded());
    QCOMPARE(sameFrame.value->particles->contentVersion,sameFrame.value->skin->contentVersion);
    QCOMPARE(sameFrame.value->particles->vertexCount,std::uint32_t{3});
    state.staleParticles=true; QVERIFY(!viewport.CaptureCompletedFrame(99).Succeeded()); state.staleParticles=false;
    auto particleCamera=viewport.Camera(); particleCamera.targetX+=1;
    QVERIFY(viewport.SetCamera(particleCamera,99).Succeeded()); QVERIFY(!viewport.CaptureCompletedFrame(99).Succeeded());
    auto cleared=std::make_shared<AnimationFrame>(*zero); cleared->contentVersion=3;
    cleared->worldCamera=AnimationWorldCamera(viewport.Camera());
    QVERIFY(viewport.UpdateAnimationFrame(cleared,emptyPicking));
    const auto emptyAgain=viewport.CaptureCompletedFrame(99); QVERIFY(emptyAgain.Succeeded());
    QCOMPARE(emptyAgain.value->particles->vertexCount,std::uint32_t{0});
    QCOMPARE(emptyAgain.value->particles->dynamicUploadCount,std::uint64_t{3});
    // 新插件优先走layered路径时仍必须保留AnimationRenderer相同的粒子/相机门禁。
    EnableLayers(api);
    const auto layeredParticle = viewport.CaptureCompletedFrame(99);
    QVERIFY(layeredParticle.Succeeded()); QVERIFY(layeredParticle.value->particles);
    QCOMPARE(layeredParticle.value->particles->contentVersion, cleared->contentVersion);
    state.staleParticles = true; QVERIFY(!viewport.CaptureCompletedFrame(99).Succeeded()); state.staleParticles = false;
    particleCamera.targetX += 1;
    QVERIFY(viewport.SetCamera(particleCamera, 99).Succeeded());
    QVERIFY(!viewport.CaptureCompletedFrame(99).Succeeded());
}

#include "WorldModelPreviewChecks.inl"
#include "WorldEffectBudgetChecks.inl"

QTEST_MAIN(WorldViewportTests)
#include "WorldViewportTests.moc"
