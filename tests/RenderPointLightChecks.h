#pragma once
#include "War3MapCore/RenderPluginPointLights.h"

// 由 RenderD3D11Tests.cpp 在 RenderTerrainLightChecks.h 之后包含：点光（RenderPluginPointLights.h）。
// D3D11 不报能力、拒绝灯表。Vulkan：z=0 的高度网格上一盏偏在 −x 一侧的点光（太阳阴影关着，接收端只为点光跑），
// 抬高 150 的不透明方片把影子投到 +x 一侧。没投影时照亮处变亮、照不到处逐位不变；投影后影子里回到不亮，
// 影子外与不投影时相同；裁剪开与关逐像素相同；关掉或清空后逐位回到没设时；
// 太阳阴影开着时一盏照不到画面的灯不改变任何像素（带点光的接收端与只有太阳的逐位相同）。
// 方向测试（立方阴影六个面）：灯在 (0, 0, 200)，每次一块 60×60 的小方片放在灯的一个方向上，影子必须落在方片背离灯的
// 那一侧、对侧照常亮。方片都偏离轴线（横向偏移，影子随之偏两倍），面内任一方向镜像时影子会落到取样点另一侧。
// ±X、±Y、下方用地面接收（镜头俯视）；镜头不能仰视，上方改用一面朝向镜头的竖墙接收（镜头低平看墙）。
// 投影与世界页 WarVK 光照预览相同：视场 45°、近裁剪面 min(100, 镜头距离 / 16)（这里两种镜头都是 100）、远 1e6；
// 近裁剪面 1 时低平远镜头下竖墙的深度太粗，墙上会有自遮挡细纹。
// 设了 AUDASTRA_POINT_DIRECTION_SHOTS（目录）时把六张投影后的截图存成 point-<方向>.bmp，不投影的存成 point-<方向>-lit.bmp。

War3RenderPointLightStatusV2 WaitPointLightStatus(const RendererOwner& renderer, std::uint64_t frame, std::uint64_t revision) {
    War3RenderPointLightStatusV2 status{sizeof(status)};
    for (int attempt = 0; attempt < 200; ++attempt) {
        Require(renderer.api->getPointLightStatus(renderer.handle, &status) == 0, "point light status read failed");
        if (status.frameCount >= frame && status.settingsRevision == revision) return status;
        Sleep(10);
    }
    throw std::runtime_error("point light status did not reach the captured frame");
}

// 一盏白光：在 (−300, 0, 300)，半径 1500，强度 4；shadows 时开立方阴影（512）并让它投影。
War3RenderPointLightsV2 PointLightTestSettings(bool shadows) {
    War3RenderPointLightsV2 lights{};
    lights.structSize = sizeof(lights);
    lights.count = 1;
    lights.flags = WAR3_RENDER_POINT_LIGHTS_ENABLED | (shadows ? WAR3_RENDER_POINT_LIGHTS_SHADOWS : 0u);
    lights.shadowResolution = 512;
    lights.shadowBias = 0.05f;
    lights.shadowMaxLights = 1;
    auto& light = lights.lights[0];
    light.position[0] = -300; light.position[1] = 0; light.position[2] = 300;
    light.range = 1500;
    light.color[0] = light.color[1] = light.color[2] = 1;
    light.intensity = 4;
    light.shadowIntensity = shadows ? 1.0f : 0.0f;
    return lights;
}

