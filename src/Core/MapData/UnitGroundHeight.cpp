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

// 飞行高度图的一个小格边长；四格合一个地形格。
constexpr double kFlyerCell = 32;

// 世界坐标落在哪个小格：游戏直接截断取整，西边和南边外侧一格内也算第 0 格。
std::optional<std::pair<std::uint32_t, std::uint32_t>> CellRange(double low, double high, double origin, std::uint32_t cells) {
    const double first = std::trunc((low - origin) / kFlyerCell), last = std::trunc((high - origin) / kFlyerCell);
    if (!(first <= last) || last < 0 || first >= cells) return std::nullopt; // 非有限值不满足第一个比较
    return std::pair{static_cast<std::uint32_t>(std::max(first, 0.0)), static_cast<std::uint32_t>(std::min(last, cells - 1.0))};
}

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
    const std::uint32_t block = 1u << rules.smoothLevels;
    if ((columns - 1) * 4 / block < 2 || (rows - 1) * 4 / block < 2) return nullptr;
    auto source = std::make_shared<Source>();
    source->columns = columns; source->rows = rows; source->rules = rules;
    source->west = terrain.vertices.front().position[0]; source->south = terrain.vertices.front().position[1];
    source->ground.resize(terrain.vertices.size()); source->surface.resize(terrain.vertices.size());
    for (std::size_t i = 0; i < source->ground.size(); ++i) {
        const auto& vertex = terrain.vertices[i];
        auto& surface = source->surface[i];
        surface = source->ground[i] = vertex.position[2];
        if (waterSurfaceOffset && vertex.HasWater()) surface = std::max(surface, vertex.waterBaseHeight + *waterSurfaceOffset);
        if (!std::isfinite(surface)) return nullptr;
    }
    auto map = std::make_shared<FlyerHeightMap>();
    map->width_ = (columns - 1) * 4 / block; map->height_ = (rows - 1) * 4 / block;
    map->cell_ = kFlyerCell * block;
    map->source_ = std::move(source);
    std::call_once(map->computed_, [&] { map->Compute(); });
    return map;
}

std::shared_ptr<const FlyerHeightMap> FlyerHeightMap::Raised(std::vector<FlyerObstacle> obstacles) const {
    auto map = std::make_shared<FlyerHeightMap>();
    map->source_ = source_; map->width_ = width_; map->height_ = height_; map->cell_ = cell_;
    map->obstacles_ = std::move(obstacles);
    return map;
}

void FlyerHeightMap::Compute() const {
    if (!source_) return;
    const auto& rules = source_->rules;
    const auto& base = source_->surface;
    const std::uint32_t columns = source_->columns, rows = source_->rows;
    const std::uint32_t cellsX = (columns - 1) * 4, cellsY = (rows - 1) * 4, block = 1u << rules.smoothLevels;
    // 小格取离它最近的顶点；半径内的最高值就是一段连续顶点里的最高值，先横后纵。
    const auto vertexOf = [](std::uint32_t cell) { return (cell + 2) / 4; };
    const auto cellWindow = [&](std::uint32_t cell, std::uint32_t cells) {
        return std::pair{cell > rules.maximizeRadius ? cell - rules.maximizeRadius : 0, std::min(cell + rules.maximizeRadius, cells - 1)};
    };
    const auto window = [&](std::uint32_t cell, std::uint32_t cells) {
        const auto [low, high] = cellWindow(cell, cells);
        return std::pair{vertexOf(low), vertexOf(high)};
    };
    // 可破坏物按小格写入，只有它们碰到的行才分配；横向的最高值先在这里取好，纵向和地形一起取。
    constexpr float none = -std::numeric_limits<float>::infinity();
    std::vector<std::vector<float>> raised(obstacles_.empty() ? 0 : cellsY);
    for (const auto& obstacle : obstacles_) {
        const auto across = CellRange(obstacle.minX, obstacle.maxX, source_->west, cellsX);
        const auto along = CellRange(obstacle.minY, obstacle.maxY, source_->south, cellsY);
        if (!across || !along || !std::isfinite(obstacle.height)) continue;
        for (auto row = along->first; row <= along->second; ++row) {
            auto& cells = raised[row];
            if (cells.empty()) cells.assign(cellsX, none);
            const auto* ground = source_->ground.data() + static_cast<std::size_t>(vertexOf(row)) * columns;
            for (auto cell = across->first; cell <= across->second; ++cell)
                cells[cell] = std::max(cells[cell], ground[vertexOf(cell)] + obstacle.height);
        }
    }
    if (rules.maximizeRadius) {
        std::vector<float> spread;
        for (auto& cells : raised) {
            if (cells.empty()) continue;
            spread = cells;
            for (std::uint32_t shift = 1; shift <= rules.maximizeRadius && shift < cellsX; ++shift)
                for (std::uint32_t cell = 0; cell + shift < cellsX; ++cell) {
                    spread[cell] = std::max(spread[cell], cells[cell + shift]);
                    spread[cell + shift] = std::max(spread[cell + shift], cells[cell]);
                }
            cells.swap(spread);
        }
    }
    std::vector<float> wide(static_cast<std::size_t>(cellsX) * rows);
    for (std::uint32_t row = 0; row < rows; ++row)
        for (std::uint32_t cell = 0; cell < cellsX; ++cell) {
            const auto [low, high] = window(cell, cellsX);
            const auto* line = base.data() + static_cast<std::size_t>(row) * columns;
            wide[static_cast<std::size_t>(row) * cellsX + cell] = *std::max_element(line + low, line + high + 1);
        }
    std::vector<double> sums(static_cast<std::size_t>(width_) * height_);
    std::vector<float> line(cellsX);
    for (std::uint32_t cell = 0; cell < height_ * block; ++cell) {
        const auto [low, high] = window(cell, cellsY);
        const auto* first = wide.data() + static_cast<std::size_t>(low) * cellsX;
        std::copy(first, first + cellsX, line.begin());
        for (auto row = low + 1; row <= high; ++row) {
            const auto* other = wide.data() + static_cast<std::size_t>(row) * cellsX;
            for (std::uint32_t x = 0; x < cellsX; ++x) line[x] = std::max(line[x], other[x]);
        }
        if (!raised.empty()) {
            const auto [nearest, farthest] = cellWindow(cell, cellsY);
            for (auto row = nearest; row <= farthest; ++row)
                if (const auto& cells = raised[row]; !cells.empty())
                    for (std::uint32_t x = 0; x < cellsX; ++x) line[x] = std::max(line[x], cells[x]);
        }
        auto* sum = sums.data() + static_cast<std::size_t>(cell / block) * width_;
        for (std::uint32_t x = 0; x < width_ * block; ++x) sum[x / block] += line[x];
    }
    const double samples = static_cast<double>(block) * block;
    values_.resize(sums.size());
    std::transform(sums.begin(), sums.end(), values_.begin(), [samples](double sum) { return static_cast<float>(sum / samples); });
}

