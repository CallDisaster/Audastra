#include "War3MapCore/Render/WalkableSurfaces.h"

#include <algorithm>
#include <cmath>

namespace War3Map::Render {
namespace {
constexpr double kTop = 2560, kBottom = -2560;

// 行主序 3×4 仿射变换的逆；不可逆时为空。
std::optional<std::array<double, 12>> Inverse(const std::array<float, 12>& m) {
    const auto at = [&m](int row, int column) { return static_cast<double>(m[static_cast<std::size_t>(row) * 4 + column]); };
    std::array<double, 12> result{};
    double determinant = 0;
    for (int column = 0; column < 3; ++column)
        determinant += at(0, column) * (at(1, (column + 1) % 3) * at(2, (column + 2) % 3) - at(1, (column + 2) % 3) * at(2, (column + 1) % 3));
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12) return std::nullopt;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column)
            result[static_cast<std::size_t>(row) * 4 + column] = (at((column + 1) % 3, (row + 1) % 3) * at((column + 2) % 3, (row + 2) % 3)
                - at((column + 1) % 3, (row + 2) % 3) * at((column + 2) % 3, (row + 1) % 3)) / determinant;
        for (int column = 0; column < 3; ++column)
            result[static_cast<std::size_t>(row) * 4 + 3] -= result[static_cast<std::size_t>(row) * 4 + column] * at(column, 3);
    }
    return std::all_of(result.begin(), result.end(), [](double value) { return std::isfinite(value); }) ? std::optional(result) : std::nullopt;
}
} // namespace

std::shared_ptr<const WalkableSurfaces> WalkableSurfaces::Build(const std::vector<WalkablePlacement>& placements) {
    auto surfaces = std::make_shared<WalkableSurfaces>();
    for (const auto& placement : placements) {
        if (!placement.model || placement.model->Empty()) continue;
        const auto toModel = Inverse(placement.transform);
        if (!toModel) continue;
        Entry entry;
        entry.model = placement.model; entry.toModel = *toModel;
        const auto& bounds = placement.model->Bounds();
        const auto& m = placement.transform;
        for (int corner = 0; corner < 8; ++corner) {
            const std::array<double, 3> local{bounds[corner & 1 ? 3 : 0], bounds[corner & 2 ? 4 : 1], bounds[corner & 4 ? 5 : 2]};
            std::array<double, 3> world{};
            for (std::size_t row = 0; row < 3; ++row)
                world[row] = m[row * 4] * local[0] + m[row * 4 + 1] * local[1] + m[row * 4 + 2] * local[2] + m[row * 4 + 3];
            if (corner == 0) {
                entry.minX = entry.maxX = world[0]; entry.minY = entry.maxY = world[1]; entry.minZ = entry.maxZ = world[2];
                continue;
            }
            entry.minX = std::min(entry.minX, world[0]); entry.maxX = std::max(entry.maxX, world[0]);
            entry.minY = std::min(entry.minY, world[1]); entry.maxY = std::max(entry.maxY, world[1]);
            entry.minZ = std::min(entry.minZ, world[2]); entry.maxZ = std::max(entry.maxZ, world[2]);
        }
        surfaces->widest_ = std::max(surfaces->widest_, entry.maxX - entry.minX);
        surfaces->entries_.push_back(std::move(entry));
    }
    if (surfaces->entries_.empty()) return nullptr;
    std::sort(surfaces->entries_.begin(), surfaces->entries_.end(), [](const Entry& a, const Entry& b) { return a.minX < b.minX; });
    return surfaces;
}

std::optional<float> WalkableSurfaces::Sample(double x, double y) const {
    if (!std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
    std::optional<double> highest;
    auto entry = std::lower_bound(entries_.begin(), entries_.end(), x - widest_, [](const Entry& item, double value) { return item.minX < value; });
    for (; entry != entries_.end() && entry->minX <= x; ++entry) {
        if (x > entry->maxX || y < entry->minY || y > entry->maxY || (highest && entry->maxZ <= *highest)) continue;
        const double top = std::min(entry->maxZ + 1, kTop), bottom = std::max(entry->minZ - 1, kBottom);
        if (!(top > bottom)) continue;
        const auto& m = entry->toModel;
        std::array<double, 3> origin{}, down{};
        for (std::size_t row = 0; row < 3; ++row) {
            origin[row] = m[row * 4] * x + m[row * 4 + 1] * y + m[row * 4 + 2] * top + m[row * 4 + 3];
            down[row] = -m[row * 4 + 2];
        }
        // 方向不归一化，命中距离就是世界里的下降高度。
        const auto hit = entry->model->Raycast(origin, down, top - bottom);
        if (hit && (!highest || top - hit->distance > *highest)) highest = top - hit->distance;
    }
    return highest ? std::optional(static_cast<float>(*highest)) : std::nullopt;
}

} // namespace War3Map::Render
