#pragma once

// 由 RenderD3D11Tests.cpp 在 RenderTerrainLightChecks.h 之后包含：动态水面（RenderPluginTerrainWater.h）。
// 两个后端都报能力。水面逐像素与 CPU 参考比对：由 MVP 反求像素对应的水面点，按合同取色、平铺、打光、加雾、混合；
// 格与格之间的像素一样参与比对，所以接缝、逐格取色或行列弄反都会失败。

struct TerrainWaterFixture {
    std::uint32_t frames, mips, size = 8;
    std::vector<std::vector<std::uint8_t>> rgba;
    std::vector<War3RenderMipRgbaV2> levels;
    War3RenderTerrainWaterV2 water{};
    TerrainWaterFixture(std::uint32_t frameCount, std::uint32_t mipCount) : frames(frameCount), mips(mipCount) {
        for (std::uint32_t frame = 0; frame < frames; ++frame) for (std::uint32_t level = 0; level < mips; ++level) {
            const auto width = std::max(1u, size >> level);
            auto& pixels = rgba.emplace_back(std::size_t(width) * width * 4);
            for (std::uint32_t y = 0; y < width; ++y) for (std::uint32_t x = 0; x < width; ++x) {
                auto* texel = &pixels[(std::size_t(y) * width + x) * 4];
                texel[0] = std::uint8_t(60 + x * 24 + frame * 3); texel[1] = std::uint8_t(220 - y * 22 - frame * 5);
                texel[2] = std::uint8_t(frame ? 40 : 200); texel[3] = std::uint8_t((x + y * 3) % 5 ? 255 : 150);
            }
        }
        for (std::uint32_t index = 0; index < frames * mips; ++index) {
            const auto width = std::max(1u, size >> (index % mips));
            levels.push_back({sizeof(War3RenderMipRgbaV2), width, width, rgba[index].size(), rgba[index].data()});
        }
        water.structSize = sizeof(water); water.cells = 2; water.frameCount = frames; water.mipCount = mips;
        water.minDepth = 40; water.maxDepth = 120;
        for (std::uint32_t i = 0; i < 256; ++i) {
            water.ramp[i][0] = std::uint8_t(i); water.ramp[i][1] = std::uint8_t(255 - i / 2);
            water.ramp[i][2] = 210; water.ramp[i][3] = std::uint8_t(90 + i / 2);
        }
        water.frames = levels.data();
    }
};

