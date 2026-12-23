#include "War3MapCore/MapData/ShoreWaves.h"

#include <cmath>
#include <optional>

namespace War3Map::MapData {
namespace {
struct Piece { ShoreWaveShape shape; std::uint16_t degrees; };

// 四个角依次是西南、东南、西北、东北，对应的位是 2、1、8、4（位的次序与游戏一致）。
constexpr std::array<std::uint8_t, 4> kCornerBits{2, 1, 8, 4};

constexpr std::optional<Piece> PieceFor(unsigned corners) {
    using enum ShoreWaveShape;
    switch (corners) {
    case 1: return Piece{InsideCorner, 180};
    case 2: return Piece{InsideCorner, 90};
    case 3: return Piece{Straight, 270};
    case 4: return Piece{InsideCorner, 270};
    case 5: return Piece{Straight, 0};
    case 7: return Piece{OutsideCorner, 0};
    case 8: return Piece{InsideCorner, 0};
    case 10: return Piece{Straight, 180};
    case 11: return Piece{OutsideCorner, 270};
    case 12: return Piece{Straight, 90};
    case 13: return Piece{OutsideCorner, 90};
    case 14: return Piece{OutsideCorner, 180};
    default: return std::nullopt; // 没有水、全是水，或只有对角两个角有水
    }
}
} // namespace

std::vector<ShoreWave> ShoreWaves(const TerrainGridSnapshot& terrain, float surfaceOffset, float minimumDepth) {
    std::vector<ShoreWave> waves;
    const std::size_t width = terrain.header.width, height = terrain.header.height;
    if (width < 2 || height < 2 || terrain.vertices.size() != width * height
        || !std::isfinite(surfaceOffset) || !std::isfinite(minimumDepth)) return waves;
    for (std::size_t y = 0; y + 1 < height; ++y) {
        for (std::size_t x = 0; x + 1 < width; ++x) {
            const std::size_t first = y * width + x;
            const std::array<const TerrainVertex*, 4> corners{&terrain.vertices[first], &terrain.vertices[first + 1],
                &terrain.vertices[first + width], &terrain.vertices[first + width + 1]};
            unsigned wet = 0;
            float surface = 0;
            for (std::size_t i = 0; i < corners.size(); ++i) {
                const float level = corners[i]->waterBaseHeight + surfaceOffset;
                if (!corners[i]->HasWater() || !(level - corners[i]->position[2] > minimumDepth)) continue;
                wet |= kCornerBits[i];
                surface = level; // 几个角的水面不一样高时，游戏用最后一个有水的角
            }
            const auto piece = PieceFor(wet);
            if (!piece) continue;
            const auto level = corners[0]->CliffLevel();
            if (corners[1]->CliffLevel() != level || corners[2]->CliffLevel() != level || corners[3]->CliffLevel() != level) continue;
            constexpr float half = TerrainGridSnapshot::tileSize / 2;
            waves.push_back({piece->shape, piece->degrees,
                {corners[0]->position[0] + half, corners[0]->position[1] + half, surface}});
        }
    }
    return waves;
}

} // namespace War3Map::MapData
