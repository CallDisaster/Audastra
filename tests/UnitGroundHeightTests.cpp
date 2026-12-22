// 单位取地面高度的规则（1.27a Game.dll）：多点取样、每格平均的粗高度图、飞行高度图。期望值按规则手算。
#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/MapData/UnitGroundHeight.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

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

// 桥面：x 在 [low, high] 之内才有，高度固定。
struct Deck final : GroundSurface {
    double low = 0, high = 0; float z = 0;
    Deck(double from, double to, float height) : low(from), high(to), z(height) {}
    std::optional<float> Sample(double x, double) const override { return x >= low && x <= high ? std::optional(z) : std::nullopt; }
};

void TestSurfaces() {
    const auto flat = Grid(16, [](double, double) { return 0.0f; });
    const Deck deck(-100, 100, 200), sunk(-100, 100, -50);
    const auto at = [&](UnitGroundRule rule, double x, const GroundSurface& surface) { return UnitGroundHeight(rule, flat, nullptr, x, 0, 0, &surface); };
    Near(at({}, 0, deck), 200, "站在桥面上");
    Near(at({}, 150, deck), 0, "桥外还是地面");
    Near(at({}, 0, sunk), 0, "桥面低于地面时取地面");
    Near(at({6, 50}, 0, deck), 200, "点数超出范围时取中心，也看桥面");
    // 每个取样点各自取高者：两点一前一后，前面那点已经离开桥面。
    Near(at({2, 60}, 60, Deck(-100, 100, 150)), 75, "一半在桥上");
    Near(at({4, 60, true}, 130, deck), 200, "建筑取最高的一点");
    // 桥外的点低三倍半径以上：不算，仍按桥面。
    Near(at({2, 60}, 60, Deck(-100, 100, 400)), 400, "桥外悬空的点不算");
    // 飞行单位不看桥面，看飞行高度图；没有高度图时按地面。
    const auto map = FlyerHeightMap::Build(flat, std::nullopt, {6, 3});
    Near(UnitGroundHeight({1, 50, false, true}, flat, map.get(), 0, 0, 0, &deck), 0, "飞行单位不站在桥面上");
    Near(UnitGroundHeight({1, 50, false, true}, flat, nullptr, 0, 0, 0, &deck), 0, "没有高度图的飞行单位也不看桥面");
    Require(!UnitGroundHeight({}, flat, nullptr, 9000, 0, 0, &deck), "地图外没有地面");
}

// 逐格照规则写的参照：小格取最近顶点（障碍处至少是地面加高度），窗口取最高，再按大格取平均。
std::vector<double> ReferenceFlyerCells(const TerrainGridSnapshot& grid, std::optional<float> water, FlyerMapRules rules,
    const std::vector<FlyerObstacle>& obstacles) {
    const int columns = static_cast<int>(grid.header.width), rows = static_cast<int>(grid.header.height);
    const int cellsX = (columns - 1) * 4, cellsY = (rows - 1) * 4, radius = static_cast<int>(rules.maximizeRadius), block = 1 << rules.smoothLevels;
    const double west = grid.vertices.front().position[0], south = grid.vertices.front().position[1];
    std::vector<double> fine(static_cast<std::size_t>(cellsX) * cellsY), wide(fine.size());
    const auto at = [&](std::vector<double>& values, int x, int y) -> double& { return values[static_cast<std::size_t>(y) * cellsX + x]; };
    for (int y = 0; y < cellsY; ++y) for (int x = 0; x < cellsX; ++x) {
        const auto& vertex = grid.vertices[static_cast<std::size_t>((y + 2) / 4) * columns + (x + 2) / 4];
        double value = vertex.position[2];
        if (water && vertex.HasWater()) value = std::max<double>(value, vertex.waterBaseHeight + *water);
        for (const auto& item : obstacles)
            if (x >= std::trunc((item.minX - west) / 32) && x <= std::trunc((item.maxX - west) / 32)
                && y >= std::trunc((item.minY - south) / 32) && y <= std::trunc((item.maxY - south) / 32))
                value = std::max<double>(value, vertex.position[2] + item.height);
        at(fine, x, y) = value;
    }
    for (int y = 0; y < cellsY; ++y) for (int x = 0; x < cellsX; ++x) {
        double value = -std::numeric_limits<double>::infinity();
        for (int j = std::max(0, y - radius); j <= std::min(cellsY - 1, y + radius); ++j)
            for (int i = std::max(0, x - radius); i <= std::min(cellsX - 1, x + radius); ++i) value = std::max(value, at(fine, i, j));
        at(wide, x, y) = value;
    }
    std::vector<double> result;
    for (int y = 0; y + block <= cellsY; y += block) for (int x = 0; x + block <= cellsX; x += block) {
        double sum = 0;
        for (int j = 0; j < block; ++j) for (int i = 0; i < block; ++i) sum += at(wide, x + i, y + j);
        result.push_back(sum / (block * block));
    }
    return result;
}

void TestRaisedFlyerMap() {
    // 起伏地面，南半边有水；障碍有普通的、贴着西南角外侧的、重叠的、整个在地图外的。
    auto grid = Grid(12, [](double x, double y) { return static_cast<float>(40 * std::sin(x / 170) + 25 * std::cos(y / 230)); });
    for (auto& vertex : grid.vertices) if (vertex.position[1] < 0) { vertex.textureAndFlagsRaw |= 0x40; vertex.waterBaseHeight = 20; }
    const std::vector<FlyerObstacle> obstacles{{100, 60, 163, 123, 100}, {130, 90, 290, 122, 256}, {-790, -790, -760, -700, 90},
        {-300, -420, -236, -356, 100}, {2000, 2000, 2064, 2064, 500}};
    for (const auto rules : {FlyerMapRules{6, 3}, FlyerMapRules{0, 0}, FlyerMapRules{3, 1}}) {
        const auto plain = FlyerHeightMap::Build(grid, 15.0f, rules); Require(plain != nullptr, "起伏地面的飞行高度图");
        const auto check = [&](const FlyerHeightMap& map, const std::vector<FlyerObstacle>& expected, const std::string& what) {
            const auto cells = ReferenceFlyerCells(grid, 15.0f, rules, expected);
            const std::size_t block = std::size_t{1} << rules.smoothLevels, width = 48 / block;
            for (std::size_t i = 0; i < cells.size(); ++i) {
                const double size = 32.0 * static_cast<double>(block);
                const double x = -768 + size * (static_cast<double>(i % width) + 0.5), y = -768 + size * (static_cast<double>(i / width) + 0.5);
                // 最东一列、最北一行的格中心已经在边缘外侧半格里：游戏固定取倒数第二格。
                const auto column = std::min<std::size_t>(i % width, width - 2), row = std::min<std::size_t>(i / width, width - 2);
                Near(map.Sample(x, y), cells[row * width + column], what + "，第 " + std::to_string(i) + " 格");
            }
        };
        check(*plain, {}, "没有障碍");
        const auto raised = plain->Raised(obstacles);
        check(*raised, obstacles, "有障碍");
        check(*raised->Raised({}), {}, "去掉障碍");      // 重新给一份名单是取代，不是累加
        check(*raised->Raised({obstacles[0]}), {obstacles[0]}, "只剩一个障碍");
        check(*plain, {}, "原来的图不变");
    }
}

} // namespace

int main() {
    try {
        TestTileHeights();
        TestUnitPoints();
        TestFlyerMap();
        TestSurfaces();
        TestRaisedFlyerMap();
        std::cout << "UnitGroundHeight: passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
