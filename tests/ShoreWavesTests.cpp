// 岸边浪花摆在哪里。期望值按 1.27a 的表手写，不是用被测函数算出来的。
#include "War3MapCore/MapData/ShoreWaves.h"

#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace War3Map::MapData;

namespace {
void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }

constexpr float kOffset = -90.0f, kDepth = 25.0f;

// 平地在 0，水面在 0：有水的角地面低 100。
TerrainGridSnapshot Ground(std::uint32_t width, std::uint32_t height) {
    TerrainGridSnapshot terrain;
    terrain.header.width = width; terrain.header.height = height;
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            TerrainVertex vertex;
            vertex.position = {-512.0f + 128.0f * static_cast<float>(x), 256.0f + 128.0f * static_cast<float>(y), 0.0f};
            vertex.waterBaseHeight = -kOffset; // 水面高度 0
            vertex.cliffAndLayerRaw = 2;
            terrain.vertices.push_back(vertex);
        }
    return terrain;
}
void Flood(TerrainVertex& vertex, float depth = 100.0f) {
    vertex.textureAndFlagsRaw |= 0x40;
    vertex.position[2] = -depth;
}

void EveryCornerCombination() {
    using enum ShoreWaveShape;
    struct Expected { bool shown; ShoreWaveShape shape; unsigned degrees; };
    // 下标的四位依次是西南、东南、西北、东北有没有水。
    const std::array<Expected, 16> table{{
        {false, Straight, 0}, {true, InsideCorner, 90}, {true, InsideCorner, 180}, {true, Straight, 270},
        {true, InsideCorner, 0}, {true, Straight, 180}, {false, Straight, 0}, {true, OutsideCorner, 270},
        {true, InsideCorner, 270}, {false, Straight, 0}, {true, Straight, 0}, {true, OutsideCorner, 0},
        {true, Straight, 90}, {true, OutsideCorner, 180}, {true, OutsideCorner, 90}, {false, Straight, 0}}};
    for (unsigned corners = 0; corners < table.size(); ++corners) {
        auto terrain = Ground(2, 2);
        for (unsigned i = 0; i < 4; ++i) if (corners >> i & 1) Flood(terrain.vertices[i]);
        const auto waves = ShoreWaves(terrain, kOffset, kDepth);
        const auto name = "corner combination " + std::to_string(corners);
        Require(waves.size() == (table[corners].shown ? 1u : 0u), name + " shows the right number of waves");
        if (waves.empty()) continue;
        Require(waves[0].shape == table[corners].shape && waves[0].degrees == table[corners].degrees, name + " has the right piece");
        Require(waves[0].position == std::array<float, 3>{-448.0f, 320.0f, 0.0f}, name + " sits in the middle of the cell on the water");
    }
}

void DepthCliffsAndHeights() {
    auto terrain = Ground(2, 2);
    Flood(terrain.vertices[0], 25.0f);
    Require(ShoreWaves(terrain, kOffset, kDepth).empty(), "water no deeper than the limit does not count");
    Flood(terrain.vertices[0], 25.5f);
    Require(ShoreWaves(terrain, kOffset, kDepth).size() == 1, "a little deeper counts");
    terrain.vertices[0].textureAndFlagsRaw = 0;
    Require(ShoreWaves(terrain, kOffset, kDepth).empty(), "a low place without water does not count");

    Flood(terrain.vertices[0]);
    terrain.vertices[3].cliffAndLayerRaw = 3;
    Require(ShoreWaves(terrain, kOffset, kDepth).empty(), "no waves at a cliff");

    terrain = Ground(2, 2);
    Flood(terrain.vertices[0]); Flood(terrain.vertices[1], 200.0f);
    terrain.vertices[1].waterBaseHeight = -kOffset - 64.0f;
    const auto uneven = ShoreWaves(terrain, kOffset, kDepth);
    Require(uneven.size() == 1 && uneven[0].position[2] == -64.0f, "with uneven water the last wet corner decides the height");
}

void LargerMapsAndBrokenInput() {
    // 4×3 个顶点，中间一列有水：左边一排格子水在东边，右边一排水在西边。
    auto terrain = Ground(4, 3);
    for (std::size_t y = 0; y < 3; ++y) Flood(terrain.vertices[y * 4 + 1]);
    const auto waves = ShoreWaves(terrain, kOffset, kDepth);
    Require(waves.size() == 4, "two rows of cells with a wave on each side");
    Require(waves[0] == ShoreWave{ShoreWaveShape::Straight, 0, {-448.0f, 320.0f, 0.0f}}
        && waves[1] == ShoreWave{ShoreWaveShape::Straight, 180, {-320.0f, 320.0f, 0.0f}}
        && waves[2] == ShoreWave{ShoreWaveShape::Straight, 0, {-448.0f, 448.0f, 0.0f}}, "row by row from the south-west corner");
    Require(ShoreWaves(terrain, std::numeric_limits<float>::quiet_NaN(), kDepth).empty(), "no waves without a water height");
    terrain.vertices.pop_back();
    Require(ShoreWaves(terrain, kOffset, kDepth).empty(), "a damaged grid is not read");
    Require(ShoreWaves({}, kOffset, kDepth).empty(), "an empty grid has no waves");
}
} // namespace

int main() {
    try {
        EveryCornerCombination();
        DepthCliffsAndHeights();
        LargerMapsAndBrokenInput();
        std::cout << "Shore wave tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