float FlyerHeightMap::Sample(double x, double y) const {
    std::call_once(computed_, [this] { Compute(); });
    if (values_.empty()) return 0;
    return Bilinear((x - source_->west) / cell_ - 0.5, (y - source_->south) / cell_ - 0.5, width_, height_,
        [this](std::size_t column, std::size_t row) { return static_cast<double>(values_[row * width_ + column]); });
}

std::optional<float> UnitGroundHeight(const UnitGroundRule& rule, const TerrainGridSnapshot& terrain,
    const FlyerHeightMap* flyers, double x, double y, double facing, const GroundSurface* surfaces) {
    const auto center = SampleGroundHeight(terrain, x, y);
    if (!center) return std::nullopt;
    if (rule.flying && flyers) return flyers->Sample(x, y);
    if (rule.flying) surfaces = nullptr;
    const auto raise = [&](std::optional<float> height, double px, double py) {
        if (const auto surface = height && surfaces ? surfaces->Sample(px, py) : std::nullopt; surface && *surface > *height) return surface;
        return height;
    };
    if (rule.points <= 1) return raise(center, x, y);
    constexpr double pi = std::numbers::pi;
    static constexpr std::array<double, 4> kFour{0, pi, -pi / 2, pi / 2};
    static constexpr std::array<double, 3> kThree{pi, -pi / 4, pi / 4};
    // 建筑没有 2、3 点时一律按 4 点；其它单位没有 2、3、4 点时只取中心（但取的是粗高度图）。
    std::span<const double> angles;
    if (rule.points == 2) angles = std::span<const double>(kFour).first(2);
    else if (rule.points == 3) angles = kThree;
    else if (rule.points == 4 || rule.structure) angles = kFour;
    if (angles.empty()) return raise(SampleTileGroundHeight(terrain, x, y), x, y);
    const double radius = !rule.structure && std::abs(rule.radius) < 1e-6f ? 50.0 : rule.radius;
    std::array<double, 4> heights{};
    double highest = -std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < angles.size(); ++i) {
        const Point at{x + std::cos(facing + angles[i]) * radius, y + std::sin(facing + angles[i]) * radius};
        const auto height = rule.structure ? SampleGroundHeight(terrain, at.x, at.y) : SampleTileGroundHeight(terrain, at.x, at.y);
        heights[i] = *raise(height.value_or(0.0f), at.x, at.y); // 地图外的地面高度是 0。
        highest = std::max(highest, heights[i]);
    }
    if (rule.structure) return static_cast<float>(highest);
    // 比最高点低三倍半径以上的点（脚悬在崖外）不算，其余取平均。
    double sum = 0; int used = 0;
    for (std::size_t i = 0; i < angles.size(); ++i)
        if (highest - heights[i] < radius * 3) { sum += heights[i]; ++used; }
    return used ? std::optional(static_cast<float>(sum / used)) : raise(center, x, y);
}

} // namespace War3Map::MapData