// shade：乘进顶点色的光（不受光时全 1）。返回参与比对的像素数，并给出最大通道差。
std::size_t CompareTerrainWater(const TerrainGridFixture& grid, const TerrainWaterFixture& fixture, std::uint32_t frame,
    const War3RenderEnvironmentV2& environment, const std::array<float, 3>& shade, const float (&viewProjection)[16],
    const std::vector<std::uint8_t>& background, const std::vector<std::uint8_t>& image, int width, int height, int& peak) {
    using namespace DirectX;
    XMFLOAT4X4 values{};
    std::memcpy(&values, viewProjection, sizeof(values));
    const auto matrix = XMLoadFloat4x4(&values);
    const auto inverse = XMMatrixInverse(nullptr, matrix);
    const float waterZ = grid.water[0].waterZ;
    // 像素中心对应的水面点，以格为单位；不在三个水格里返回假。
    const auto locate = [&](float px, float py, float& gx, float& gy, float& w) {
        const auto unproject = [&](float depth) {
            return XMVector3TransformCoord(XMVectorSet(px / width * 2 - 1, 1 - py / height * 2, depth, 1), inverse);
        };
        XMFLOAT3 a, b;
        XMStoreFloat3(&a, unproject(0.2f)); XMStoreFloat3(&b, unproject(0.9f));
        const float t = (waterZ - a.z) / (b.z - a.z);
        const float x = a.x + (b.x - a.x) * t, y = a.y + (b.y - a.y) * t;
        XMFLOAT4 projected;
        XMStoreFloat4(&projected, XMVector4Transform(XMVectorSet(x, y, waterZ, 1), matrix));
        w = projected.w;
        gx = (x + 128) / 128; gy = (y + 128) / 128;
        return w > 0 && gx > 0 && gy > 0 && gx < 2 && gy < 2 && !(gx < 1 && gy < 1);
    };
    const auto corner = [&](int x, int y) {
        const auto i = y * 3 + x;
        const float t = std::clamp((waterZ - grid.ground[i].groundZ - fixture.water.minDepth)
            * (1.0f / (fixture.water.maxDepth - fixture.water.minDepth)), 0.0f, 1.0f);
        const auto& entry = fixture.water.ramp[static_cast<int>(t * 255.0f)];
        std::array<float, 4> color{};
        for (int c = 0; c < 4; ++c) color[c] = entry[c] / 255.0f;
        for (int c = 0; c < 3; ++c) color[c] = std::clamp(color[c] * shade[c], 0.0f, 1.0f);
        return color;
    };
    const auto sample = [&](float u, float v, int channel) {
        const int size = static_cast<int>(fixture.size);
        const auto& pixels = fixture.rgba[std::size_t(frame) * fixture.mips];
        const float x = u * size - 0.5f, y = v * size - 0.5f;
        const float fx = x - std::floor(x), fy = y - std::floor(y);
        const auto texel = [&](int dx, int dy) {
            const int tx = ((static_cast<int>(std::floor(x)) + dx) % size + size) % size;
            const int ty = ((static_cast<int>(std::floor(y)) + dy) % size + size) % size;
            return pixels[(std::size_t(ty) * size + tx) * 4 + channel] / 255.0f;
        };
        return (texel(0, 0) * (1 - fx) + texel(1, 0) * fx) * (1 - fy) + (texel(0, 1) * (1 - fx) + texel(1, 1) * fx) * fy;
    };
    std::size_t compared = 0;
    peak = 0;
    for (int py = 1; py + 1 < height; ++py) for (int px = 1; px + 1 < width; ++px) {
        float gx = 0, gy = 0, w = 0, unused[3];
        bool inside = locate(px + 0.5f, py + 0.5f, gx, gy, w);
        for (const auto& step : {std::pair{-1, 0}, std::pair{1, 0}, std::pair{0, -1}, std::pair{0, 1}})
            inside = inside && locate(px + 0.5f + step.first, py + 0.5f + step.second, unused[0], unused[1], unused[2]);
        if (!inside) continue;
        const int cx = std::min(1, static_cast<int>(gx)), cy = std::min(1, static_cast<int>(gy));
        const float fx = gx - cx, fy = gy - cy;
        const auto c0 = corner(cx, cy), c1 = corner(cx + 1, cy), c2 = corner(cx, cy + 1), c3 = corner(cx + 1, cy + 1);
        std::array<float, 4> color{};
        for (int c = 0; c < 4; ++c) {
            const float vertex = fx + fy <= 1 ? c0[c] + fx * (c1[c] - c0[c]) + fy * (c2[c] - c0[c])
                : c3[c] + (1 - fx) * (c2[c] - c3[c]) + (1 - fy) * (c1[c] - c3[c]);
            color[c] = vertex * sample(gx / fixture.water.cells, gy / fixture.water.cells, c);
        }
        const float keep = environment.fogMode == WAR3_RENDER_FOG_EXP ? std::exp(-w * environment.fogDensity) : 1.0f;
        const auto at = (std::size_t(py) * width + px) * 4;
        for (int c = 0; c < 3; ++c) {
            const float source = environment.fogColor[c] + (color[c] - environment.fogColor[c]) * keep;
            const float expected = (source * color[3] + background[at + c] / 255.0f * (1 - color[3])) * 255.0f;
            peak = std::max(peak, static_cast<int>(std::lround(std::abs(expected - image[at + c]))));
        }
        ++compared;
    }
    return compared;
}

