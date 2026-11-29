#pragma once

// 由 RenderD3D11Tests.cpp 在 RenderViewportLightingChecks.h 之后包含：太阳阴影（RenderPluginSunShadows.h）。
// D3D11 不报能力、拒绝设置；Vulkan 用抬高 300 的模型方片在 z=0 的高度网格上投影，阴影位置与暗度由光向和强度独立算出。

War3RenderSunShadowsV2 SunShadowTestSettings() {
    War3RenderSunShadowsV2 settings{};
    settings.structSize = sizeof(settings);
    settings.enabled = 1;
    const float cast[3]{0.6f, 0.0f, -0.8f}; // 光往 +x、往下走：高 300 的点落在地面 +225 处
    for (std::size_t i = 0; i < 3; ++i) {
        settings.castDirection[i] = settings.fallbackDirection[i] = cast[i];
        settings.shadowTint[i] = 1.0f;
    }
    settings.shadowStrength = 0.6f;
    settings.cascadeCount = 4;
    settings.maxDistance = 6000.0f;
    settings.receiverBias = 0.0004f;
    settings.cascadeBlendRange = 120.0f;
    settings.shadowResolution = 2048;
    settings.groundHintZ = 0.0f;
    settings.groundHintValid = 1;
    return settings;
}

// 画了阴影的帧要等 GPU 时间戳读出才发布：最多等 2 秒到不早于 frame、设置序号为 revision（0 = 任意非零）的事实。
War3RenderSunShadowStatusV2 WaitSunShadowStatus(const RendererOwner& renderer, std::uint64_t frame, std::uint64_t revision) {
    War3RenderSunShadowStatusV2 status{sizeof(status)};
    for (int attempt = 0; attempt < 200; ++attempt) {
        Require(renderer.api->getSunShadowStatus(renderer.handle, &status) == 0, "sun shadow status read failed");
        if (status.frameCount >= frame && (revision ? status.settingsRevision == revision : status.settingsRevision != 0))
            return status;
        Sleep(10);
    }
    throw std::runtime_error("sun shadow status did not reach the captured frame");
}

std::array<int, 3> PixelAt(const std::vector<std::uint8_t>& pixels, const War3RenderViewInfoV2& view, float x, float y) {
    using namespace DirectX;
    XMFLOAT4X4 matrix;
    std::memcpy(&matrix, view.viewProjection, sizeof(matrix));
    XMFLOAT4 clip;
    XMStoreFloat4(&clip, XMVector4Transform(XMVectorSet(x, y, 0, 1), XMLoadFloat4x4(&matrix)));
    const int px = static_cast<int>(std::floor((clip.x / clip.w + 1) * 0.5f * static_cast<float>(view.width)));
    const int py = static_cast<int>(std::floor((1 - clip.y / clip.w) * 0.5f * static_cast<float>(view.height)));
    Require(clip.w > 0 && px >= 0 && py >= 0 && px < static_cast<int>(view.width) && py < static_cast<int>(view.height),
        "shadow sample outside frame");
    const auto at = (static_cast<std::size_t>(py) * view.width + static_cast<std::size_t>(px)) * 4;
    return {pixels[at], pixels[at + 1], pixels[at + 2]};
}

