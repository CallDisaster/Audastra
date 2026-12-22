#pragma once
// 动态水面（RenderPluginTerrainWater.h）的 CPU 副本与 Scene.hlsl 的 TerrainWater 常量（b6），两个渲染后端共用。
#include "War3MapCore/RenderPluginTerrainWater.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace War3Map::Render {

// 插件入口已按合同校验；贴图按帧、再按级连续存放，各帧布局相同。
struct TerrainWaterData {
    struct Level { std::uint32_t width = 0, height = 0; std::size_t offset = 0; }; // offset：在一帧之内的字节位置
    std::uint32_t flags = 0, cells = 1, frameCount = 0;
    float minDepth = 0, maxDepth = 1;
    std::array<std::uint32_t, WAR3_RENDER_TERRAIN_WATER_RAMP_SIZE> ramp{}; // RGBA8，R 在低 8 位
    std::vector<Level> levels;
    std::size_t frameBytes = 0;
    std::vector<std::uint8_t> rgba;
    [[nodiscard]] const std::uint8_t* Pixels(std::uint32_t frame, std::size_t level) const noexcept {
        return rgba.data() + frame * frameBytes + levels[level].offset;
    }
};

struct TerrainWaterConstants {
    std::array<std::uint32_t, WAR3_RENDER_TERRAIN_WATER_RAMP_SIZE> ramp{};
    float minDepth = 0, inverseDepth = 1, inverseCells = 1, frame = 0;
    float lit = 0, padding[3]{};
};
static_assert(sizeof(TerrainWaterConstants) == 1056);

[[nodiscard]] inline TerrainWaterConstants MakeTerrainWaterConstants(const TerrainWaterData& water) noexcept {
    TerrainWaterConstants constants;
    constants.ramp = water.ramp;
    constants.minDepth = water.minDepth;
    constants.inverseDepth = 1.0f / (water.maxDepth - water.minDepth);
    constants.inverseCells = 1.0f / static_cast<float>(water.cells);
    constants.lit = (water.flags & WAR3_RENDER_TERRAIN_WATER_LIT) ? 1.0f : 0.0f;
    return constants;
}

} // namespace War3Map::Render
