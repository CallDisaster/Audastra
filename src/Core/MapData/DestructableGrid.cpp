#include "War3MapCore/MapData/DestructableGrid.h"

#include <cmath>
#include <numbers>

namespace War3Map::MapData {
namespace {

// 边长按 64 数是奇数时占地以格中心对齐，否则以格线对齐。
bool Centered(std::uint32_t side) { return side / 2 % 2 != 0; }

template<class Snap> std::array<float, 2> Apply(std::array<float, 2> point, double angle, PathTextureSize size, Snap snap) {
    if (size[0] == 0 || size[1] == 0 || !std::isfinite(point[0]) || !std::isfinite(point[1])) return point;
    const auto sides = OrientedPathTexture(size, angle);
    return {static_cast<float>(snap(point[0], Centered(sides[0]))), static_cast<float>(snap(point[1], Centered(sides[1])))};
}

} // namespace

PathTextureSize OrientedPathTexture(PathTextureSize size, double angle) {
    constexpr double turn = 2 * std::numbers::pi, tolerance = 0.001;
    angle = std::fmod(angle, turn);
    if (angle < 0) angle += turn;
    const bool swapped = angle < tolerance || turn - angle < tolerance || std::abs(angle - std::numbers::pi) < tolerance;
    return swapped ? PathTextureSize{size[1], size[0]} : size;
}

std::array<float, 2> GameDestructablePoint(std::array<float, 2> point, double angle, PathTextureSize size) {
    return Apply(point, angle, size, [](double value, bool centered) {
        const double cell = std::floor(std::abs(value) / 32), odd = std::fmod(cell, 2);
        return std::copysign((centered ? cell + 1 - odd : cell - odd) * 32, value);
    });
}

std::array<float, 2> NearestDestructablePoint(std::array<float, 2> point, double angle, PathTextureSize size) {
    return Apply(point, angle, size, [](double value, bool centered) {
        return centered ? std::floor(value / 64) * 64 + 32 : std::floor(value / 64 + 0.5) * 64;
    });
}

} // namespace War3Map::MapData
