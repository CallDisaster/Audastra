#pragma once
#include "War3MapCore/Render/ModelSceneLayerRenderer.h"
#include "War3MapCore/RenderPluginSkyLight.h"
#include "RenderSkinFixture.h"

// 天空附加层（地图天空模型预览）：最先画、以镜头为原点（镜头平移时天空在屏幕上不动）、
// 按材质标志受雾影响、画完清深度所以不挡场景；能力位、未知角色、带粒子与更换角色一律拒绝。复用 RenderD3D11Tests 的 Require 等。
void TestSkyLayer(const War3RenderPluginApiV2* api, const War3RenderCreateInfoV2& info) {
    using War3Map::Render::ModelSceneLayerRenderer;
    RendererOwner renderer{api, api->createRenderer(&info)};
    Require(renderer.handle != nullptr, "sky renderer unavailable");
    std::uint32_t capabilities = 0;
    Require(api->getModelLayerCapabilities(renderer.handle, &capabilities) == 0
        && (capabilities & WAR3_RENDER_MODEL_LAYER_CAP_SKY)
        && ModelSceneLayerRenderer::RoleSupported(api, renderer.handle, WAR3_RENDER_MODEL_LAYER_SKY), "sky capability missing");
    auto old = *api; old.structSize = static_cast<std::uint32_t>(offsetof(War3RenderPluginApiV2, getModelLayerCapabilities));
    Require(!ModelSceneLayerRenderer::RoleSupported(&old, renderer.handle, WAR3_RENDER_MODEL_LAYER_SKY),
        "provider without capabilities claims sky");
    War3RenderCameraV2 camera{sizeof(camera), 0, 0, 0, 3500, -1.5707963f, 1.5f};
    Require(api->setCamera(renderer.handle, &camera) == 0, "sky camera rejected");
    // 镜头外的小三角关掉默认网格线，背景只剩清屏色。
    const War3RenderVertexV2 backgroundVertices[]{{10000, 10000, 0, .045f, .060f, .075f},
        {10128, 10000, 0, .045f, .060f, .075f}, {10000, 10128, 0, .045f, .060f, .075f}};
    const std::uint32_t backgroundIndices[]{0, 1, 2};
    const War3RenderMeshV2 backgroundMesh{sizeof(backgroundMesh), 3, 3, 1901, backgroundVertices, backgroundIndices};
    Require(api->submitMesh(renderer.handle, &backgroundMesh) == 0, "sky background rejected");
    // 场景：x=±500 处红、绿两块（z=20）。
    RenderSkinFixture world; auto worldPose = world.Update(); auto worldScene = world.Scene(worldPose);
    Require(api->submitSkinnedModelScene(renderer.handle, &worldScene) == 0, "sky world rejected");
    War3RenderModelLayersTargetV2 target{sizeof(target)};
    War3RenderLayeredCapturedFrameV2 receipt{sizeof(receipt)};
    const auto capture = [&] {
        Require(api->getModelLayersTarget(renderer.handle, &target) == 0, "sky target query failed");
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(info.width) * info.height * 4);
        Require(api->captureLayeredFrameRgba(renderer.handle, target.layersRevision, pixels.data(), pixels.size(), &receipt) == 0,
            "sky capture failed");
        return pixels;
    };
    const std::array<int, 3> background{11, 15, 19}, red{255, 0, 0}, blue{0, 0, 255}, fog{128, 128, 128};
    const auto original = capture();
    RequireWorldColor(original, receipt.world.frame.view, 100, -300, background, 2);
    RequireWorldColor(original, receipt.world.frame.view, -500, 0, red, 1);

    // 天空：以镜头为原点、正下方 1000 处 400×400 的蓝色方块。镜头在 (0, -247.6, 3491.2)，
    // 方块盖住的地面范围约为 x ±698、y -946..450（相似三角形 ×3.49）。
    RenderSkinFixture sky;
    for (auto& instance : sky.instances) {
        instance.instance.transform[11] = -1020;
        instance.instance.color[0] = 0; instance.instance.color[1] = 0; instance.instance.color[2] = 1;
    }
    for (auto& group : sky.groups) group.values[9] = 0;
    auto skyPose = sky.Update(); skyPose.sceneVersion = 2; auto skyScene = sky.Scene(skyPose);
    War3RenderModelSceneLayerV2 layer{sizeof(layer), 0, 701, target.parentModelEpoch, 1, 0, &skyScene, nullptr,
        WAR3_RENDER_MODEL_LAYER_SKY, 0};
    auto unknown = layer; unknown.role = 3;
    Require(api->submitModelSceneLayer(renderer.handle, &unknown) != 0, "unknown layer role accepted");
    const War3RenderParticleSceneV2 particles{};
    auto withParticles = layer; withParticles.models = nullptr; withParticles.particles = &particles;
    Require(api->submitModelSceneLayer(renderer.handle, &withParticles) != 0, "sky layer with particles accepted");
    Require(capture() == original, "rejected sky layers changed pixels");
    Require(api->submitModelSceneLayer(renderer.handle, &layer) == 0, "sky layer rejected");
    const auto withSky = capture();
    Require(receipt.layerCount == 1 && receipt.layers[0].revision == 1, "sky layer receipt missing");
    RequireWorldColor(withSky, receipt.world.frame.view, 100, -300, blue, 2);
    // 天空比场景离镜头近（1000 对 3491），但画完清了深度，场景照样盖在上面。
    RequireWorldColor(withSky, receipt.world.frame.view, -500, 0, red, 1);
    // 镜头平移 800：天空跟着走（地面范围变为 y -146..1250），旧位置露出背景。
    camera.targetY = 800;
    Require(api->setCamera(renderer.handle, &camera) == 0, "sky moved camera rejected");
    const auto moved = capture();
    RequireWorldColor(moved, receipt.world.frame.view, 100, 500, blue, 2);
    RequireWorldColor(moved, receipt.world.frame.view, 100, -400, background, 2);
    camera.targetY = 0;
    Require(api->setCamera(renderer.handle, &camera) == 0, "sky camera restore rejected");
    Require(capture() == withSky, "sky frame not reproducible after camera restore");
    // 线性雾 500..1500：场景整块变成雾色；天空和游戏里一样按离镜头的距离（1000）混一半雾色。
    War3RenderEnvironmentV2 environment{sizeof(environment), {0, 0, 1}, {0.6f, 0.6f, 0.6f}, {0.3f, 0.3f, 0.3f},
        WAR3_RENDER_FOG_LINEAR, 500, 1500, 0.01f, {0.5f, 0.5f, 0.5f}, 0, 0, 0, 0, 0, 0, nullptr};
    Require(api->setEnvironment(renderer.handle, &environment) == 0, "sky fog rejected");
    const auto fogged = capture();
    RequireWorldColor(fogged, receipt.world.frame.view, -500, 0, fog, 2);
    RequireWorldColor(fogged, receipt.world.frame.view, 100, -300, {64, 64, 191}, 3);
    // 材质写了“不受雾影响”的天空保持原色。
    sky.layer.flags |= WAR3_RENDER_MODEL_UNFOGGED;
    skyPose.sceneVersion = 3; skyScene = sky.Scene(skyPose);
    layer.revision = 2; layer.expectedRevision = 1;
    Require(api->submitModelSceneLayer(renderer.handle, &layer) == 0, "unfogged sky layer rejected");
    const auto unfogged = capture();
    RequireWorldColor(unfogged, receipt.world.frame.view, -500, 0, fog, 2);
    RequireWorldColor(unfogged, receipt.world.frame.view, 100, -300, blue, 2);
    environment.fogMode = WAR3_RENDER_FOG_NONE;
    Require(api->setEnvironment(renderer.handle, &environment) == 0, "sky fog clear rejected");
    // 同一层号不能改成普通角色；移除后恢复原画面。
    auto ordinary = layer; ordinary.role = WAR3_RENDER_MODEL_LAYER_MODEL; ordinary.revision = 3; ordinary.expectedRevision = 2;
    Require(api->submitModelSceneLayer(renderer.handle, &ordinary) != 0, "sky layer role change accepted");
    Require(api->removeModelSceneLayer(renderer.handle, 701, layer.parentModelEpoch, 2) == 0, "sky layer removal rejected");
    const auto removed = capture();
    Require(receipt.layerCount == 0, "sky layer still present");
    RequireWorldColor(removed, receipt.world.frame.view, 100, -300, background, 2);
    std::cout << "sky layer WARP: camera-origin first pass, depth cleared, follows camera, fog by material flag, role/particle rejection passed\n";
}

