#pragma once

// 由 RenderD3D11Tests.cpp 在 RenderTerrainGridChecks.h 之后包含：视口光照尾部（投影、能力、grid 格式 2、实例属性）。
// 期望值都在这里独立计算，不调用插件的相机或着色函数。

// 竖直视场 fov、固定宽高比 aspect（0 = 按目标宽高比）的 RH 透视；视图与旧相机相同。
DirectX::XMFLOAT4X4 ExpectedProjectedMatrix(const War3RenderCameraV2& camera, float fov, float aspect, float nearZ, float farZ,
    std::uint32_t width, std::uint32_t height) {
    using namespace DirectX;
    const auto target = XMVectorSet(camera.targetX, camera.targetY, camera.targetZ, 1);
    const auto eye = XMVectorAdd(target, XMVectorSet(camera.distance * std::cos(camera.pitchRadians) * std::cos(camera.yawRadians),
        camera.distance * std::cos(camera.pitchRadians) * std::sin(camera.yawRadians), camera.distance * std::sin(camera.pitchRadians), 0));
    XMFLOAT4X4 expected;
    XMStoreFloat4x4(&expected, XMMatrixLookAtRH(eye, target, XMVectorSet(0, 0, 1, 0)) * XMMatrixPerspectiveFovRH(fov,
        aspect > 0 ? aspect : static_cast<float>(width) / static_cast<float>(height), nearZ, farZ));
    return expected;
}

// 格式 2 的期望 shade：groundZ 中心差分（间距 128，边缘单侧）求法线，环境光 + 直射光 × max(N·L, 0)，逐分量夹到 [0,1]。
std::array<float, 3> ExpectedGridShade(const TerrainGridFixture& fixture, std::uint32_t index, const War3RenderEnvironmentV2& light) {
    const auto z = [&](std::uint32_t x, std::uint32_t y) { return fixture.ground[y * 3 + x].groundZ; };
    const std::uint32_t x = index % 3, y = index / 3;
    const auto west = x > 0 ? x - 1 : x, east = x < 2 ? x + 1 : x, south = y > 0 ? y - 1 : y, north = y < 2 ? y + 1 : y;
    const float slopeX = (z(east, y) - z(west, y)) / (float(east - west) * 128.0f);
    const float slopeY = (z(x, north) - z(x, south)) / (float(north - south) * 128.0f);
    const float normalLength = std::sqrt(slopeX * slopeX + slopeY * slopeY + 1.0f);
    const auto& l = light.towardLight;
    const float lightLength = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
    const float facing = std::max((-slopeX * l[0] - slopeY * l[1] + l[2]) / (normalLength * lightLength), 0.0f);
    std::array<float, 3> shade{};
    for (std::size_t c = 0; c < 3; ++c) shade[c] = std::clamp(light.ambientColor[c] + light.lightColor[c] * facing, 0.0f, 1.0f);
    return shade;
}

