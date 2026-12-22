// 可破坏物落在哪个格子上。期望值是 1.27a 里 CreateDestructable 之后读回的坐标，不是按本规则算的。
#include "War3MapCore/MapData/DestructableGrid.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>

using namespace War3Map::MapData;

namespace {

void Require(bool value, const std::string& reason) {
    if (!value) throw std::runtime_error(reason);
}
double Radians(double degrees) { return degrees * std::numbers::pi / 180; }

struct Sample { PathTextureSize size; double degrees; std::array<float, 2> stored, game; };

void GamePositions() {
    // 贴图像素宽高、实际朝向（固定朝向的类型用物编的）、给出的坐标、游戏里的坐标。
    const Sample samples[]{
        {{4, 4}, 270, {352, 2432}, {320, 2432}}, {{2, 2}, 180, {-2112, 1389.875}, {-2144, 1376}},
        {{32, 18}, 0, {1774.125, -2524.875}, {1760, -2496}}, {{18, 32}, 0, {-1241.25, -2692.875}, {-1216, -2720}},
        {{32, 18}, 23, {-1028.5, -2257}, {-1024, -2272}}, {{10, 14}, 270, {477.625, -2515.875}, {480, -2528}},
        {{4, 4}, 0, {-1985.875, -1171.25}, {-1984, -1152}}, {{12, 12}, 0, {2139.875, 1775.875}, {2112, 1728}},
        {{4, 4}, 270, {1727.625, 1796.75}, {1664, 1792}}, {{4, 4}, 270, {-2593.875, -1189}, {-2560, -1152}},
        {{2, 2}, 180, {1560.125, -1909.125}, {1568, -1888}}, {{32, 18}, 0, {1536, -1920}, {1568, -1920}},
        {{18, 32}, 0, {2688, 1589.625}, {2688, 1568}}, {{32, 18}, 180, {2233.875, -1461}, {2208, -1408}},
        {{10, 14}, 270, {-2201.875, 1487}, {-2208, 1504}}, {{4, 4}, 0, {-2485.75, 1623.25}, {-2432, 1600}},
        {{12, 12}, 0, {2070.875, -1312.875}, {2048, -1280}}, {{2, 2}, 180, {712.375, -38}, {736, -32}},
        {{32, 18}, 0, {-965, -1527.375}, {-992, -1472}}, {{18, 32}, 0, {-1000.375, -2329.5}, {-960, -2336}},
        {{10, 14}, 270, {-2032.875, 1193.75}, {-2016, 1184}}, {{4, 4}, 0, {-1648.75, -198}, {-1600, -192}},
        {{12, 12}, 0, {1005.5, 454.5}, {960, 448}}, {{4, 4}, 23, {2474, -2364.25}, {2432, -2304}},
        {{2, 2}, 23, {2695.75, -131.375}, {2720, -160}}, {{32, 18}, 286, {-2467.625, -2503}, {-2432, -2528}},
        {{4, 4}, 23, {-88.125, -1623.375}, {-64, -1600}}, {{2, 2}, 90, {-1212.5, -645.375}, {-1184, -672}},
        {{32, 18}, 270, {-724, -1878.375}, {-704, -1888}}, {{4, 4}, 90, {2496, -1099.875}, {2496, -1088}},
        {{32, 18}, 23, {2656.5, 1222.875}, {2624, 1248}},
    };
    for (const auto& sample : samples) {
        const auto actual = GameDestructablePoint(sample.stored, Radians(sample.degrees), sample.size);
        Require(actual == sample.game, std::to_string(sample.stored[0]) + ", " + std::to_string(sample.stored[1]) + "：得到 "
            + std::to_string(actual[0]) + ", " + std::to_string(actual[1]));
        // 已经在格子上的不再动：读回保存过的地图不会越挪越远。
        Require(GameDestructablePoint(sample.game, Radians(sample.degrees), sample.size) == sample.game, "game position is stable");
    }
}

void NearestPositions() {
    for (const PathTextureSize size : {PathTextureSize{4, 4}, {2, 2}, {32, 18}, {18, 32}, {12, 24}, {10, 14}})
        for (const double degrees : {0.0, 90.0, 180.0, 270.0, 40.0})
            for (float x = -200; x <= 200; x += 7.25f) {
                const std::array<float, 2> point{x, 1.5f * x + 11};
                const auto nearest = NearestDestructablePoint(point, Radians(degrees), size);
                Require(std::abs(nearest[0] - point[0]) <= 32 && std::abs(nearest[1] - point[1]) <= 32, "nearest is within half a cell");
                Require(GameDestructablePoint(nearest, Radians(degrees), size) == nearest, "the game keeps the nearest position");
            }
}

void Orientation() {
    const PathTextureSize size{32, 18}, swapped{18, 32};
    for (const double degrees : {0.0, 180.0, 360.0, -180.0}) Require(OrientedPathTexture(size, Radians(degrees)) == swapped, "0 and 180 swap");
    for (const double degrees : {90.0, 270.0, -90.0, 40.0, 286.0}) Require(OrientedPathTexture(size, Radians(degrees)) == size, "other facings keep");
    // 没有可用的贴图、坐标不是有限数时原样返回。
    const std::array<float, 2> point{13, -57}, broken{std::numeric_limits<float>::infinity(), 5};
    Require(GameDestructablePoint(point, 0, {}) == point && NearestDestructablePoint(point, 0, {}) == point, "no texture leaves the position");
    Require(GameDestructablePoint(broken, 0, size) == broken, "not finite leaves the position");
}

} // namespace

int main() {
    try {
        GamePositions(); NearestPositions(); Orientation();
        std::cout << "DestructableGrid tests passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