// 天空光（RenderPluginSkyLight.h）：受光的天空层改用自己的光，场景里受光的模型不变，setEnvironment 不清除，清空后逐位复原。
void TestSkyLight(const War3RenderPluginApiV2* api, const War3RenderCreateInfoV2& info) {
    RendererOwner renderer{api, api->createRenderer(&info)};
    Require(renderer.handle != nullptr, "sky light renderer unavailable");
    std::uint32_t flags = 0;
    Require(api->structSize >= offsetof(War3RenderPluginApiV2, setSkyLight) + sizeof(api->setSkyLight) && api->setSkyLight
        && api->getViewportLightingCapabilities(renderer.handle, &flags) == 0
        && (flags & WAR3_RENDER_VIEWPORT_CAP_SKY_LIGHT), "sky light tail or capability missing");
    const War3RenderCameraV2 camera{sizeof(camera), 0, 0, 0, 3500, -1.5707963f, 1.5f};
    Require(api->setCamera(renderer.handle, &camera) == 0, "sky light camera rejected");
    War3RenderEnvironmentV2 environment{sizeof(environment), {0, 0, 1}, {0.6f, 0.6f, 0.6f}, {0.3f, 0.3f, 0.3f},
        WAR3_RENDER_FOG_NONE, 0, 1, 0, {0, 0, 0}, 0, 0, 0, 0, 0, 0, nullptr};
    Require(api->setEnvironment(renderer.handle, &environment) == 0, "sky light environment rejected");
    // 与上面的天空测试同样的摆法，两边的材质都改成受光。
    RenderSkinFixture world; world.layer.flags = 0;
    auto worldPose = world.Update(); auto worldScene = world.Scene(worldPose);
    Require(api->submitSkinnedModelScene(renderer.handle, &worldScene) == 0, "sky light world rejected");
    War3RenderModelLayersTargetV2 target{sizeof(target)};
    War3RenderLayeredCapturedFrameV2 receipt{sizeof(receipt)};
    const auto capture = [&] {
        Require(api->getModelLayersTarget(renderer.handle, &target) == 0, "sky light target query failed");
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(info.width) * info.height * 4);
        Require(api->captureLayeredFrameRgba(renderer.handle, target.layersRevision, pixels.data(), pixels.size(), &receipt) == 0,
            "sky light capture failed");
        return pixels;
    };
    (void)capture();
    RenderSkinFixture sky; sky.layer.flags = 0;
    for (auto& instance : sky.instances) {
        instance.instance.transform[11] = -1020;
        instance.instance.color[0] = 0; instance.instance.color[1] = 0; instance.instance.color[2] = 1;
    }
    for (auto& group : sky.groups) group.values[9] = 0;
    auto skyPose = sky.Update(); skyPose.sceneVersion = 2; auto skyScene = sky.Scene(skyPose);
    const War3RenderModelSceneLayerV2 layer{sizeof(layer), 0, 702, target.parentModelEpoch, 1, 0, &skyScene, nullptr,
        WAR3_RENDER_MODEL_LAYER_SKY, 0};
    Require(api->submitModelSceneLayer(renderer.handle, &layer) == 0, "sky light layer rejected");
    const std::array<int, 3> worldRed{230, 0, 0}, sameLight{0, 0, 230}, ownLight{0, 0, 128};
    const auto shared = capture();
    RequireWorldColor(shared, receipt.world.frame.view, 100, -300, sameLight, 2); // 没设：与场景同一组光（0.6 + 0.3）
    RequireWorldColor(shared, receipt.world.frame.view, -500, 0, worldRed, 2);

    // 光向不必是单位长度；0.375 + 0.125 = 0.5。
    const War3RenderSkyLightV2 light{sizeof(light), {0, 0, 5}, {0.375f, 0.375f, 0.375f}, {0.125f, 0.125f, 0.125f}, {0, 0}};
    Require(api->setSkyLight(nullptr, &light) != 0, "null renderer sky light accepted");
    for (int which = 0; which < 6; ++which) {
        auto invalid = light;
        switch (which) {
        case 0: ++invalid.structSize; break;
        case 1: invalid.towardLight[2] = 0; break;
        case 2: invalid.towardLight[1] = std::numeric_limits<float>::quiet_NaN(); break;
        case 3: invalid.lightColor[2] = 16.5f; break;
        case 4: invalid.ambientColor[0] = -0.1f; break;
        default: invalid.reserved[1] = 1; break;
        }
        Require(api->setSkyLight(renderer.handle, &invalid) != 0, "invalid sky light accepted");
    }
    Require(capture() == shared, "rejected sky lights changed pixels");
    Require(api->setSkyLight(renderer.handle, &light) == 0, "sky light rejected");
    const auto own = capture();
    RequireWorldColor(own, receipt.world.frame.view, 100, -300, ownLight, 2);
    RequireWorldColor(own, receipt.world.frame.view, -500, 0, worldRed, 2); // 场景在天空之后画，仍是场景的光
    Require(api->setEnvironment(renderer.handle, &environment) == 0 && capture() == own, "setEnvironment cleared the sky light");
    Require(api->setSkyLight(renderer.handle, nullptr) == 0, "sky light clear rejected");
    Require(capture() == shared, "clearing the sky light did not restore the frame");
    std::cout << "sky light: capability, invalid input, lit sky uses its own light, scene unchanged, clear restores passed\n";
}