void TestSunShadows(const RendererOwner& renderer) {
    const auto* api = renderer.api;
    Require(api->structSize >= offsetof(War3RenderPluginApiV2, getSunShadowStatus) + sizeof(api->getSunShadowStatus)
        && api->setSunShadows && api->getSunShadowStatus, "sun shadow tail absent");
    std::uint32_t flags = 0;
    Require(api->getViewportLightingCapabilities(renderer.handle, &flags) == 0, "sun shadow capabilities failed");
    War3RenderSunShadowStatusV2 shortStatus{sizeof(shortStatus) - 8};
    Require(api->getSunShadowStatus(renderer.handle, &shortStatus) != 0, "short sun shadow status accepted");
    Require(api->getSunShadowStatus(nullptr, &shortStatus) != 0, "null renderer sun shadow status accepted");
    const auto settings = SunShadowTestSettings();
    if (!testedVulkan) {
        Require(!(flags & WAR3_RENDER_VIEWPORT_CAP_SUN_SHADOWS), "D3D11 reported sun shadows");
        Require(api->setSunShadows(renderer.handle, &settings) != 0, "D3D11 accepted sun shadows");
        std::cout << "sun shadows: D3D11 refused\n";
        return;
    }
    Require((flags & WAR3_RENDER_VIEWPORT_CAP_SUN_SHADOWS) != 0, "Vulkan did not report sun shadows");
    Require(api->setSunShadows(renderer.handle, nullptr) != 0, "null sun shadow settings accepted");
    for (int which = 0; which < 12; ++which) {
        auto invalid = settings;
        switch (which) {
        case 0: ++invalid.structSize; break;
        case 1: invalid.enabled = 2; break;
        case 2: invalid.castDirection[0] = invalid.castDirection[1] = invalid.castDirection[2] = 0; break;
        case 3: invalid.fallbackDirection[2] = std::numeric_limits<float>::quiet_NaN(); break;
        case 4: invalid.shadowStrength = 1.5f; break;
        case 5: invalid.cascadeCount = 5; break;
        case 6: invalid.maxDistance = 0; break;
        case 7: invalid.debugMode = 4; break;
        case 8: invalid.shadowResolution = 300; break;
        case 9: invalid.groundHintValid = 2; break;
        case 10: invalid.reserved[1] = 1; break;
        default: invalid.shadowTint[1] = -0.1f; break;
        }
        Require(api->setSunShadows(renderer.handle, &invalid) != 0, "invalid sun shadow settings accepted");
    }

    // 场景：z=0 的高度网格（蓝），一块 500×500 的不透明红色模型方片抬高 300；镜头几乎正上方往下看。
    Require(api->resize(renderer.handle, 320, 240) == 0, "sun shadow viewport rejected");
    const War3RenderCameraV2 camera{sizeof(camera), 0, 0, 0, 3500, -1.5707963f, 1.5f};
    Require(api->setCamera(renderer.handle, &camera) == 0, "sun shadow camera rejected");
    const War3RenderCameraProjectionV2 reset{sizeof(reset), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
    Require(api->setCameraProjection(renderer.handle, &reset) == 0, "sun shadow projection rejected");
    const War3RenderEnvironmentV2 light{sizeof(light), {0, 0, 1}, {0, 0, 0}, {1, 1, 1},
        WAR3_RENDER_FOG_NONE, 0, 1, 0, {0, 0, 0}, 0, 0, 0, 0, 0, 0, nullptr};
    Require(api->setEnvironment(renderer.handle, &light) == 0, "sun shadow environment rejected");
    War3RenderVertexV2 ground[]{{-1500,-1500,0,0,0,1},{1500,-1500,0,0,0,1},{-1500,1500,0,0,0,1},{1500,1500,0,0,0,1}};
    const std::uint32_t groundIndices[]{0,1,2,1,3,2};
    const War3RenderMeshV2 groundMesh{sizeof(groundMesh), 4, 6, 2121, ground, groundIndices};
    Require(api->submitMesh(renderer.handle, &groundMesh) == 0, "sun shadow ground rejected");
    const std::array<War3RenderModelVertexV2, 4> vertices{{
        {-250,-250,0, 0,0,1, 0.25f,0.75f}, {250,-250,0, 0,0,1, 0.75f,0.75f},
        {-250,250,0, 0,0,1, 0.25f,0.25f}, {250,250,0, 0,0,1, 0.75f,0.25f}}};
    const std::array<std::uint16_t, 6> indices{0,1,2,1,3,2};
    std::vector<std::uint8_t> red(16);
    for (std::size_t i = 0; i < 4; ++i) { red[i * 4] = 255; red[i * 4 + 3] = 255; }
    const War3RenderMipRgbaV2 redMip{sizeof(War3RenderMipRgbaV2), 2, 2, red.size(), red.data()};
    const War3RenderTextureMipChainV2 texture{sizeof(War3RenderTextureMipChainV2), 1, 0, 1, 1, &redMip};
    const War3RenderModelLayerV2 layer{0, 0, 1, 1.0f};
    const War3RenderModelMeshV2 mesh{0, 6, 0, 0, 1};
    const War3RenderModelV2 model{0, 1};
    const War3RenderModelInstanceV2 instance{0, {1,0,0,0, 0,1,0,0, 0,0,1,300}, {1,1,1}};
    const War3RenderModelSceneV2 scene{sizeof(scene), 4, 6, 1, 1, 1, 1, 1, vertices.data(), indices.data(), &layer,
        &mesh, &model, &instance, &texture};
    Require(api->submitModelScene(renderer.handle, &scene) == 0, "sun shadow caster scene rejected");
    const auto off = Capture(renderer, 320, 240, 2121);
    const auto view = ReadView(renderer);
    // 方片在画面上约占 x∈[-273,273]，阴影落在地面 x∈[-25,475]：x=380 只在阴影里，x=-600 两者都不在。
    const auto shadowed = PixelAt(off, view, 380, 0), open = PixelAt(off, view, -600, 0), caster = PixelAt(off, view, 0, 0);
    Require(shadowed[2] > 150 && open[2] > 150 && caster[0] > 150, "sun shadow scene not drawn as expected");

    std::uint64_t revision = 0;
    const auto apply = [&](const War3RenderSunShadowsV2& value) {
        Require(api->setSunShadows(renderer.handle, &value) == 0, "sun shadow settings rejected");
        auto pixels = Capture(renderer, 320, 240, 2121);
        const auto frame = ReadView(renderer).frameCount;
        const auto status = WaitSunShadowStatus(renderer, frame, revision ? revision + 1 : 0);
        revision = status.settingsRevision;
        return std::pair{std::move(pixels), status};
    };
    const auto within = [](const std::array<int, 3>& actual, const std::array<int, 3>& expected, int tolerance) {
        for (std::size_t c = 0; c < 3; ++c) if (std::abs(actual[c] - expected[c]) > tolerance) return false;
        return true;
    };
    const auto print = [](const char* name, const std::array<int, 3>& value) {
        std::cout << name << '=' << value[0] << ',' << value[1] << ',' << value[2] << ' ';
    };

    // 正常画面：阴影里乘 1 − 强度，阴影外与投射物本身不变。
    auto [lit, status] = apply(settings);
    print("off-shadowed", shadowed); print("on-shadowed", PixelAt(lit, view, 380, 0));
    print("on-open", PixelAt(lit, view, -600, 0)); print("on-caster", PixelAt(lit, view, 0, 0)); std::cout << '\n';
    const std::array<int, 3> darkened{static_cast<int>(std::lround(shadowed[0] * 0.4)),
        static_cast<int>(std::lround(shadowed[1] * 0.4)), static_cast<int>(std::lround(shadowed[2] * 0.4))};
    Require(within(PixelAt(lit, view, 380, 0), darkened, 6), "shadowed ground is not darkened by the shadow strength");
    Require(within(PixelAt(lit, view, -600, 0), open, 1), "unshadowed ground changed");
    Require(within(PixelAt(lit, view, 0, 0), caster, 3), "the caster shadowed itself");
    Require((status.flags & WAR3_RENDER_SUN_SHADOWS_DRAWN) && (status.flags & WAR3_RENDER_SUN_SHADOWS_GROUND_HINT)
        && !(status.flags & WAR3_RENDER_SUN_SHADOWS_UNSUPPORTED), "sun shadow status flags");
    Require(status.shadowResolution == 2048 && status.cascadeCount >= 1 && status.cascadeCount <= 4
        && status.casterDrawCount >= status.cascadeCount && (status.compareMode == 1 || status.compareMode == 2)
        && ((status.flags & WAR3_RENDER_SUN_SHADOWS_LINEAR_COMPARE) != 0) == (status.compareMode == 1)
        && status.shadowStrength == 0.6f, "sun shadow status facts");
    for (std::uint32_t c = 0; c < status.cascadeCount; ++c)
        Require(status.splitFar[c] > (c ? status.splitFar[c - 1] : 0.0f), "cascade splits do not increase");
    Require(std::abs(status.lightDirection[0] - 0.6f) < 1e-3f && std::abs(status.lightDirection[1]) < 1e-3f
        && std::abs(status.lightDirection[2] + 0.8f) < 1e-3f, "light direction differs from the cast direction");
    if (status.flags & WAR3_RENDER_SUN_SHADOWS_GPU_TIME)
        Require(status.casterGpuNs > 0 && status.receiverGpuNs > 0, "GPU times missing");
    std::cout << "sun shadow status: frame " << status.frameCount << ", revision " << status.settingsRevision
        << ", cascades " << status.cascadeCount << ", caster draws " << status.casterDrawCount << ", compare " << status.compareMode
        << ", oblique " << ((status.flags & WAR3_RENDER_SUN_SHADOWS_OBLIQUE) != 0) << " z0 " << status.obliqueZ0
        << ", caster " << status.casterGpuNs << " ns, receiver " << status.receiverGpuNs << " ns\n";

    // 强度 0：接收端原样写回，像素与不画阴影逐位相同。
    auto none = settings; none.shadowStrength = 0;
    Require(apply(none).first == off, "zero-strength receiver changed pixels");
    // 调试 2：可见度灰度（阴影里黑、阴影外白）。
    auto visibility = settings; visibility.debugMode = 2;
    const auto debug = apply(visibility).first;
    Require(within(PixelAt(debug, view, 380, 0), {0, 0, 0}, 25) && within(PixelAt(debug, view, -600, 0), {255, 255, 255}, 25),
        "visibility debug view differs");
    // 1.27a 给混合层（过滤 2）开着 Alpha 测试 4/255，所以它投影；层 alpha 低于 4/255 时整层被丢弃，不投影；加色层（过滤 3）不投影。
    const auto castsWith = [&](std::uint32_t filter, float alpha) {
        const War3RenderModelLayerV2 other{0, filter, 1, alpha};
        auto changed = scene;
        changed.layers = &other;
        Require(api->submitModelScene(renderer.handle, &changed) == 0, "sun shadow filter scene rejected");
        return within(PixelAt(apply(visibility).first, view, 380, 0), {0, 0, 0}, 25);
    };
    Require(castsWith(2, 1.0f), "blend layer did not cast");
    Require(!castsWith(2, 0.01f), "blend layer below 4/255 cast");
    Require(!castsWith(3, 1.0f), "additive layer cast");
    Require(api->submitModelScene(renderer.handle, &scene) == 0, "sun shadow caster scene restore rejected");
    // 关：像素回到不画阴影，状态不再标画了。
    War3RenderSunShadowsV2 disabled{sizeof(disabled)};
    const auto [restored, after] = apply(disabled);
    Require(restored == off && !(after.flags & WAR3_RENDER_SUN_SHADOWS_DRAWN), "disabling sun shadows did not restore the frame");
    const War3RenderModelSceneV2 empty{sizeof(empty), 0, 0, 0, 0, 0, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    Require(api->submitModelScene(renderer.handle, &empty) == 0, "sun shadow scene clear rejected");
    std::cout << "sun shadows: capability, invalid settings, offset shadow darkened by strength, lit ground and caster unchanged, "
        "zero strength exact, visibility debug, blend casts and additive does not, disable restores passed\n";
}
