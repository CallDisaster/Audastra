#pragma once
// 单位站在多高的地面上：游戏 1.27a 的规则（Game.dll 6F650050 选取法、6F64DA80 / 6F67D290 多点取样、
// 6F72AD30 / 6F722540 两张粗高度图）。只读地形快照，不写地图。
#include "War3MapCore/MapData/MapTerrain.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace War3Map::MapData {

// 物编 elevPts / elevRad 和移动类型决定的取法。
struct UnitGroundRule {
    std::uint8_t points = 1; // elevPts：不大于 1 只取中心；2 前后；3 身后、右前、左前；4 前后左右
    float radius = 50;       // elevRad
    bool structure = false;  // 建筑：多点时取最高的一点
    bool flying = false;     // 移动类型 fly：站在飞行高度图上，不看脚下
    friend bool operator==(const UnitGroundRule&, const UnitGroundRule&) = default;
};

// 每格一个值（四角地面的平均），在格中心之间双线性插值；地图外取最近的格。多点取样的单位和单位的倾斜用它，
// 所以在崖边比真实地面平缓。地形不完整时为空。
[[nodiscard]] std::optional<float> SampleTileGroundHeight(const TerrainGridSnapshot& terrain, double x, double y);

// UI/MiscData.txt [FlyerMap]。
struct FlyerMapRules {
    std::uint32_t maximizeRadius = 0; // 取最高值的半径，单位是 32×32 的小格
    std::uint32_t smoothLevels = 0;   // 减半取平均的次数
    friend bool operator==(const FlyerMapRules&, const FlyerMapRules&) = default;
};

// 高出地面、单位可以站上去的表面（可通行的可破坏物，例如桥）。实现只读，可跨线程查询。
class GroundSurface {
public:
    virtual ~GroundSurface() = default;
    [[nodiscard]] virtual std::optional<float> Sample(double x, double y) const = 0; // 最高的表面；没有时为空
};

// 会抬高飞行单位的可破坏物（物编 flyH，主要是树）：范围内每个小格至少是该处地面（不看水面）加 height。
struct FlyerObstacle {
    float minX = 0, minY = 0, maxX = 0, maxY = 0, height = 0;
    friend bool operator==(const FlyerObstacle&, const FlyerObstacle&) = default;
};

// 飞行单位脚下的高度：地面（有水处取水面）按半径取最高值，再逐级减半取平均，所以飞近悬崖时会提前升高。
class FlyerHeightMap {
public:
    // waterSurfaceOffset 是 Water.slk height × 128；为空时不看水面。地形不完整或规则超出范围时为空。
    [[nodiscard]] static std::shared_ptr<const FlyerHeightMap> Build(const TerrainGridSnapshot& terrain,
        std::optional<float> waterSurfaceOffset, const FlyerMapRules& rules);
    // 同一地形，再加上这些可破坏物（取代之前加上的）。第一次取样时才计算，之后只读；取样可跨线程。
    [[nodiscard]] std::shared_ptr<const FlyerHeightMap> Raised(std::vector<FlyerObstacle> obstacles) const;
    [[nodiscard]] float Sample(double x, double y) const;

private:
    struct Source { // 每个地形顶点的高度
        std::uint32_t columns = 0, rows = 0;
        double west = 0, south = 0;
        FlyerMapRules rules;
        std::vector<float> ground, surface; // 地面；地面与水面取高者
    };
    void Compute() const;
    std::shared_ptr<const Source> source_;
    std::vector<FlyerObstacle> obstacles_;
    std::uint32_t width_ = 0, height_ = 0;
    double cell_ = 0;
    mutable std::once_flag computed_;
    mutable std::vector<float> values_;
};

// 单位在 (x, y)、面朝 facing（弧度）时脚下的高度，不含飞行高度和水面。中心在地图外时为空。
// 除了飞行单位，每个取样点都取地面与 surfaces 的高者（Game.dll 6F76FAB0）。
[[nodiscard]] std::optional<float> UnitGroundHeight(const UnitGroundRule& rule, const TerrainGridSnapshot& terrain,
    const FlyerHeightMap* flyers, double x, double y, double facing, const GroundSurface* surfaces = nullptr);

} // namespace War3Map::MapData
