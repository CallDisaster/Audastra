#pragma once
// 单位站在多高的地面上：游戏 1.27a 的规则（Game.dll 6F650050 选取法、6F64DA80 / 6F67D290 多点取样、
// 6F72AD30 / 6F722540 两张粗高度图）。只读地形快照，不写地图。
#include "War3MapCore/MapData/MapTerrain.h"

#include <cstdint>
#include <memory>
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

// 飞行单位脚下的高度：地面（有水处取水面）按半径取最高值，再逐级减半取平均，所以飞近悬崖时会提前升高。
// 游戏还会把树这类可破坏物的“飞越高度”叠上去，这里没有算。
class FlyerHeightMap {
public:
    // waterSurfaceOffset 是 Water.slk height × 128；为空时不看水面。地形不完整或规则超出范围时为空。
    [[nodiscard]] static std::shared_ptr<const FlyerHeightMap> Build(const TerrainGridSnapshot& terrain,
        std::optional<float> waterSurfaceOffset, const FlyerMapRules& rules);
    [[nodiscard]] float Sample(double x, double y) const;

private:
    std::uint32_t width_ = 0, height_ = 0;
    double west_ = 0, south_ = 0, cell_ = 0;
    std::vector<float> values_;
};

// 单位在 (x, y)、面朝 facing（弧度）时脚下的高度，不含飞行高度和水面。中心在地图外时为空。
[[nodiscard]] std::optional<float> UnitGroundHeight(const UnitGroundRule& rule, const TerrainGridSnapshot& terrain,
    const FlyerHeightMap* flyers, double x, double y, double facing);

} // namespace War3Map::MapData
