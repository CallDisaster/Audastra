// 单位取地面高度的规则（1.27a Game.dll）：多点取样、每格平均的粗高度图、飞行高度图。期望值按规则手算。
#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/MapData/UnitGroundHeight.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>

using namespace War3Map::MapData;

namespace {

void Require(bool value, const std::string& reason) {
    if (!value) throw std::runtime_error(reason);
}
void Near(std::optional<float> actual, double expected, const std::string& what) {
    if (!actual || std::abs(*actual - expected) > 0.01)
        throw std::runtime_error(what + "：得到 " + (actual ? std::to_string(*actual) : "空") + "，应为 " + std::to_string(expected));
}

constexpr float kPi = std::numbers::pi_v<float>;

// tiles×tiles 格，中心在原点；每个顶点的高度由函数给出。
TerrainGridSnapshot Grid(std::uint32_t tiles, const std::function<float(double, double)>& height) {
    TerrainGridSnapshot grid;
    grid.header.width = grid.header.height = tiles + 1;
    const float edge = static_cast<float>(tiles) * -64.0f;
    grid.header.offset = {edge, edge};
    for (std::uint32_t row = 0; row <= tiles; ++row)
        for (std::uint32_t column = 0; column <= tiles; ++column) {
            TerrainVertex vertex;
            const float x = edge + static_cast<float>(column) * 128, y = edge + static_cast<float>(row) * 128;
            vertex.position = {x, y, height(x, y)};
            grid.vertices.push_back(vertex);
        }
    return grid;
}

void TestTileHeights() {
    // 均匀斜坡：格中心的平均就是真实高度，插值后处处相同。
    const auto slope = Grid(8, [](double x, double y) { return static_cast<float>(x * 0.5 + y * 0.25); });
    for (const auto [x, y] : {std::pair{0.0, 0.0}, std::pair{37.0, -91.0}, std::pair{200.0, 300.0}, std::pair{-500.0, -500.0}})
        Near(SampleTileGroundHeight(slope, x, y), x * 0.5 + y * 0.25, "斜坡");
    // 右上边外侧半格固定取倒数第二格，不外推；左下边外侧半格外推。
    Near(SampleTileGroundHeight(slope, 512, 0), 320 * 0.5, "东边");
    Near(SampleTileGroundHeight(slope, -512, 0), -512 * 0.5, "西边");
    // 单独一个尖顶点：真实地面在顶点处是 400，粗高度图只有 100。
    const auto spike = Grid(8, [](double x, double y) { return x == 0 && y == 0 ? 400.0f : 0.0f; });
    Near(SampleGroundHeight(spike, 0, 0), 400, "尖顶的真实地面");
    Near(SampleTileGroundHeight(spike, 0, 0), 100, "尖顶的粗高度");
}

void TestUnitPoints() {
    const auto slope = Grid(8, [](double x, double) { return static_cast<float>(x * 0.5); });
    const auto at = [&](UnitGroundRule rule, double x, double facing) { return UnitGroundHeight(rule, slope, nullptr, x, 0, facing); };
    Near(at({}, 100, 0), 50, "只取中心");
    Near(at({4, 50}, 100, 0.3), 50, "对称的四点平均还是中心");
    Near(at({2, 50}, 100, 0), 50, "前后两点平均");
    // 三点：身后 1 个、前面 2 个，重心偏前 (2cos45°-1)/3 倍半径。
    Near(at({3, 90}, 100, 0), 50 + 90 * (std::sqrt(2.0) - 1) / 3 * 0.5, "三点偏前");
    Near(at({3, 90}, 100, kPi), 50 - 90 * (std::sqrt(2.0) - 1) / 3 * 0.5, "掉头以后偏后");
    // 建筑取最高的一点，用真实地面；没有 2、3 点时按 4 点。
    Near(at({4, 64, true}, 100, 0), (100 + 64) * 0.5, "建筑取最高点");
    Near(at({2, 64, true}, 100, kPi / 2), 50, "建筑两点横在坡上");
    Near(at({7, 64, true}, 100, 0), (100 + 64) * 0.5, "建筑其它点数按四点");
    Near(at({1, 64, true}, 100, 0), 50, "建筑只有一点时取中心");
    // 其它单位没有 2、3、4 点时取中心的粗高度。
    const auto spike = Grid(8, [](double x, double y) { return x == 0 && y == 0 ? 400.0f : 0.0f; });
    Near(UnitGroundHeight({6, 50}, spike, nullptr, 0, 0, 0), 100, "点数超出范围");
    Near(UnitGroundHeight({1, 50}, spike, nullptr, 0, 0, 0), 400, "一点取真实地面");
    // 崖边：低三倍半径以上的点不算；半径是 0 时按 50。
    const auto cliff = Grid(8, [](double x, double) { return x >= 0 ? 0.0f : -1000.0f; });
    const auto high = *SampleTileGroundHeight(cliff, 100, 0), low = *SampleTileGroundHeight(cliff, -100, 0);
    Require(high - low > 300, "样例要有落差");
    Near(UnitGroundHeight({2, 100}, cliff, nullptr, 0, 0, 0), high, "悬空的点不算");
    Near(UnitGroundHeight({2, 0}, cliff, nullptr, 0, 0, 0), *SampleTileGroundHeight(cliff, 50, 0), "半径 0 按 50");
    Require(!UnitGroundHeight({4, 50}, slope, nullptr, 9000, 0, 0), "地图外没有地面");
}

void TestFlyerMap() {
    const FlyerMapRules rules{6, 3};
    const auto flat = Grid(16, [](double, double) { return 64.0f; });
    const auto level = FlyerHeightMap::Build(flat, std::nullopt, rules);
    Require(level != nullptr, "平地的飞行高度图");
    Near(level->Sample(300, -700), 64, "平地");
    Near(UnitGroundHeight({1, 50, false, true}, flat, level.get(), 10, 10, 0), 64, "飞行单位在平地");
    // 高台在 x>=0：小格取最近顶点（x>=-64 起算高台），半径 6 格 = 192 再往西扩，到 -256 为止都是高台高度。
    const auto plateau = Grid(16, [](double x, double) { return x >= 0 ? 512.0f : 0.0f; });
    const auto map = FlyerHeightMap::Build(plateau, std::nullopt, rules);
    Near(map->Sample(-128, 0), 512, "崖前 128 已经升到崖顶");
    Near(map->Sample(-256, 0), 256, "大格交界处正在爬升");
    Near(map->Sample(-384, 0), 0, "离得远还在低处");
    Near(UnitGroundHeight({2, 100, false, true}, plateau, map.get(), -128, 0, 0), 512, "飞行单位用飞行高度图");
    Near(UnitGroundHeight({1, 100, false, true}, plateau, nullptr, -200, 0, 0), 0, "没有飞行高度图时按地面");
    // 有水处取水面。
    auto sea = Grid(16, [](double, double) { return -200.0f; });
    for (auto& vertex : sea.vertices) { vertex.textureAndFlagsRaw |= 0x40; vertex.waterBaseHeight = 30; }
    Near(FlyerHeightMap::Build(sea, 10.0f, rules)->Sample(0, 0), 40, "水面");
    Near(FlyerHeightMap::Build(sea, std::nullopt, rules)->Sample(0, 0), -200, "不知道水面高度时按水底");
    // 不取最高值、不平滑时就是最近顶点的高度再插值。
    Near(FlyerHeightMap::Build(plateau, std::nullopt, {0, 0})->Sample(-100, 0), 0, "不放大时崖前仍是低处");
    Require(!FlyerHeightMap::Build(TerrainGridSnapshot{}, std::nullopt, rules) && !FlyerHeightMap::Build(flat, std::nullopt, {6, 9}),
        "地形不完整或规则超出范围");
}

} // namespace

int main() {
    try {
        TestTileHeights();
        TestUnitPoints();
        TestFlyerMap();
        std::cout << "UnitGroundHeight: passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
