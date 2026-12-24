#pragma once

#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/Render/EditorOverlay.h"

#include <array>
#include <cmath>
#include <optional>

// 世界页编辑共用的网格、选中色和区域手柄：选择工具拖动区域、“新建区域”工具和叠加线用同一套。
namespace War3Map::Modules::WorldShapes {

inline constexpr float kGrid = 32.0f;      // 原版区域按 32 单位对齐
inline constexpr double kRegionReach = 32; // 离区域的角、边多近算碰到
inline constexpr float kCornerSize = 12;   // 四角方块的半边长
inline constexpr Render::OverlayColor kSelected{0.36f, 0.92f, 0.68f}; // R03 薄荷绿

using Bounds = std::array<float, 4>; // 左、下、右、上

[[nodiscard]] inline float Snap(double value) { return static_cast<float>(std::round(value / kGrid) * kGrid); }

// 区域上能拖的地方：四角、四边改大小，中间的圈整块移动。
struct RegionHandle {
    int corner = -1; // 左下、右下、右上、左上
    int edge = -1;   // 左、下、右、上
    bool centre = false;
    [[nodiscard]] bool Hit() const noexcept { return corner >= 0 || edge >= 0 || centre; }
};
// outside：在区域外面多远仍算碰到。
[[nodiscard]] RegionHandle PickRegionHandle(const Bounds& region, double x, double y, double outside = kRegionReach);

// 从 from 拖到 to 圈出的区域：两头对齐网格；只拖开一个方向时另一个方向补一格（朝鼠标那一侧，不出地形）。
// 两个方向都没拖开时为空。
[[nodiscard]] std::optional<Bounds> DrawnRegion(const std::array<double, 2>& from, const std::array<double, 2>& to,
    const MapData::TerrainGridSnapshot* terrain);

// 选中的或正在拖的区域：边框和四角方块。
void AppendRegionFrame(Render::OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain, const Bounds& region);
void AppendRegionCorner(Render::OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain, float x, float y);
// 区域中间的圈：拖它整块移动。
void AppendRegionCentre(Render::OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain, const Bounds& region);

} // namespace War3Map::Modules::WorldShapes
