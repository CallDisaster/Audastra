#pragma once

// 由 RenderD3D11Tests.cpp 在 RenderSunShadowChecks.h 之后包含：地表光（RenderPluginTerrainLight.h）。
// D3D11 不报能力、拒绝调用；Vulkan 设地表光后格式 2 地表按它打光（与按同一光烘焙的格式 1 只差舍入），
// 受光模型的像素逐位不变，清除后整帧逐位回到没设时。

void TestTerrainLight(const RendererOwner& renderer) {
    const auto* api = renderer.api;
    Require(api->structSize >= offsetof(War3RenderPluginApiV2, setTerrainLight) + sizeof(api->setTerrainLight)
        && api->setTerrainLight, "terrain light tail absent");
    std::uint32_t flags = 0;
    Require(api->getViewportLightingCapabilities(renderer.handle, &flags) == 0, "terrain light capabilities failed");
    const War3RenderTerrainLightV2 light{sizeof(War3RenderTerrainLightV2), {-0.4f, 0.6f, 0.7f}, {1.2f, 0.9f, 0.5f},
        {0.1f, 0.15f, 0.25f}, {0, 0}};
    Require(api->setTerrainLight(nullptr, &light) != 0, "null renderer terrain light accepted");
    if (!testedVulkan) {
        Require(!(flags & WAR3_RENDER_VIEWPORT_CAP_TERRAIN_LIGHT), "D3D11 reported a terrain light");
        Require(api->setTerrainLight(renderer.handle, &light) != 0 && api->setTerrainLight(renderer.handle, nullptr) != 0,
            "D3D11 accepted a terrain light");
        std::cout << "terrain light: D3D11 refused\n";
        return;
    }
    Require((flags & WAR3_RENDER_VIEWPORT_CAP_TERRAIN_LIGHT) != 0, "Vulkan did not report a terrain light");
    for (int which = 0; which < 6; ++which) {
        auto invalid = light;
        switch (which) {
        case 0: ++invalid.structSize; break;
        case 1: invalid.towardLight[0] = invalid.towardLight[1] = invalid.towardLight[2] = 0; break;
        case 2: invalid.towardLight[1] = std::numeric_limits<float>::quiet_NaN(); break;
        case 3: invalid.lightColor[2] = 16.5f; break;
        case 4: invalid.ambientColor[0] = -0.1f; break;
        default: invalid.reserved[1] = 1; break;
        }
        Require(api->setTerrainLight(renderer.handle, &invalid) != 0, "invalid terrain light accepted");
    }

    // 与 TestViewportLighting 同一块格式 2 网格、同一组模型光；模型光与地表光不同。
    Require(api->resize(renderer.handle, 320, 240) == 0, "terrain light resize rejected");
    const War3RenderCameraProjectionV2 reset{sizeof(reset), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
    Require(api->setCameraProjection(renderer.handle, &reset) == 0, "terrain light projection rejected");
    const War3RenderEnvironmentV2 model{sizeof(model), {0.3f, -0.5f, 0.8f}, {0.8f, 0.7f, 0.6f}, {0.3f, 0.35f, 0.4f},
        WAR3_RENDER_FOG_NONE, 0, 1, 0, {0, 0, 0}, 0, 0, 0, 0, 0, 0, nullptr};
    Require(api->setEnvironment(renderer.handle, &model) == 0, "terrain light environment rejected");
    const War3RenderCameraV2 camera{sizeof(camera), 0, 0, 35, 650, -0.45f, 0.6f};
    Require(api->setCamera(renderer.handle, &camera) == 0, "terrain light camera rejected");
    // 按地表光烘焙的格式 1 对照。
    auto terrainAsEnvironment = model;
    for (std::size_t c = 0; c < 3; ++c) {
        terrainAsEnvironment.towardLight[c] = light.towardLight[c];
        terrainAsEnvironment.lightColor[c] = light.lightColor[c];
        terrainAsEnvironment.ambientColor[c] = light.ambientColor[c];
    }
    TerrainGridFixture unlit, baked;
    for (std::uint32_t i = 0; i < 9; ++i) {
        const auto shade = ExpectedGridShade(unlit, i, terrainAsEnvironment);
        auto& g = baked.ground[i];
        g.textureR *= shade[0]; g.textureG *= shade[1]; g.textureB *= shade[2];
        g.fallbackR *= shade[0]; g.fallbackG *= shade[1]; g.fallbackB *= shade[2];
    }
    for (std::uint32_t q = 0; q < 2; ++q) for (std::uint32_t corner = 0; corner < 4; ++corner) {
        const auto tile = q == 0 ? 0u : 2u, index = (tile / 2 + corner / 2) * 3 + tile % 2 + corner % 2;
        const auto shade = ExpectedGridShade(unlit, index, terrainAsEnvironment);
        auto& v = baked.transitions[q * 4 + corner];
        v.red *= shade[0]; v.green *= shade[1]; v.blue *= shade[2];
    }
    const auto bakedFrame = baked.Frame(2140);
    Require(api->submitTerrainGridFrame(renderer.handle, &bakedFrame) == 0, "terrain light baked grid rejected");
    const auto oracle = CaptureFrame(renderer, 320, 240, 2140, camera).pixels;
    auto unlitFrame = unlit.Frame(2140);
    unlitFrame.gridFormat = WAR3_RENDER_TERRAIN_GRID_FETCH_UNLIT_V2;
    Require(api->submitTerrainGridFrame(renderer.handle, &unlitFrame) == 0, "terrain light format 2 grid rejected");
    const auto modelLit = CaptureFrame(renderer, 320, 240, 2140, camera).pixels; // 地表光没设：按模型光
    Require(api->setTerrainLight(renderer.handle, &light) == 0, "terrain light rejected");
    const auto terrainLit = CaptureFrame(renderer, 320, 240, 2140, camera).pixels;
    int peak = 0;
    for (std::size_t i = 0; i < terrainLit.size(); ++i) peak = std::max(peak, std::abs(int(terrainLit[i]) - int(oracle[i])));
    std::cout << "terrain light vs baked format 1 with the same light: max channel difference " << peak << '\n';
    Require(peak <= 2 && terrainLit != modelLit, "format 2 terrain is not lit by the terrain light");
    Require(api->setTerrainLight(renderer.handle, nullptr) == 0, "terrain light clear rejected");
    Require(CaptureFrame(renderer, 320, 240, 2140, camera).pixels == modelLit, "clearing the terrain light did not restore the frame");

    // 受光模型（白色方片，抬高到网格前面）只用模型光：设地表光前后它覆盖的像素逐位不变。
    const std::array<War3RenderModelVertexV2, 4> vertices{{
        {-60,-60,0, 0,0,1, 0.25f,0.75f}, {60,-60,0, 0,0,1, 0.75f,0.75f},
        {-60,60,0, 0,0,1, 0.25f,0.25f}, {60,60,0, 0,0,1, 0.75f,0.25f}}};
    const std::array<std::uint16_t, 6> indices{0,1,2,1,3,2};
    std::vector<std::uint8_t> white(16, 255);
    const War3RenderMipRgbaV2 whiteMip{sizeof(War3RenderMipRgbaV2), 2, 2, white.size(), white.data()};
    const War3RenderTextureMipChainV2 texture{sizeof(War3RenderTextureMipChainV2), 1, 0, 1, 1, &whiteMip};
    const War3RenderModelLayerV2 layer{0, 0, 0, 1.0f};
    const War3RenderModelMeshV2 mesh{0, 6, 0, 0, 1};
    const War3RenderModelV2 quad{0, 1};
    const War3RenderModelInstanceV2 instance{0, {1,0,0,0, 0,1,0,0, 0,0,1,120}, {1,1,1}};
    const War3RenderModelSceneV2 scene{sizeof(scene), 4, 6, 1, 1, 1, 1, 1, vertices.data(), indices.data(), &layer,
        &mesh, &quad, &instance, &texture};
    Require(api->submitModelScene(renderer.handle, &scene) == 0, "terrain light model scene rejected");
    const auto withModel = CaptureFrame(renderer, 320, 240, 2140, camera).pixels;
    Require(api->setTerrainLight(renderer.handle, &light) == 0, "terrain light with model rejected");
    const auto withModelTerrainLit = CaptureFrame(renderer, 320, 240, 2140, camera).pixels;
    std::size_t modelPixels = 0, terrainChanged = 0;
    for (std::size_t p = 0; p + 3 < withModel.size(); p += 4) {
        const bool covered = std::memcmp(&withModel[p], &modelLit[p], 3) != 0;
        const bool changed = std::memcmp(&withModel[p], &withModelTerrainLit[p], 3) != 0;
        if (covered) { ++modelPixels; Require(!changed, "a model pixel changed with the terrain light"); }
        else terrainChanged += changed;
    }
    Require(modelPixels > 200 && terrainChanged > 200, "terrain light model check did not cover both model and terrain");
    Require(api->setTerrainLight(renderer.handle, nullptr) == 0, "terrain light clear with model rejected");
    Require(CaptureFrame(renderer, 320, 240, 2140, camera).pixels == withModel, "clearing the terrain light changed the model frame");
    const War3RenderModelSceneV2 empty{sizeof(empty), 0, 0, 0, 0, 0, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    Require(api->submitModelScene(renderer.handle, &empty) == 0, "terrain light scene clear rejected");
    std::cout << "terrain light: capability, invalid input, format 2 lit by the terrain light against a baked oracle, "
        << modelPixels << " model pixels unchanged, " << terrainChanged << " terrain pixels changed, clear restores passed\n";
}
