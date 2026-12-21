#pragma once

#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/RenderPluginV2.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace War3Map::Render {

// 世界视图的编辑叠加线（选择框、区域、镜头标记），供渲染插件 setOverlayLines 使用。
// 只生成几何，不读地图或 Qt；地形为空时贴 z=0。
using OverlayLines = std::vector<War3RenderOverlayLineV2>;
using OverlayColor = std::array<float, 3>;

// 8 个角点（下层 4 点后接上层同序，见 ModelInstanceBox）的 12 条棱。
void AppendBoxLines(OverlayLines& lines, const std::array<std::array<float, 3>, 8>& corners, const OverlayColor& color);

// 贴地矩形轮廓：沿边按不超过 64 单位分段采样地表高度并抬高 lift；无效矩形不输出。
// 贴地的直线、圆画成多少段：直线每段不超过 64 单位（1–256 段），圆每段不超过 32 单位（24–512 段）。
[[nodiscard]] inline std::size_t GroundLineSegments(double length) {
    return static_cast<std::size_t>(std::clamp(std::ceil(length / 64.0), 1.0, 256.0));
}
[[nodiscard]] inline std::size_t GroundCircleSegments(double radius) {
    return static_cast<std::size_t>(std::clamp(std::ceil(2.0 * 3.14159265358979323846 * radius / 32.0), 24.0, 512.0));
}
void AppendGroundRectangle(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    float left, float bottom, float right, float top, const OverlayColor& color, float lift = 4.0f);

// 贴地线段：按不超过 64 单位分段采样地表高度；两端重合时不输出。
void AppendGroundLine(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    const std::array<float, 2>& from, const std::array<float, 2>& to, const OverlayColor& color, float lift = 4.0f);

// 贴地圆形轮廓（笔刷落点等）：按周长不超过 32 单位分段，至少 24 段；半径须为正。
void AppendGroundCircle(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    double centerX, double centerY, double radius, const OverlayColor& color, float lift = 4.0f);

// 镜头标记：目标点十字、视线、以及位于镜头处的视锥（按游戏投影：竖直视场 0.4902613 × FOV、16:9 画幅；长度取距离的 15%）。
// 目标高度 = 地表高度 + zOffset；角度按原版以度保存（攻击角 304 表示向下 56°）。
void AppendCameraMarker(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    const MapData::CameraRecord& camera, const OverlayColor& color);

// 区域颜色（文件按 BGR 保存）转为 0..1。
[[nodiscard]] OverlayColor RegionOverlayColor(const MapData::RegionRecord& region);

// WarVK 点光标记：灯处的小三维十字、灯高度上半径 R 的水平圈（淡色，球的范围）、灯到灯下地面的竖线，
// 以及地面上实际照到的范围圈：离地 h 时半径 √(R² − h²)，贴地，圈上落在地形外的点取灯下地面高度；h ≥ R 时不画。
// z 为世界绝对高度。terrain 用地图编辑会话的地形，按原始字段含坡道采样（与点光表算离地高度同一函数）；
// 为空或灯下不在地形内时不画竖线和地面圈，不画到 z=0。
void AppendPointLightMarker(OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
    double x, double y, double z, double radius, const OverlayColor& color);

// 点光标记色：只取灯色的色相和饱和度，亮度提到最高并掺两成白；暗灯、黑色或强度为 0 的灯也看得见。
[[nodiscard]] OverlayColor PointLightOverlayColor(double red, double green, double blue);

} // namespace War3Map::Render