void TestTerrainWater(const RendererOwner& renderer) {
    const auto* api = renderer.api;
    Require(api->structSize >= offsetof(War3RenderPluginApiV2, setTerrainWaterFrame) + sizeof(api->setTerrainWaterFrame)
        && api->setTerrainWater && api->setTerrainWaterFrame, "terrain water tail absent");
    std::uint32_t flags = 0;
    Require(api->getViewportLightingCapabilities(renderer.handle, &flags) == 0
        && (flags & WAR3_RENDER_VIEWPORT_CAP_TERRAIN_WATER), "terrain water capability absent");
    TerrainWaterFixture fixture(2, 1);
    Require(api->setTerrainWater(nullptr, &fixture.water) != 0, "null renderer terrain water accepted");
    Require(api->setTerrainWaterFrame(renderer.handle, 0) != 0, "a water frame was accepted without water");
    for (int which = 0; which < 16; ++which) {
        auto broken = fixture;
        auto& w = broken.water;
        broken.water.frames = broken.levels.data();
        switch (which) {
        case 0: ++w.structSize; break;
        case 1: w.flags = 2; break;
        case 2: w.cells = 0; break;
        case 3: w.cells = WAR3_RENDER_TERRAIN_WATER_MAX_CELLS + 1; break;
        case 4: w.frameCount = 0; break;
        case 5: w.frameCount = WAR3_RENDER_TERRAIN_WATER_MAX_FRAMES + 1; break;
        case 6: w.mipCount = 0; break;
        case 7: w.mipCount = WAR3_RENDER_TERRAIN_WATER_MAX_MIPS + 1; break;
        case 8: w.reserved = 1; break;
        case 9: w.minDepth = w.maxDepth; break;
        case 10: w.maxDepth = std::numeric_limits<float>::infinity(); break;
        case 11: w.frames = nullptr; break;
        case 12: broken.levels[1].width = 4; break;          // 两帧尺寸不同
        case 13: --broken.levels[1].rgbaByteCount; break;
        case 14: broken.levels[0].rgba = nullptr; break;
        default: broken.levels[0].width = broken.levels[1].width = WAR3_RENDER_TERRAIN_WATER_MAX_DIMENSION * 2; break;
        }
        Require(api->setTerrainWater(renderer.handle, &w) != 0, "invalid terrain water accepted");
    }

    constexpr int width = 320, height = 240;
    Require(api->resize(renderer.handle, width, height) == 0, "terrain water resize rejected");
    const War3RenderCameraProjectionV2 reset{sizeof(reset), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
    Require(api->setCameraProjection(renderer.handle, &reset) == 0, "terrain water projection rejected");
    War3RenderEnvironmentV2 environment{sizeof(environment), {0.3f, -0.5f, 0.8f}, {0.7f, 0.6f, 0.4f}, {0.2f, 0.3f, 0.5f},
        WAR3_RENDER_FOG_NONE, 0, 1, 0, {0.6f, 0.5f, 0.9f}, 0, 0, 0, 0, 0, 0, nullptr};
    Require(api->setEnvironment(renderer.handle, &environment) == 0, "terrain water environment rejected");
    const War3RenderCameraV2 camera{sizeof(camera), 0, 0, 100, 420, -0.5f, 0.9f};
    Require(api->setCamera(renderer.handle, &camera) == 0, "terrain water camera rejected");
    // 平的水面盖在起伏的地面上方：各格角水深不同，参考才能由一个平面反求。
    TerrainGridFixture grid;
    for (auto& corner : grid.water) corner.waterZ = 100;
    const auto submit = [&](std::uint64_t revision) {
        const auto frame = grid.Frame(revision);
        Require(api->submitTerrainGridFrame(renderer.handle, &frame) == 0, "terrain water grid rejected");
    };
    submit(2160);
    const auto stationary = CaptureFrame(renderer, width, height, 2160, camera).pixels; // 帧里的静态图集

    // 全透明的水面不画，得到只有地面的底图。
    const auto background = [&](std::uint64_t revision) {
        auto clear = fixture;
        clear.water.frames = clear.levels.data();
        for (auto& entry : clear.water.ramp) entry[3] = 0;
        Require(api->setTerrainWater(renderer.handle, &clear.water) == 0, "transparent terrain water rejected");
        return CaptureFrame(renderer, width, height, revision, camera).pixels;
    };
    std::size_t compared = 0;
    int peak = 0, worst = 0;
    const auto check = [&](std::uint32_t frame, const std::array<float, 3>& shade, const std::vector<std::uint8_t>& below,
        std::uint64_t revision, const char* what) {
        const auto image = CaptureFrame(renderer, width, height, revision, camera).pixels;
        compared = CompareTerrainWater(grid, fixture, frame, environment, shade, ReadView(renderer).viewProjection, below, image,
            width, height, peak);
        worst = std::max(worst, peak);
        if (compared < 8000 || peak > 3) throw std::runtime_error(std::string("terrain water differs from the reference: ")
            + what + ", " + std::to_string(compared) + " pixels, max channel difference " + std::to_string(peak));
        return image;
    };
    const std::array<float, 3> unlit{1, 1, 1};
    const auto below = background(2160);
    Require(below != stationary, "the still water was not visible in the terrain water fixture");
    Require(api->setTerrainWater(renderer.handle, &fixture.water) == 0, "terrain water rejected");
    const auto first = check(0, unlit, below, 2160, "frame 0");
    Require(api->setTerrainWaterFrame(renderer.handle, 1) == 0 && api->setTerrainWaterFrame(renderer.handle, 2) != 0,
        "terrain water frame range is wrong");
    const auto second = check(1, unlit, below, 2160, "frame 1");
    Require(second != first, "changing the water frame did not change the image");
    submit(2161); // 重交地表不清除水面，也不改当前帧
    Require(check(1, unlit, below, 2161, "after a terrain resubmit") == second, "a terrain resubmit changed the water");

    // 受光：光取 setEnvironment，或（Vulkan）setTerrainLight；法线恒朝上。
    const auto shadeOf = [](const auto& light) {
        const auto& l = light.towardLight;
        const float facing = std::max(l[2] / std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]), 0.0f);
        std::array<float, 3> shade{};
        for (int c = 0; c < 3; ++c) shade[c] = light.ambientColor[c] + light.lightColor[c] * facing;
        return shade;
    };
    fixture.water.flags = WAR3_RENDER_TERRAIN_WATER_LIT;
    Require(api->setTerrainWater(renderer.handle, &fixture.water) == 0, "lit terrain water rejected");
    Require(check(0, shadeOf(environment), below, 2161, "lit") != first, "the light did not change the water"); // 重设后回到第 0 帧
    if (testedVulkan) {
        const War3RenderTerrainLightV2 light{sizeof(light), {-0.4f, 0.6f, 0.7f}, {1.2f, 0.9f, 0.5f}, {0.4f, 0.15f, 0.25f}, {0, 0}};
        Require(api->setTerrainLight(renderer.handle, &light) == 0, "terrain water light rejected");
        (void)check(0, shadeOf(light), below, 2161, "lit by the terrain light");
        Require(api->setTerrainLight(renderer.handle, nullptr) == 0, "terrain water light clear rejected");
    }
    environment.fogMode = WAR3_RENDER_FOG_EXP; environment.fogDensity = 0.0012f;
    Require(api->setEnvironment(renderer.handle, &environment) == 0, "terrain water fog rejected");
    const auto foggy = background(2161);
    Require(api->setTerrainWater(renderer.handle, &fixture.water) == 0, "terrain water in fog rejected");
    (void)check(0, shadeOf(environment), foggy, 2161, "in fog");
    environment.fogMode = WAR3_RENDER_FOG_NONE; environment.fogDensity = 0;
    Require(api->setEnvironment(renderer.handle, &environment) == 0, "terrain water fog clear rejected");

    // 远处用小级：级 0 全黑、其余全白，远看水面发白，近看发黑。
    TerrainWaterFixture chain(1, 4);
    for (std::uint32_t level = 0; level < 4; ++level) std::fill(chain.rgba[level].begin(), chain.rgba[level].end(), std::uint8_t(level ? 255 : 0));
    for (std::size_t i = 3; i < chain.rgba[0].size(); i += 4) chain.rgba[0][i] = 255;
    for (auto& entry : chain.water.ramp) entry[0] = entry[1] = entry[2] = entry[3] = 255;
    chain.water.cells = 1;
    Require(api->setTerrainWater(renderer.handle, &chain.water) == 0, "terrain water mip chain rejected");
    const auto brightest = [&](float distance) { // 画面里最亮的像素；背景和地表都暗于 128，相邻两级之间可以混合
        auto view = camera; view.distance = distance;
        Require(api->setCamera(renderer.handle, &view) == 0, "terrain water mip camera rejected");
        const auto image = CaptureFrame(renderer, width, height, 2161, view).pixels;
        int brightestPixel = 0;
        for (std::size_t i = 0; i < image.size(); i += 4)
            brightestPixel = std::max(brightestPixel, std::min({int(image[i]), int(image[i + 1]), int(image[i + 2])}));
        return brightestPixel;
    };
    const auto closeUp = brightest(420), farAway = brightest(9000);
    std::cout << "terrain water mip chain: brightest pixel " << closeUp << " near, " << farAway << " far\n";
    Require(closeUp < 128 && farAway > 192, "terrain water ignores the mip chain");
    Require(api->setCamera(renderer.handle, &camera) == 0, "terrain water camera reset rejected");

    // 清除后逐像素回到静态图集。
    Require(api->setTerrainWater(renderer.handle, nullptr) == 0 && api->setTerrainWaterFrame(renderer.handle, 0) != 0,
        "terrain water clear rejected");
    submit(2160);
    Require(CaptureFrame(renderer, width, height, 2160, camera).pixels == stationary, "clearing the terrain water did not restore the frame");
    std::cout << "terrain water: capability, invalid input, " << compared << " pixels per image against the reference (max channel difference "
        << worst << "), frame change, light, fog, mip chain, clear restores passed\n";
}
