#include "War3MapCore/MapData/UnitGroundHeight.h"
#include "War3MapCore/MapData/TerrainEditing.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <span>
#include <utility>

namespace War3Map::MapData {
namespace {

bool Usable(const TerrainGridSnapshot& terrain) {
    return terrain.header.width >= 2 && terrain.header.height >= 2
        && terrain.vertices.size() == static_cast<std::size_t>(terrain.header.width) * terrain.header.height;
}

// 格中心之间双线性插值，边缘照游戏 6F7260D0：左下边外侧半格按头两格外推，右上边外侧半格固定取倒数第二格。
struct Blend { std::size_t low = 0; double part = 0; };
Blend BlendAt(double position, std::uint32_t count) {
    if (count < 2 || !(position > -1)) return {0, 0};
    const double low = std::trunc(position);
    if (low > count - 2.0) return {count - 2, 0};
    return {static_cast<std::size_t>(low), position - low};
}

template <class Value> float Bilinear(double column, double row, std::uint32_t width, std::uint32_t height, const Value& value) {
    const auto x = BlendAt(column, width), y = BlendAt(row, height);
    const std::size_t right = std::min<std::size_t>(x.low + 1, width - 1), top = std::min<std::size_t>(y.low + 1, height - 1);
    const double lower = value(x.low, y.low) * (1 - x.part) + value(right, y.low) * x.part;
    const double upper = value(x.low, top) * (1 - x.part) + value(right, top) * x.part;
    return static_cast<float>(lower * (1 - y.part) + upper * y.part);
}

struct Point { double x = 0, y = 0; };

} // namespace

std::optional<float> SampleTileGroundHeight(const TerrainGridSnapshot& terrain, double x, double y) {
    if (!Usable(terrain) || !std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
    const auto stride = terrain.header.width;
    const auto& origin = terrain.vertices.front().position;
    const auto tile = [&](std::size_t column, std::size_t row) {
        const auto at = row * stride + column;
        return (static_cast<double>(terrain.vertices[at].position[2]) + terrain.vertices[at + 1].position[2]
                   + terrain.vertices[at + stride].position[2] + terrain.vertices[at + stride + 1].position[2]) / 4;
    };
    if (stride < 3 || terrain.header.height < 3) return SampleGroundHeight(terrain, x, y); // 不足两格没有可插值的
    const float result = Bilinear((x - origin[0]) / TerrainGridSnapshot::tileSize - 0.5, (y - origin[1]) / TerrainGridSnapshot::tileSize - 0.5,
        stride - 1, terrain.header.height - 1, tile);
    return std::isfinite(result) ? std::optional(result) : std::nullopt;
}

std::shared_ptr<const FlyerHeightMap> FlyerHeightMap::Build(const TerrainGridSnapshot& terrain,
    std::optional<float> waterSurfaceOffset, const FlyerMapRules& rules) {
    if (!Usable(terrain) || rules.maximizeRadius > 256 || rules.smoothLevels > 8) return nullptr;
    const std::uint32_t columns = terrain.header.width, rows = terrain.header.height;
    const std::uint32_t cellsX = (columns - 1) * 4, cellsY = (rows - 1) * 4, block = 1u << rules.smoothLevels;
    if (cellsX / block < 2 || cellsY / block < 2) return nullptr;
    std::vector<float> base(terrain.vertices.size());
    for (std::size_t i = 0; i < base.size(); ++i) {
        const auto& vertex = terrain.vertices[i];
        base[i] = vertex.position[2];
        if (waterSurfaceOffset && vertex.HasWater()) base[i] = std::max(base[i], vertex.waterBaseHeight + *waterSurfaceOffset);
        if (!std::isfinite(base[i])) return nullptr;
    }
    // 小格取离它最近的顶点；半径内的最高值就是一段连续顶点里的最高值，先横后纵。
    const auto vertexOf = [](std::uint32_t cell) { return (cell + 2) / 4; };
    const auto window = [&](std::uint32_t cell, std::uint32_t cells) {
        const auto low = cell > rules.maximizeRadius ? cell - rules.maximizeRadius : 0;
        const auto high = std::min(cell + rules.maximizeRadius, cells - 1);
        return std::pair{vertexOf(low), vertexOf(high)};
    };
    std::vector<float> wide(static_cast<std::size_t>(cellsX) * rows);
    for (std::uint32_t row = 0; row < rows; ++row)
        for (std::uint32_t cell = 0; cell < cellsX; ++cell) {
            const auto [low, high] = window(cell, cellsX);
            const auto* line = base.data() + static_cast<std::size_t>(row) * columns;
            wide[static_cast<std::size_t>(row) * cellsX + cell] = *std::max_element(line + low, line + high + 1);
        }
    auto map = std::make_shared<FlyerHeightMap>();
    map->width_ = cellsX / block; map->height_ = cellsY / block;
    map->west_ = terrain.vertices.front().position[0]; map->south_ = terrain.vertices.front().position[1];
    map->cell_ = 32.0 * block;
    std::vector<double> sums(static_cast<std::size_t>(map->width_) * map->height_);
    std::vector<float> line(cellsX);
    for (std::uint32_t cell = 0; cell < map->height_ * block; ++cell) {
        const auto [low, high] = window(cell, cellsY);
        const auto* first = wide.data() + static_cast<std::size_t>(low) * cellsX;
        std::copy(first, first + cellsX, line.begin());
        for (auto row = low + 1; row <= high; ++row) {
            const auto* other = wide.data() + static_cast<std::size_t>(row) * cellsX;
            for (std::uint32_t x = 0; x < cellsX; ++x) line[x] = std::max(line[x], other[x]);
        }
        auto* sum = sums.data() + static_cast<std::size_t>(cell / block) * map->width_;
        for (std::uint32_t x = 0; x < map->width_ * block; ++x) sum[x / block] += line[x];
    }
    const double samples = static_cast<double>(block) * block;
    map->values_.resize(sums.size());
    std::transform(sums.begin(), sums.end(), map->values_.begin(), [samples](double sum) { return static_cast<float>(sum / samples); });
    return map;
}

float FlyerHeightMap::Sample(double x, double y) const {
    return Bilinear((x - west_) / cell_ - 0.5, (y - south_) / cell_ - 0.5, width_, height_,
        [this](std::size_t column, std::size_t row) { return static_cast<double>(values_[row * width_ + column]); });
}

std::optional<float> UnitGroundHeight(const UnitGroundRule& rule, const TerrainGridSnapshot& terrain,
    const FlyerHeightMap* flyers, double x, double y, double facing) {
    const auto center = SampleGroundHeight(terrain, x, y);
    if (!center) return std::nullopt;
    if (rule.flying && flyers) return flyers->Sample(x, y);
    if (rule.points <= 1) return center;
    constexpr double pi = std::numbers::pi;
    static constexpr std::array<double, 4> kFour{0, pi, -pi / 2, pi / 2};
    static constexpr std::array<double, 3> kThree{pi, -pi / 4, pi / 4};
    // 建筑没有 2、3 点时一律按 4 点；其它单位没有 2、3、4 点时只取中心（但取的是粗高度图）。
    std::span<const double> angles;
    if (rule.points == 2) angles = std::span<const double>(kFour).first(2);
    else if (rule.points == 3) angles = kThree;
    else if (rule.points == 4 || rule.structure) angles = kFour;
    if (angles.empty()) return SampleTileGroundHeight(terrain, x, y);
    const double radius = !rule.structure && std::abs(rule.radius) < 1e-6f ? 50.0 : rule.radius;
    std::array<double, 4> heights{};
    double highest = -std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < angles.size(); ++i) {
        const Point at{x + std::cos(facing + angles[i]) * radius, y + std::sin(facing + angles[i]) * radius};
        const auto height = rule.structure ? SampleGroundHeight(terrain, at.x, at.y) : SampleTileGroundHeight(terrain, at.x, at.y);
        heights[i] = height.value_or(0.0f); // 地图外的地面高度是 0。
        highest = std::max(highest, heights[i]);
    }
    if (rule.structure) return static_cast<float>(highest);
    // 比最高点低三倍半径以上的点（脚悬在崖外）不算，其余取平均。
    double sum = 0; int used = 0;
    for (std::size_t i = 0; i < angles.size(); ++i)
        if (highest - heights[i] < radius * 3) { sum += heights[i]; ++used; }
    return used ? std::optional(static_cast<float>(sum / used)) : center;
}

} // namespace War3Map::MapData
