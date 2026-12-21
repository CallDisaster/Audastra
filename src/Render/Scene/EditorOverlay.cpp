#include "War3MapCore/Render/EditorOverlay.h"

#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/Render/GameProjection.h"
#include "War3MapCore/Render/TerrainPicking.h"

#include <algorithm>
#include <cmath>

namespace War3Map::Render {
namespace {

constexpr float kMaximumCoordinate = 1.0e6f;
constexpr double kDegrees = 3.14159265358979323846 / 180.0;

bool Valid(float value) { return std::isfinite(value) && std::abs(value) <= kMaximumCoordinate; }

void Line(OverlayLines& lines, const std::array<float, 3>& from, const std::array<float, 3>& to, const OverlayColor& color) {
    if (!std::all_of(from.begin(), from.end(), Valid) || !std::all_of(to.begin(), to.end(), Valid)) return;
    lines.push_back({{from[0], from[1], from[2]}, {to[0], to[1], to[2]}, {color[0], color[1], color[2]}});
}

float Ground(const MapData::TerrainGridSnapshot* terrain, double x, double y) {
    if (!terrain) return 0;
    return SampleTerrainHeight(*terrain, x, y).value_or(0.0f);
}

// 点光的地面：编辑会话地形按原始字段含坡道采样，与点光表算离地高度同一函数、同一份地形。
std::optional<float> LightGround(const MapData::TerrainGridSnapshot* terrain, double x, double y) {
    if (!terrain) return std::nullopt;
    return MapData::SampleGroundHeight(*terrain, x, y, MapData::TerrainHeightSource::RawWithRamps);
}

// 圆：按周长不超过 32 单位分段，24–512 段；height(x, y) 给每个采样点的 z。
template <typename Height>
void Circle(OverlayLines& lines, double centerX, double centerY, double radius, const OverlayColor& color, const Height& height) {
    if (!std::isfinite(centerX) || !std::isfinite(centerY) || !std::isfinite(radius) || !(radius > 0)
        || std::abs(centerX) + radius > kMaximumCoordinate || std::abs(centerY) + radius > kMaximumCoordinate) return;
    const double circumference = 2.0 * 3.14159265358979323846 * radius;
    const int segments = std::clamp(static_cast<int>(std::ceil(circumference / 32.0)), 24, 512);
    const auto at = [&](int step) {
        const double angle = 2.0 * 3.14159265358979323846 * step / segments;
        const double x = centerX + std::cos(angle) * radius, y = centerY + std::sin(angle) * radius;
        return std::array<float, 3>{static_cast<float>(x), static_cast<float>(y), height(x, y)};
    };
    auto previous = at(0);
    for (int step = 1; step <= segments; ++step) {
        const auto point = at(step);
        Line(lines, previous, point, color);
        previous = point;
    }
}

} // namespace

void AppendBoxLines(OverlayLines& lines, const std::array<std::array<float, 3>, 8>& corners, const OverlayColor& color) {
    for (int i = 0; i < 4; ++i) {
        Line(lines, corners[i], corners[(i + 1) % 4], color);
        Line(lines, corners[4 + i], corners[4 + (i + 1) % 4], color);
        Line(lines, corners[i], corners[4 + i], color);
    }
}

void AppendGroundRectangle(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    float left, float bottom, float right, float top, const OverlayColor& color, float lift) {
    if (!Valid(left) || !Valid(bottom) || !Valid(right) || !Valid(top) || !(left < right) || !(bottom < top)) return;
    const std::array<std::array<float, 2>, 5> corners{{{left, bottom}, {right, bottom}, {right, top}, {left, top}, {left, bottom}}};
    for (std::size_t edge = 0; edge < 4; ++edge) AppendGroundLine(lines, terrain, corners[edge], corners[edge + 1], color, lift);
}

void AppendGroundLine(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    const std::array<float, 2>& a, const std::array<float, 2>& b, const OverlayColor& color, float lift) {
    if (!Valid(a[0]) || !Valid(a[1]) || !Valid(b[0]) || !Valid(b[1])) return;
    const double length = std::hypot(b[0] - a[0], b[1] - a[1]);
    if (!(length > 0)) return;
    const int segments = std::clamp(static_cast<int>(std::ceil(length / 64.0)), 1, 256);
    std::array<float, 3> previous{a[0], a[1], Ground(terrain, a[0], a[1]) + lift};
    for (int step = 1; step <= segments; ++step) {
        const double t = static_cast<double>(step) / segments;
        const double x = a[0] + (b[0] - a[0]) * t, y = a[1] + (b[1] - a[1]) * t;
        const std::array<float, 3> point{static_cast<float>(x), static_cast<float>(y), Ground(terrain, x, y) + lift};
        Line(lines, previous, point, color);
        previous = point;
    }
}

void AppendGroundCircle(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    double centerX, double centerY, double radius, const OverlayColor& color, float lift) {
    Circle(lines, centerX, centerY, radius, color, [&](double x, double y) { return Ground(terrain, x, y) + lift; });
}

void AppendCameraMarker(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    const MapData::CameraRecord& camera, const OverlayColor& color) {
    if (!Valid(camera.targetX) || !Valid(camera.targetY) || !Valid(camera.zOffset) || !std::isfinite(camera.rotation)
        || !std::isfinite(camera.angleOfAttack) || !Valid(camera.targetDistance) || !std::isfinite(camera.fieldOfView)) return;
    const std::array<float, 3> target{camera.targetX, camera.targetY,
        Ground(terrain, camera.targetX, camera.targetY) + camera.zOffset};
    constexpr float cross = 48.0f;
    Line(lines, {target[0] - cross, target[1], target[2]}, {target[0] + cross, target[1], target[2]}, color);
    Line(lines, {target[0], target[1] - cross, target[2]}, {target[0], target[1] + cross, target[2]}, color);
    // 视线方向：rotation 为水平朝向，angleOfAttack 为俯仰（304° ≈ −56°，向下看）。
    const double yaw = camera.rotation * kDegrees, pitch = camera.angleOfAttack * kDegrees;
    const std::array<double, 3> forward{std::cos(yaw) * std::cos(pitch), std::sin(yaw) * std::cos(pitch), std::sin(pitch)};
    const double distance = std::clamp(static_cast<double>(camera.targetDistance), 0.0, 100000.0);
    const std::array<float, 3> eye{static_cast<float>(target[0] - forward[0] * distance),
        static_cast<float>(target[1] - forward[1] * distance), static_cast<float>(target[2] - forward[2] * distance)};
    Line(lines, eye, target, color);
    // 视锥：right = forward × up，up' = right × forward。
    const std::array<double, 3> right{forward[1], -forward[0], 0};
    const double rightLength = std::hypot(right[0], right[1]);
    if (rightLength < 1e-6) return; // 垂直向下/向上时不画视锥
    const std::array<double, 3> r{right[0] / rightLength, right[1] / rightLength, 0};
    const std::array<double, 3> u{r[1] * forward[2] - r[2] * forward[1], r[2] * forward[0] - r[0] * forward[2],
        r[0] * forward[1] - r[1] * forward[0]};
    const double length = std::max(64.0, distance * 0.15);
    // 按游戏投影：竖直视场 = 0.4902613 × FIELD_OF_VIEW，画幅 16:9。
    const double fov = GameVerticalFovRadians(std::clamp(static_cast<double>(camera.fieldOfView), 1.0, 170.0));
    const double halfHeight = std::tan(fov * 0.5) * length, halfWidth = halfHeight * kGameProjectionAspect;
    std::array<std::array<float, 3>, 4> rim{};
    const double signs[4][2]{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int i = 0; i < 4; ++i)
        for (int axis = 0; axis < 3; ++axis)
            rim[i][axis] = static_cast<float>(eye[axis] + forward[axis] * length + r[axis] * halfWidth * signs[i][0]
                + u[axis] * halfHeight * signs[i][1]);
    for (int i = 0; i < 4; ++i) {
        Line(lines, eye, rim[i], color);
        Line(lines, rim[i], rim[(i + 1) % 4], color);
    }
}

OverlayColor RegionOverlayColor(const MapData::RegionRecord& region) {
    return {region.colorBgra[2] / 255.0f, region.colorBgra[1] / 255.0f, region.colorBgra[0] / 255.0f};
}

void AppendPointLightMarker(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    double x, double y, double z, double radius, const OverlayColor& color) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
    const auto px = static_cast<float>(x), py = static_cast<float>(y), pz = static_cast<float>(z);
    constexpr float arm = 24.0f;
    Line(lines, {px - arm, py, pz}, {px + arm, py, pz}, color);
    Line(lines, {px, py - arm, pz}, {px, py + arm, pz}, color);
    Line(lines, {px, py, pz - arm}, {px, py, pz + arm}, color);
    // 球的范围：灯高度上的水平圈，淡色。
    const OverlayColor faint{color[0] * 0.55f, color[1] * 0.55f, color[2] * 0.55f};
    Circle(lines, x, y, radius, faint, [pz](double, double) { return pz; });
    const auto ground = LightGround(terrain, x, y);
    if (!ground) return;
    Line(lines, {px, py, *ground}, {px, py, pz}, color);
    // 点光按三维距离衰减：离地 h 时照到地面的范围半径为 √(R² − h²)，h ≥ R 时照不到地面。
    const double height = z - *ground;
    if (!(std::abs(height) < radius)) return;
    const float under = *ground;
    Circle(lines, x, y, std::sqrt(radius * radius - height * height), color,
        [&](double px2, double py2) { return LightGround(terrain, px2, py2).value_or(under) + 4.0f; });
}

OverlayColor PointLightOverlayColor(double red, double green, double blue) {
    const auto channel = [](double value) { return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0.0; };
    const double r = channel(red), g = channel(green), b = channel(blue);
    const double brightest = std::max({r, g, b});
    if (!(brightest > 0)) return {1.0f, 1.0f, 1.0f};
    const auto lifted = [brightest](double value) { return static_cast<float>(0.2 + 0.8 * value / brightest); };
    return {lifted(r), lifted(g), lifted(b)};
}

} // namespace War3Map::Render