void TestViewportLighting(const RendererOwner& renderer) {
    const auto* api = renderer.api;
    Require(api->structSize >= offsetof(War3RenderPluginApiV2, setCameraProjection) + sizeof(api->setCameraProjection)
        && api->getViewportLightingCapabilities && api->setCameraProjection, "viewport lighting tail absent");
    std::uint32_t flags = 0x5a5a5a5a;
    Require(api->getViewportLightingCapabilities(nullptr, &flags) != 0 && flags == 0x5a5a5a5a, "null renderer wrote capabilities");
    Require(api->getViewportLightingCapabilities(renderer.handle, &flags) == 0, "viewport lighting capabilities failed");
    const auto expectedFlags = WAR3_RENDER_VIEWPORT_CAP_PROJECTION | WAR3_RENDER_VIEWPORT_CAP_INSTANCE_ATTRIBUTES
        | WAR3_RENDER_VIEWPORT_CAP_SKY_LIGHT | WAR3_RENDER_VIEWPORT_CAP_TERRAIN_WATER
        | (testedVulkan ? WAR3_RENDER_VIEWPORT_CAP_TERRAIN_GRID_UNLIT | WAR3_RENDER_VIEWPORT_CAP_SUN_SHADOWS
            | WAR3_RENDER_VIEWPORT_CAP_TERRAIN_LIGHT | WAR3_RENDER_VIEWPORT_CAP_POINT_LIGHTS : 0u);
    Require(flags == expectedFlags, "viewport lighting capability bits differ from the backend");

    // 投影：实际 MVP 与独立计算逐位相同；无效输入保留旧投影；DEFAULT 回到旧矩阵。
    Require(api->resize(renderer.handle, 320, 240) == 0, "projection resize rejected");
    const War3RenderCameraV2 camera{sizeof(camera), 0, 0, 35, 900, -0.45f, 0.6f};
    Require(api->setCamera(renderer.handle, &camera) == 0, "projection camera rejected");
    const War3RenderMeshV2 empty{sizeof(empty), 0, 0, 2101, nullptr, nullptr};
    Require(api->submitMesh(renderer.handle, &empty) == 0, "projection mesh rejected");
    (void)Capture(renderer, 320, 240, 2101);
    const auto before = ReadView(renderer);
    RequireExactMatrix(before, camera);
    const War3RenderCameraProjectionV2 game{sizeof(game), WAR3_RENDER_PROJECTION_PERSPECTIVE, 0.4902613f * 1.2217305f, 16.0f / 9.0f, 16, 5000};
    Require(api->setCameraProjection(renderer.handle, &game) == 0, "game projection rejected");
    (void)Capture(renderer, 320, 240, 2101);
    const auto projected = ReadView(renderer);
    const auto expected = ExpectedProjectedMatrix(camera, game.verticalFovRadians, game.aspect, game.nearZ, game.farZ, 320, 240);
    Require(projected.viewEpoch > before.viewEpoch && std::memcmp(&expected, projected.viewProjection, sizeof(expected)) == 0,
        "projected MVP differs or did not advance the view epoch");
    for (int which = 0; which < 7; ++which) {
        auto invalid = game;
        switch (which) {
        case 0: invalid.verticalFovRadians = 0; break;
        case 1: invalid.nearZ = invalid.farZ; break;
        case 2: invalid.aspect = 0.05f; break;
        case 3: invalid.mode = 7; break;
        case 4: invalid.farZ = std::numeric_limits<float>::quiet_NaN(); break;
        case 5: ++invalid.structSize; break;
        default: invalid.farZ = 2.0e7f; break;
        }
        Require(api->setCameraProjection(renderer.handle, &invalid) != 0, "invalid projection accepted");
    }
    (void)Capture(renderer, 320, 240, 2101);
    const auto kept = ReadView(renderer);
    Require(kept.viewEpoch == projected.viewEpoch && std::memcmp(kept.viewProjection, projected.viewProjection, sizeof(expected)) == 0,
        "rejected projection changed the view");
    auto windowAspect = game; windowAspect.aspect = 0;
    Require(api->setCameraProjection(renderer.handle, &windowAspect) == 0, "window-aspect projection rejected");
    (void)Capture(renderer, 320, 240, 2101);
    const auto byWindow = ExpectedProjectedMatrix(camera, game.verticalFovRadians, 0, game.nearZ, game.farZ, 320, 240);
    Require(std::memcmp(&byWindow, ReadView(renderer).viewProjection, sizeof(byWindow)) == 0, "window-aspect MVP differs");
    const War3RenderCameraProjectionV2 reset{sizeof(reset), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
    Require(api->setCameraProjection(renderer.handle, &reset) == 0, "default projection rejected");
    (void)Capture(renderer, 320, 240, 2101);
    RequireExactMatrix(ReadView(renderer), camera);

    // grid 格式 2：不含 shade 的颜色 + 环境光照，与“宿主先乘好 shade 的格式 1”只差舍入。
    const War3RenderEnvironmentV2 light{sizeof(light), {0.3f, -0.5f, 0.8f}, {0.8f, 0.7f, 0.6f}, {0.3f, 0.35f, 0.4f},
        WAR3_RENDER_FOG_NONE, 0, 1, 0, {0, 0, 0}, 0, 0, 0, 0, 0, 0, nullptr};
    Require(api->setEnvironment(renderer.handle, &light) == 0, "grid lighting environment rejected");
    const War3RenderCameraV2 gridCamera{sizeof(gridCamera), 0, 0, 35, 650, -0.45f, 0.6f};
    Require(api->setCamera(renderer.handle, &gridCamera) == 0, "grid camera rejected");
    TerrainGridFixture unlit, baked;
    for (std::uint32_t i = 0; i < 9; ++i) {
        const auto shade = ExpectedGridShade(unlit, i, light);
        auto& g = baked.ground[i];
        g.textureR *= shade[0]; g.textureG *= shade[1]; g.textureB *= shade[2];
        g.fallbackR *= shade[0]; g.fallbackG *= shade[1]; g.fallbackB *= shade[2];
    }
    for (std::uint32_t q = 0; q < 2; ++q) for (std::uint32_t corner = 0; corner < 4; ++corner) {
        const auto tile = q == 0 ? 0u : 2u, index = (tile / 2 + corner / 2) * 3 + tile % 2 + corner % 2;
        const auto shade = ExpectedGridShade(unlit, index, light);
        auto& v = baked.transitions[q * 4 + corner];
        v.red *= shade[0]; v.green *= shade[1]; v.blue *= shade[2];
    }
    const auto bakedFrame = baked.Frame(2102);
    Require(api->submitTerrainGridFrame(renderer.handle, &bakedFrame) == 0, "baked grid rejected");
    const auto oracle = CaptureFrame(renderer, 320, 240, 2102, gridCamera);
    auto unlitFrame = unlit.Frame(2102);
    const auto unshaded = [&] {
        Require(api->submitTerrainGridFrame(renderer.handle, &unlitFrame) == 0, "format 1 unshaded grid rejected");
        return CaptureFrame(renderer, 320, 240, 2102, gridCamera).pixels;
    }();
    unlitFrame.gridFormat = WAR3_RENDER_TERRAIN_GRID_FETCH_UNLIT_V2;
    if (!testedVulkan) {
        Require(api->submitTerrainGridFrame(renderer.handle, &unlitFrame) != 0, "D3D11 accepted grid format 2");
    } else {
        Require(api->submitTerrainGridFrame(renderer.handle, &unlitFrame) == 0, "grid format 2 rejected");
        auto lit = CaptureFrame(renderer, 320, 240, 2102, gridCamera);
        int peak = 0; std::size_t differing = 0;
        for (std::size_t i = 0; i < lit.pixels.size(); ++i) {
            const int delta = std::abs(int(lit.pixels[i]) - int(oracle.pixels[i]));
            peak = std::max(peak, delta); differing += delta != 0;
        }
        std::cout << "grid format 2 vs baked format 1: max channel difference " << peak << ", differing channels " << differing << '\n';
        Require(peak <= 2 && Colors(lit.pixels) > 50 && lit.pixels != unshaded, "grid format 2 lighting differs from the baked oracle");
        War3RenderTerrainGridCaptureFactsV2 facts{sizeof(facts)};
        Require(api->getTerrainGridCaptureFacts(renderer.handle, &lit.receipt.view, &facts) == 0
            && facts.gridFormat == WAR3_RENDER_TERRAIN_GRID_FETCH_UNLIT_V2, "grid format 2 facts report the wrong format");
    }
    std::cout << "viewport lighting: capabilities, exact game/window projections, invalid projection atomicity, default reset, "
        << (testedVulkan ? "grid format 2 against baked oracle" : "grid format 2 refused") << " passed\n";
}

// 编辑器模型场景的实例属性：随场景同次发布；格式错误整次拒绝，不改模型槽。
void TestInstanceAttributes(const War3RenderPluginApiV2* api, const War3RenderCreateInfoV2& info) {
    RendererOwner renderer{api, api->createRenderer(&info)}; Require(renderer.handle != nullptr, "attribute renderer missing");
    const War3RenderCameraV2 camera{sizeof(camera), 0, 0, 0, 3500, -1.5707963f, 1.5f};
    const War3RenderMeshV2 empty{sizeof(empty), 0, 0, 2111, nullptr, nullptr};
    Require(api->setCamera(renderer.handle, &camera) == 0 && api->submitMesh(renderer.handle, &empty) == 0, "attribute view rejected");
    ParticleGpuFixture fixture; fixture.Bind(10, 20);
    std::array<War3RenderModelVertexV2, 4> vertices;
    std::array<War3RenderModelInstanceV2, 2> instances;
    for (std::size_t i = 0; i < vertices.size(); ++i) vertices[i] = fixture.skin.vertices[i].vertex;
    for (std::size_t i = 0; i < instances.size(); ++i) {
        instances[i] = fixture.skin.instances[i].instance; instances[i].transform[3] = fixture.skin.groups[i].values[9];
        std::copy_n(fixture.colors[i].rgb, 3, instances[i].color);
    }
    const auto mesh = fixture.skin.mesh.mesh; const auto model = fixture.skin.model.model;
    War3RenderModelSceneV2 staticScene{sizeof(staticScene), 4, 6, 1, 1, 1, 2, 0, vertices.data(), fixture.skin.indices.data(),
        &fixture.skin.layer, &mesh, &model, instances.data(), nullptr};
    War3RenderEditorPresentationTargetV2 target{sizeof(target)};
    Require(api->getEditorPresentationTarget(renderer.handle, &target) == 0, "attribute target unavailable");
    std::array<std::uint8_t, 2> visible{1, 1};
    War3RenderEditorVisibilityUpdateV2 update{sizeof(update), 2, 0, 0, target, 1, visible.data(), nullptr, nullptr, nullptr};
    std::array<War3RenderInstanceAttributeV2, 2> attributes{{{0x68666F6Fu, 0}, {0, 0}}};
    War3RenderEditorModelSceneAttributesV2 scene{{sizeof(scene), 0, &staticScene, nullptr, nullptr, &update}, attributes.data()};
    const auto rejected = [&](const char* message) {
        War3RenderEditorPresentationTargetV2 now{sizeof(now)};
        Require(api->submitEditorModelScene(renderer.handle, &scene.base) != 0
            && api->getEditorPresentationTarget(renderer.handle, &now) == 0 && now.modelEpoch == target.modelEpoch, message);
    };
    attributes[1].reserved = 1; rejected("nonzero attribute reserved accepted"); attributes[1].reserved = 0;
    scene.attributes = nullptr; rejected("missing attributes for two instances accepted"); scene.attributes = attributes.data();
    ++scene.base.structSize; rejected("unknown editor scene size accepted"); --scene.base.structSize;
    Require(api->submitEditorModelScene(renderer.handle, &scene.base) == 0, "attributed editor scene rejected");
    War3RenderEditorPresentationTargetV2 after{sizeof(after)};
    Require(api->getEditorPresentationTarget(renderer.handle, &after) == 0 && after.modelEpoch > target.modelEpoch
        && after.instanceCount == 2, "attributed scene did not publish with the models");
    attributes.fill({0xFFFFFFFFu, 0}); // 调用方数据之后可变，插件用自己的副本
    const auto withAttributes = Capture(renderer, 320, 240, 2111);
    update.expected = after; update.presentationRevision = 2;
    const War3RenderEditorModelSceneV2 plain{sizeof(plain), 0, &staticScene, nullptr, nullptr, &update};
    Require(api->submitEditorModelScene(renderer.handle, &plain) == 0, "plain editor scene rejected after attributes");
    Require(Capture(renderer, 320, 240, 2111) == withAttributes, "instance attributes changed the drawn pixels");
    std::cout << "instance attributes: same-submit publish, reserved/missing/size rejection, owned copy, pixels unchanged passed\n";
}
