#pragma once

#include "War3MapCore/MapData/MapTerrain.h"

#include <array>
#include <cstdint>
#include <vector>

namespace War3Map::MapData {

// 岸边浪花的三种样子，次序就是 TerrainArt/Water.slk 里 shoreS、shoreOC、shoreIC 三组列的次序。
enum class ShoreWaveShape : std::uint8_t { Straight, OutsideCorner, InsideCorner };

struct ShoreWave {
    ShoreWaveShape shape = ShoreWaveShape::Straight;
    std::uint16_t degrees = 0;       // 绕竖直轴转的角度：0、90、180、270
    std::array<float, 3> position{}; // 格子正中，高度是水面

    bool operator==(const ShoreWave&) const = default;
};

// 1.27a 进图时逐格摆浪花的规则：看四个角各有没有水，一部分有、一部分没有的格子摆一个模型。
// 角算有水：带水标志，并且水面比地面高出 minimumDepth 以上（UI/MiscData.txt [Water] WavesDepth）。
// 四个角层高不全相同的格子（悬崖、坡道）不摆；只有对角两个角有水的也不摆。
// surfaceOffset 是当前地形集水面的高度偏移（Water.slk 的 height × 128）。
[[nodiscard]] std::vector<ShoreWave> ShoreWaves(const TerrainGridSnapshot& terrain, float surfaceOffset, float minimumDepth);

} // namespace War3Map::MapData