void TestPointLights(const RendererOwner& renderer) {
    const auto* api = renderer.api;
    Require(api->structSize >= offsetof(War3RenderPluginApiV2, getPointLightStatus) + sizeof(api->getPointLightStatus)
        && api->setPointLights && api->getPointLightStatus, "point light tail absent");
    std::uint32_t flags = 0;
    Require(api->getViewportLightingCapabilities(renderer.handle, &flags) == 0, "point light capabilities failed");
    War3RenderPointLightStatusV2 shortStatus{sizeof(shortStatus) - 8};
    Require(api->getPointLightStatus(renderer.handle, &shortStatus) != 0, "short point light status accepted");
    Require(api->getPointLightStatus(nullptr, &shortStatus) != 0, "null renderer point light status accepted");
    const auto shadowed = PointLightTestSettings(true), plain = PointLightTestSettings(false);
    Require(api->setPointLights(nullptr, &plain) != 0, "null renderer point lights accepted");
    if (!testedVulkan) {
        Require(!(flags & WAR3_RENDER_VIEWPORT_CAP_POINT_LIGHTS), "D3D11 reported point lights");
        Require(api->setPointLights(renderer.handle, &plain) != 0 && api->setPointLights(renderer.handle, nullptr) != 0,
            "D3D11 accepted point lights");
        std::cout << "point lights: D3D11 refused\n";
        return;
    }
    Require((flags & WAR3_RENDER_VIEWPORT_CAP_POINT_LIGHTS) != 0, "Vulkan did not report point lights");
    for (int which = 0; which < 16; ++which) {
        auto invalid = shadowed;
        auto& light = invalid.lights[0];
        switch (which) {
        case 0: ++invalid.structSize; break;
        case 1: invalid.count = 17; break;
        case 2: invalid.flags = 4; break;
        case 3: invalid.shadowResolution = 300; break;
        case 4: invalid.shadowResolution = 4096; break;
        case 5: invalid.shadowBias = 10.5f; break;
        case 6: invalid.shadowBias = std::numeric_limits<float>::quiet_NaN(); break;
        case 7: invalid.shadowMaxLights = 0; break;
        case 8: invalid.shadowMaxLights = 5; break;
        case 9: invalid.reserved[1] = 1; break;
        case 10: light.range = 0.5f; break;
        case 11: light.color[1] = -0.1f; break;
        case 12: light.intensity = 2.0e4f; break;
        case 13: light.shadowIntensity = 1.5f; break;
        case 14: light.position[2] = std::numeric_limits<float>::infinity(); break;
        default: light.reserved[2] = 1; break;
        }
        Require(api->setPointLights(renderer.handle, &invalid) != 0, "invalid point lights accepted");
    }

    // 场景：与太阳阴影相同的地面与镜头；一块 100×100 的红色方片抬高 150（影子落在地面 x∈[200,400]、y∈[−100,100]）。
    Require(api->resize(renderer.handle, 320, 240) == 0, "point light viewport rejected");
    const War3RenderCameraV2 camera{sizeof(camera), 0, 0, 0, 3500, -1.5707963f, 1.5f};
    Require(api->setCamera(renderer.handle, &camera) == 0, "point light camera rejected");
    const War3RenderEnvironmentV2 environment{sizeof(environment), {0, 0, 1}, {0, 0, 0}, {1, 1, 1},
        WAR3_RENDER_FOG_NONE, 0, 1, 0, {0, 0, 0}, 0, 0, 0, 0, 0, 0, nullptr};
    Require(api->setEnvironment(renderer.handle, &environment) == 0, "point light environment rejected");
    // 地面取中灰：点光加的是“底色 × 灯色”，底色不能已经饱和。
    War3RenderVertexV2 ground[]{{-1500,-1500,0,0.5f,0.5f,0.5f},{1500,-1500,0,0.5f,0.5f,0.5f},{-1500,1500,0,0.5f,0.5f,0.5f},
        {1500,1500,0,0.5f,0.5f,0.5f}};
    const std::uint32_t groundIndices[]{0,1,2,1,3,2};
    const War3RenderMeshV2 groundMesh{sizeof(groundMesh), 4, 6, 2121, ground, groundIndices};
    Require(api->submitMesh(renderer.handle, &groundMesh) == 0, "point light ground rejected");
    const std::array<War3RenderModelVertexV2, 4> vertices{{
        {-50,-50,0, 0,0,1, 0.25f,0.75f}, {50,-50,0, 0,0,1, 0.75f,0.75f},
        {-50,50,0, 0,0,1, 0.25f,0.25f}, {50,50,0, 0,0,1, 0.75f,0.25f}}};
    const std::array<std::uint16_t, 6> indices{0,1,2,1,3,2};
    std::vector<std::uint8_t> red(16);
    for (std::size_t i = 0; i < 4; ++i) { red[i * 4] = 255; red[i * 4 + 3] = 255; }
    const War3RenderMipRgbaV2 redMip{sizeof(War3RenderMipRgbaV2), 2, 2, red.size(), red.data()};
    const War3RenderTextureMipChainV2 texture{sizeof(War3RenderTextureMipChainV2), 1, 0, 1, 1, &redMip};
    const War3RenderModelLayerV2 layer{0, 0, 1, 1.0f};
    const War3RenderModelMeshV2 mesh{0, 6, 0, 0, 1};
    const War3RenderModelV2 model{0, 1};
    const War3RenderModelInstanceV2 instance{0, {1,0,0,0, 0,1,0,0, 0,0,1,150}, {1,1,1}};
    const War3RenderModelSceneV2 scene{sizeof(scene), 4, 6, 1, 1, 1, 1, 1, vertices.data(), indices.data(), &layer,
        &mesh, &model, &instance, &texture};
    Require(api->submitModelScene(renderer.handle, &scene) == 0, "point light caster scene rejected");
    const auto off = Capture(renderer, 320, 240, 2121);
    const auto view = ReadView(renderer);

    std::uint64_t revision = 0;
    War3RenderPointLightStatusV2 initial{sizeof(initial)};
    Require(api->getPointLightStatus(renderer.handle, &initial) == 0, "point light status read failed");
    revision = initial.settingsRevision;
    const auto apply = [&](const War3RenderPointLightsV2* value) {
        Require(api->setPointLights(renderer.handle, value) == 0, "point lights rejected");
        auto pixels = Capture(renderer, 320, 240, 2121);
        const auto frame = ReadView(renderer).frameCount;
        const auto status = WaitPointLightStatus(renderer, frame, ++revision);
        return std::pair{std::move(pixels), status};
    };
    const auto within = [](const std::array<int, 3>& actual, const std::array<int, 3>& expected, int tolerance) {
        for (std::size_t c = 0; c < 3; ++c) if (std::abs(actual[c] - expected[c]) > tolerance) return false;
        return true;
    };
    const auto print = [](const char* name, const std::array<int, 3>& value) {
        std::cout << name << '=' << value[0] << ',' << value[1] << ',' << value[2] << ' ';
    };
    const auto offShadow = PixelAt(off, view, 300, 0), offSide = PixelAt(off, view, 300, 250), offFar = PixelAt(off, view, 1400, -1000);
    Require(offShadow[2] > 40 && offShadow[2] < 200 && offSide[2] > 40 && offSide[2] < 200, "point light scene not drawn as expected");

    // 只照亮：两处都变亮（蓝色通道是地面的颜色），半径外的地方不变。
    const auto [lit, litStatus] = apply(&plain);
    print("off-shadow", offShadow); print("lit-shadow", PixelAt(lit, view, 300, 0)); print("lit-side", PixelAt(lit, view, 300, 250));
    Require(PixelAt(lit, view, 300, 0)[2] > offShadow[2] + 20 && PixelAt(lit, view, 300, 250)[2] > offSide[2] + 20,
        "point light did not light the ground");
    Require(within(PixelAt(lit, view, 1400, -1000), offFar, 1), "ground beyond the light range changed");
    Require((litStatus.flags & WAR3_RENDER_POINT_LIGHTS_DRAWN) && !(litStatus.flags & WAR3_RENDER_POINT_LIGHTS_SHADOW_DRAWN)
        && litStatus.lightCount == 1 && litStatus.shadowLightCount == 0 && litStatus.shadowResolution == 0, "lit status facts");

    // 投影：影子里回到不亮，影子外与只照亮时相同。
    const auto [cast, castStatus] = apply(&shadowed);
    print("cast-shadow", PixelAt(cast, view, 300, 0)); print("cast-side", PixelAt(cast, view, 300, 250)); std::cout << '\n';
    Require(within(PixelAt(cast, view, 300, 0), offShadow, 8), "point shadow did not remove the light");
    Require(within(PixelAt(cast, view, 300, 250), PixelAt(lit, view, 300, 250), 3), "point shadow darkened lit ground");
    Require((castStatus.flags & WAR3_RENDER_POINT_LIGHTS_DRAWN) && (castStatus.flags & WAR3_RENDER_POINT_LIGHTS_SHADOW_DRAWN)
        && !(castStatus.flags & (WAR3_RENDER_POINT_LIGHTS_UNSUPPORTED | WAR3_RENDER_POINT_LIGHTS_RESOLUTION_REDUCED))
        && castStatus.lightCount == 1 && castStatus.shadowLightCount == 1 && castStatus.shadowResolution == 512
        // 地面是旧网格（不投影）；方片只画在照得到它的面上（这里只有 +X 面）。
        && castStatus.casterDrawCount >= 1 && castStatus.casterDrawCount <= 6, "point shadow status facts");
    if (castStatus.flags & WAR3_RENDER_POINT_LIGHTS_GPU_TIME) Require(castStatus.casterGpuNs > 0, "point caster GPU time missing");
    std::cout << "point light status: frame " << castStatus.frameCount << ", revision " << castStatus.settingsRevision
        << ", caster draws " << castStatus.casterDrawCount << ", caster " << castStatus.casterGpuNs << " ns\n";

    // 投影强度取 0..1 的小数：影子里在不亮与全亮之间。
    auto half = shadowed;
    half.lights[0].shadowIntensity = 0.5f;
    const auto halfShadow = PixelAt(apply(&half).first, view, 300, 0);
    Require(halfShadow[2] > offShadow[2] + 5 && halfShadow[2] < PixelAt(lit, view, 300, 0)[2] - 5, "half shadow intensity");
    // 0.1.30：只带“不投影”位（16，不带不受光）的层不进立方面、不计投射物 draw；影子该落的地面和只照亮时一样。
    // 这一层自己照旧受光：它那一点 (0,0) 的像素和标志为 0 的同一层一样。
    {
        const War3RenderModelLayerV2 plainLayer{0, 0, 0, 1.0f};
        auto plainScene = scene;
        plainScene.layers = &plainLayer;
        Require(api->submitModelScene(renderer.handle, &plainScene) == 0, "plain lit point scene rejected");
        const auto plainCast = apply(&shadowed).first;
        const War3RenderModelLayerV2 helper{0, 0, WAR3_RENDER_MODEL_NO_SHADOW_CAST, 1.0f};
        auto changed = scene;
        changed.layers = &helper;
        Require(api->submitModelScene(renderer.handle, &changed) == 0, "no-shadow-cast point scene rejected");
        const auto [helperCast, helperStatus] = apply(&shadowed);
        print("plain-self", PixelAt(plainCast, view, 0, 0)); print("helper-self", PixelAt(helperCast, view, 0, 0));
        Require(within(PixelAt(helperCast, view, 0, 0), PixelAt(plainCast, view, 0, 0), 3),
            "no-shadow-cast layer is lit differently from the same layer without flags");
        print("helper-shadow", PixelAt(helperCast, view, 300, 0)); std::cout << "helper caster draws " << helperStatus.casterDrawCount << '\n';
        Require(within(PixelAt(helperCast, view, 300, 0), PixelAt(lit, view, 300, 0), 3) && helperStatus.casterDrawCount == 0,
            "no-shadow-cast layer blocked the point light or counted as a caster");
        Require(api->submitModelScene(renderer.handle, &scene) == 0, "point light caster scene restore rejected");
    }

    // 裁剪开与关（AUDASTRA_SUN_SHADOW_CULL=0）逐像素相同；开时方片只画在照得到它的面上。
    Require(SetEnvironmentVariableA("AUDASTRA_SUN_SHADOW_STATS", "1") != 0, "cull stats switch not set");
    Require(SetEnvironmentVariableA("AUDASTRA_SUN_SHADOW_CULL", "0") != 0, "cull switch not set");
    const auto [full, fullStatus] = apply(&shadowed);
    SetEnvironmentVariableA("AUDASTRA_SUN_SHADOW_CULL", nullptr);
    SetEnvironmentVariableA("AUDASTRA_SUN_SHADOW_STATS", nullptr);
    std::cout << "point shadow cull: caster draws " << castStatus.casterDrawCount << " culled, " << fullStatus.casterDrawCount
        << " without culling\n";
    Require(full == cast, "culling changed the point shadow frame");
    Require(fullStatus.casterDrawCount == 6 && castStatus.casterDrawCount < fullStatus.casterDrawCount,
        "culling did not drop point caster draws");

    // 关（没有 ENABLED）与清空：逐位回到没设时，状态不再标画了。
    auto disabled = shadowed;
    disabled.flags = 0;
    const auto [dark, darkStatus] = apply(&disabled);
    Require(dark == off && !(darkStatus.flags & WAR3_RENDER_POINT_LIGHTS_DRAWN), "disabled point lights changed the frame");
    const auto [cleared, clearedStatus] = apply(nullptr);
    Require(cleared == off && !(clearedStatus.flags & WAR3_RENDER_POINT_LIGHTS_DRAWN), "clearing point lights did not restore the frame");

    // 太阳阴影开着：一盏远在画面外、照不到任何像素的灯不改变画面（带点光的接收端与只有太阳的逐位相同）。
    auto sun = SunShadowTestSettings();
    Require(api->setSunShadows(renderer.handle, &sun) == 0, "sun shadows for the point light check rejected");
    (void)Capture(renderer, 320, 240, 2121); // 先画一帧让级联落定
    const auto sunOnly = Capture(renderer, 320, 240, 2121);
    auto distant = shadowed;
    distant.lights[0].position[0] = 50000; distant.lights[0].position[1] = 50000;
    distant.lights[0].range = 100;
    const auto [sunWithLight, distantStatus] = apply(&distant);
    Require((distantStatus.flags & WAR3_RENDER_POINT_LIGHTS_DRAWN) != 0, "distant point light not in the light block");
    Require(sunWithLight == sunOnly, "an unseen point light changed the sun shadow frame");
    War3RenderSunShadowsV2 sunOff{sizeof(sunOff)};
    Require(api->setSunShadows(renderer.handle, &sunOff) == 0, "sun shadows off rejected");
    apply(nullptr);

    {
        std::vector<std::uint8_t> gray(16);
        for (std::size_t i = 0; i < 4; ++i) { gray[i * 4] = gray[i * 4 + 1] = gray[i * 4 + 2] = 128; gray[i * 4 + 3] = 255; }
        const War3RenderMipRgbaV2 grayMip{sizeof(War3RenderMipRgbaV2), 2, 2, gray.size(), gray.data()};
        const War3RenderTextureMipChainV2 grayTexture{sizeof(War3RenderTextureMipChainV2), 1, 0, 1, 1, &grayMip};
        // 0..3：60×60 的水平方片；4..7：2000 宽、1600 高的竖墙（y = 0 平面，法线属性朝上，按环境光照成中灰）。
        const std::array<War3RenderModelVertexV2, 8> pieces{{
            {-30,-30,0, 0,0,1, 0.25f,0.75f}, {30,-30,0, 0,0,1, 0.75f,0.75f}, {-30,30,0, 0,0,1, 0.25f,0.25f}, {30,30,0, 0,0,1, 0.75f,0.25f},
            {-1000,0,0, 0,0,1, 0.25f,0.75f}, {1000,0,0, 0,0,1, 0.75f,0.75f}, {-1000,0,1600, 0,0,1, 0.25f,0.25f},
            {1000,0,1600, 0,0,1, 0.75f,0.25f}}};
        const std::array<War3RenderModelLayerV2, 2> pieceLayers{layer, layer};
        const std::array<War3RenderModelMeshV2, 2> pieceMeshes{{{0, 6, 0, 0, 1}, {0, 6, 4, 1, 1}}};
        const std::array<War3RenderModelV2, 2> pieceModels{{{0, 1}, {1, 1}}};
        struct Direction { const char* name; float caster[3]; float shadow[3]; float open[3]; bool wall; };
        // 灯 (0,0,200)。地面上影子离灯的水平距离是方片的两倍（方片在灯与地面正中），横向偏移同样加倍；墙在 y = 300。
        const Direction directions[]{
            {"+x", {150, 40, 100}, {300, 80, 0}, {-300, 0, 0}, false},     // 影子 x∈[240,360]、y∈[20,140]
            {"-x", {-150, -40, 100}, {-300, -80, 0}, {300, 0, 0}, false},
            {"+y", {40, 150, 100}, {80, 300, 0}, {0, -300, 0}, false},
            {"-y", {-40, -150, 100}, {-80, -300, 0}, {0, 300, 0}, false},
            {"down", {40, 25, 100}, {110, 80, 0}, {300, 0, 0}, false},     // 影子 x∈[20,140]、y∈[−10,110]，取样点在方片外
            {"up", {60, 150, 500}, {120, 300, 800}, {-300, 300, 820}, true}}; // 墙上 x 约 [50,225]、z∈[700,950]
        char shotDirectory[MAX_PATH]{};
        const auto shotLength = GetEnvironmentVariableA("AUDASTRA_POINT_DIRECTION_SHOTS", shotDirectory, MAX_PATH);
        auto plainAt = PointLightTestSettings(false), castAt = PointLightTestSettings(true);
        for (auto* lights : {&plainAt, &castAt}) {
            lights->lights[0].position[0] = 0; lights->lights[0].position[1] = 0; lights->lights[0].position[2] = 200;
        }
        const War3RenderCameraV2 low{sizeof(low), 0, 300, 700, 2500, -1.5707963f, 0.05f};
        const War3RenderCameraProjectionV2 preview{sizeof(preview), WAR3_RENDER_PROJECTION_PERSPECTIVE, 0.78539816f, 0, 100, 1000000};
        Require(api->setCameraProjection(renderer.handle, &preview) == 0, "direction projection rejected");
        for (const auto& direction : directions) {
            Require(api->setCamera(renderer.handle, direction.wall ? &low : &camera) == 0, "direction camera rejected");
            std::vector<War3RenderModelInstanceV2> placed{{0, {1,0,0,direction.caster[0], 0,1,0,direction.caster[1],
                0,0,1,direction.caster[2]}, {1,1,1}}};
            if (direction.wall) placed.push_back({1, {1,0,0,0, 0,1,0,300, 0,0,1,0}, {1,1,1}});
            const War3RenderModelSceneV2 placedScene{sizeof(placedScene), 8, 6, 2, 2, 2, static_cast<std::uint32_t>(placed.size()), 1,
                pieces.data(), indices.data(), pieceLayers.data(), pieceMeshes.data(), pieceModels.data(), placed.data(), &grayTexture};
            Require(api->submitModelScene(renderer.handle, &placedScene) == 0, "direction scene rejected");
            const auto unlit = apply(nullptr).first;
            const auto directionView = ReadView(renderer);
            const auto plainLit = apply(&plainAt).first;
            const auto [shadowLit, shadowStatus] = apply(&castAt);
            const auto at = [&](const std::vector<std::uint8_t>& pixels, const float (&p)[3]) {
                return PixelAt(pixels, directionView, p[0], p[1], p[2]);
            };
            std::cout << "point direction " << direction.name << ": ";
            print("unlit-shadow", at(unlit, direction.shadow)); print("lit-shadow", at(plainLit, direction.shadow));
            print("cast-shadow", at(shadowLit, direction.shadow)); print("cast-open", at(shadowLit, direction.open));
            std::cout << "draws " << shadowStatus.casterDrawCount << '\n';
            Require(at(plainLit, direction.shadow)[2] > at(unlit, direction.shadow)[2] + 15
                && at(plainLit, direction.open)[2] > at(unlit, direction.open)[2] + 15, "direction samples not lit");
            Require(within(at(shadowLit, direction.shadow), at(unlit, direction.shadow), 8),
                "the shadow did not fall on the side away from the light");
            Require(within(at(shadowLit, direction.open), at(plainLit, direction.open), 3), "the side toward the light was shadowed");
            Require((shadowStatus.flags & WAR3_RENDER_POINT_LIGHTS_SHADOW_DRAWN) && shadowStatus.shadowLightCount == 1,
                "direction shadow not drawn");
            if (shotLength > 0 && shotLength < MAX_PATH) {
                SaveBmp(std::filesystem::path(shotDirectory) / (std::string("point-") + direction.name + ".bmp"), shadowLit, 320, 240);
                SaveBmp(std::filesystem::path(shotDirectory) / (std::string("point-") + direction.name + "-lit.bmp"), plainLit, 320, 240);
            }
        }
        Require(api->setCamera(renderer.handle, &camera) == 0, "camera restore rejected");
        const War3RenderCameraProjectionV2 legacy{sizeof(legacy), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
        Require(api->setCameraProjection(renderer.handle, &legacy) == 0, "projection restore rejected");
        apply(nullptr);
    }
    const War3RenderModelSceneV2 empty{sizeof(empty), 0, 0, 0, 0, 0, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    Require(api->submitModelScene(renderer.handle, &empty) == 0, "point light scene clear rejected");
    std::cout << "point lights: capability, invalid settings, lit and out-of-range ground, cube shadow removes the light and leaves "
        "lit ground, fractional shadow intensity, culling exact, disable and clear restore, unseen light leaves the sun shadow "
        "frame unchanged, shadows on the far side for all six cube faces passed\n";
}
